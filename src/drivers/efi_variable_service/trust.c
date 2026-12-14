/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Check a verified signer against the certificates of a key variable, and
 * against the signer a private authenticated variable is bound to.
 */

#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <mbedtls/asn1.h>
#include <mbedtls/constant_time.h>
#include <mbedtls/oid.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/x509_crt.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "ass_crypto.h"
#include "ass_verify.h"

static enum ass_verify_status ass_trust_anchor_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *verified,
	const struct ass_span *trust_anchor)
{
	struct ass_span intermediates[ASS_CRYPTO_MAX_CERTIFICATES];
	struct ass_span leaf = { 0 };
	size_t intermediate_count = 0;

	/* The certificates were located by the CMS parser within signed_data. */
	if (!trust_anchor->size || trust_anchor->size > ASS_CRYPTO_MAX_CERTIFICATE_SIZE ||
	    verified->certificate_count > ASS_CRYPTO_MAX_CERTIFICATES)
		return ASS_VERIFY_INVALID;

	for (size_t i = 0; i < verified->certificate_count; i++) {
		const struct ass_span *cert = &verified->certificates[i];

		if (cert->data == verified->signer_certificate.data &&
		    cert->size == verified->signer_certificate.size)
			leaf = *cert;
		else
			intermediates[intermediate_count++] = *cert;
	}
	if (!leaf.data)
		return ASS_VERIFY_INVALID;

	enum ass_verify_status status = ass_crypto_begin(owner);

	if (status != ASS_VERIFY_OK)
		return status;
	status = ass_x509_chain_verify_detailed(&leaf, intermediates,
		intermediate_count, trust_anchor);
	return ass_crypto_end(owner, status);
}

struct trust_search {
	struct ass_crypto_owner *owner;
	const struct ass_cms_verified_signer *signer;
	enum ass_target key;
};

static enum ass_verify_status verify_certificate(void *context,
	const struct ass_span *certificate)
{
	const struct trust_search *search = context;
	const struct ass_span *signer = &search->signer->signer_certificate;

	/* EDK2 requires the signer itself to be the enrolled PK on every PK route. */
	if (search->key == ASS_TARGET_PK &&
	    (signer->size != certificate->size ||
	     memcmp(signer->data, certificate->data, signer->size)))
		return ASS_VERIFY_REJECTED;

	return ass_trust_anchor_verify(search->owner, search->signer, certificate);
}

enum ass_verify_status ass_trust_store_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_store_index *index,
	enum ass_target target)
{
	/* PK and KEK updates require PK. Image databases also accept KEK. */
	const enum ass_target last = target >= ASS_TARGET_DB ?
		ASS_TARGET_KEK : ASS_TARGET_PK;
	const uint32_t attributes = EFI_VARIABLE_NON_VOLATILE |
		EFI_VARIABLE_BOOTSERVICE_ACCESS |
		EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS;

	for (enum ass_target key = ASS_TARGET_PK;
	     key <= last; key++) {
		const struct ass_store_entry *entry =
			ass_key_find(index, key);

		if (!entry)
			continue;
		if ((entry->attributes & ~EFI_VARIABLE_RUNTIME_ACCESS) != attributes)
			return ASS_VERIFY_MALFORMED;
		const void *data = ass_store_data(index, entry);

		if (!data)
			return ASS_VERIFY_INVALID;
		struct trust_search search = {
			.owner = owner,
			.signer = signer,
			.key = key,
		};
		enum ass_verify_status status =
			ass_signature_db_visit_x509(
			owner, data, entry->data_size, key == ASS_TARGET_PK ?
			ASS_PLATFORM_KEY : ASS_SIGNATURE_DB,
			verify_certificate, &search);

		if (status != ASS_VERIFY_REJECTED)
			return status;
	}
	return ASS_VERIFY_REJECTED;
}

#define EDK_PRIVATE_CN_CAPACITY 127U
#define LEGACY_CERT_STACK_HEADER_SIZE 5U

static bool utf8_valid(const uint8_t *bytes, size_t size)
{
	for (size_t i = 0; i < size;) {
		const uint8_t first = bytes[i++];
		size_t tails;

		if (first < 0x80)
			continue;
		if (first < 0xc2 || first > 0xf4)
			return false;
		tails = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
		if (tails > size - i)
			return false;
		const uint8_t second = bytes[i];

		/* Reject overlongs, surrogates and values above U+10FFFF. */
		if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
		    (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90))
			return false;
		for (size_t tail = 0; tail < tails; tail++)
			if ((bytes[i++] & 0xc0) != 0x80)
				return false;
	}
	return true;
}

static bool convert_cn(const mbedtls_x509_buf *value,
	uint8_t output[EDK_PRIVATE_CN_CAPACITY], size_t *output_size)
{
	const uint8_t *bytes = value->p;
	size_t used = 0, stride;

	switch (value->tag) {
	case MBEDTLS_ASN1_UTF8_STRING:
		if (!utf8_valid(bytes, value->len))
			return false;
		*output_size = MIN(value->len, EDK_PRIVATE_CN_CAPACITY);
		memcpy(output, bytes, *output_size);
		return true;
	case MBEDTLS_ASN1_BMP_STRING:
		stride = 2;
		break;
	case MBEDTLS_ASN1_UNIVERSAL_STRING:
		stride = 4;
		break;
	case MBEDTLS_ASN1_PRINTABLE_STRING:
	case MBEDTLS_ASN1_T61_STRING:
	case MBEDTLS_ASN1_IA5_STRING:
		stride = 1;
		break;
	default:
		return false;
	}
	if (value->len % stride)
		return false;
	for (size_t i = 0; i < value->len; i += stride) {
		uint32_t point = bytes[i];
		static const uint8_t prefixes[] = { 0, 0xc0, 0xe0, 0xf0 };

		for (size_t j = 1; j < stride; j++)
			point = (point << 8) | bytes[i + j];
		if (point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff))
			return false;
		const size_t tails = point < 0x80 ? 0 : point < 0x800 ? 1 :
			point < 0x10000 ? 2 : 3;

		if (used < EDK_PRIVATE_CN_CAPACITY)
			output[used++] = prefixes[tails] | (point >> (6 * tails));
		for (size_t tail = tails; tail && used < EDK_PRIVATE_CN_CAPACITY; tail--)
			output[used++] = 0x80 | ((point >> (6 * (tail - 1))) & 0x3f);
	}
	*output_size = used;
	return true;
}

static enum ass_verify_status hash_binding(
	enum ass_hash_algorithm algorithm, const mbedtls_x509_buf *common_name,
	const struct ass_span *tbs,
	uint8_t digest[ASS_MAX_DIGEST_SIZE])
{
	uint8_t converted[EDK_PRIVATE_CN_CAPACITY];
	size_t converted_size;

	if (!convert_cn(common_name, converted, &converted_size))
		return ASS_VERIFY_MALFORMED;
	const struct ass_span spans[] = {
		{ converted, strnlen((const char *)converted, converted_size) }, *tbs,
	};
	return ass_hash_spans(algorithm, spans, ARRAY_SIZE(spans), digest);
}

enum ass_verify_status ass_private_binding_derive(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *verified,
	struct ass_private_binding *binding)
{
	mbedtls_x509_crt signer;
	enum ass_verify_status status = ass_crypto_begin(owner);

	if (status != ASS_VERIFY_OK)
		return status;
	mbedtls_x509_crt_init(&signer);
	if (mbedtls_x509_crt_parse_der_nocopy(&signer, verified->signer_certificate.data,
	    verified->signer_certificate.size) || signer.next ||
	    signer.raw.len != verified->signer_certificate.size) {
		status = ASS_VERIFY_MALFORMED;
	} else {
		/* OpenSSL Pkcs7GetSigners returns only the signer for one signature. */
		const mbedtls_x509_name *name = &signer.subject;
		const struct ass_span tbs = { signer.tbs.p, signer.tbs.len };

		while (name && MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid))
			name = name->next;
		status = name ? hash_binding(verified->digest_algorithm, &name->val,
			&tbs, binding->digest) : ASS_VERIFY_REJECTED;
	}
	mbedtls_x509_crt_free(&signer);
	status = ass_crypto_end(owner, status);
	if (status == ASS_VERIFY_OK)
		binding->size = ass_hash_digest_size(verified->digest_algorithm);
	return status;
}

enum ass_verify_status ass_private_binding_match(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *verified,
	const struct ass_span *existing)
{
	const struct ass_span *signer = &verified->signer_certificate;
	struct ass_private_binding derived = { 0 };

	if (existing->size != ass_hash_digest_size(verified->digest_algorithm)) {
		if (existing->size != LEGACY_CERT_STACK_HEADER_SIZE + signer->size ||
		    existing->data[0] != 1 || read_le32(existing->data + 1) != signer->size ||
		    memcmp(existing->data + LEGACY_CERT_STACK_HEADER_SIZE, signer->data,
			   signer->size))
			return ASS_VERIFY_REJECTED;
		return ASS_VERIFY_OK;
	}
	enum ass_verify_status status =
		ass_private_binding_derive(owner, verified, &derived);
	if (status == ASS_VERIFY_OK &&
	    mbedtls_ct_memcmp(existing->data, derived.digest, existing->size))
		status = ASS_VERIFY_REJECTED;
	mbedtls_platform_zeroize(&derived, sizeof(derived));
	return status;
}

enum ass_verify_status ass_private_trust_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_policy_request *request,
	const struct ass_store_index *index,
	const struct ass_store_entry *certdb, bool existing, bool has_payload,
	struct ass_private_binding *binding)
{
	const uint32_t nv = EFI_VARIABLE_NON_VOLATILE;
	const uint32_t attributes = (ASS_CERTDB_ATTRIBUTES & ~nv) |
		(request->attributes & nv);
	struct ass_span stored;

	/* An authenticated empty operation on an absent target needs no binding. */
	if (!existing && !has_payload)
		return ASS_VERIFY_OK;
	if (!certdb)
		return ASS_VERIFY_REJECTED;
	if (certdb->attributes != attributes ||
	    !ass_bytes_are(ass_store_timestamp(index, certdb), 16, 0))
		return ASS_VERIFY_MALFORMED;
	const void *data = ass_store_data(index, certdb);

	if (!data)
		return ASS_VERIFY_INVALID;
	enum ass_certdb_result result = ass_certdb_find(data,
		certdb->data_size, request->vendor_guid, request->name,
		request->name_size - sizeof(uint16_t), &stored);
	if (result == ASS_CERTDB_INVALID)
		return ASS_VERIFY_INVALID;
	if (result == ASS_CERTDB_MALFORMED)
		return ASS_VERIFY_MALFORMED;
	if (result != (existing ? ASS_CERTDB_OK :
	    ASS_CERTDB_NOT_FOUND))
		return ASS_VERIFY_REJECTED;
	return existing ? ass_private_binding_match(owner, signer, &stored) :
		ass_private_binding_derive(owner, signer, binding);
}
