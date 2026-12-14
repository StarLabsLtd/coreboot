/* SPDX-License-Identifier: GPL-2.0-only */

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

#include "ass_verify.h"
#include "ass_crypto.h"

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

struct cert_names {
	struct ass_span tbs, issuer, subject;
};

static bool read_names(const struct ass_span *der, struct cert_names *names)
{
	mbedtls_x509_crt crt;
	bool ok;

	mbedtls_x509_crt_init(&crt);
	ok = !mbedtls_x509_crt_parse_der_nocopy(&crt, der->data, der->size) && !crt.next;
	if (ok)
		*names = (struct cert_names) {
			{ crt.tbs.p, crt.tbs.len },
			{ crt.issuer_raw.p, crt.issuer_raw.len },
			{ crt.subject_raw.p, crt.subject_raw.len },
		};
	mbedtls_x509_crt_free(&crt);
	return ok;
}

static bool same_span(const struct ass_span *a, const struct ass_span *b)
{
	return a->size == b->size && !memcmp(a->data, b->data, a->size);
}

/*
 * EDK2 hashes the TBS of the top-level certificate that Pkcs7GetSigners
 * returns: the end of the chain the CMS certificates build from the signer.
 */
static bool top_level_tbs(const struct ass_cms_verified_signer *verified,
	struct ass_span *tbs)
{
	struct cert_names names[ASS_CRYPTO_MAX_CERTIFICATES];
	struct cert_names top;

	if (!read_names(&verified->signer_certificate, &top))
		return false;
	for (size_t i = 0; i < verified->certificate_count; i++)
		if (!read_names(&verified->certificates[i], &names[i]))
			return false;
	for (size_t hop = 0; hop < verified->certificate_count &&
	     !same_span(&top.issuer, &top.subject); hop++) {
		size_t i = 0;

		while (i < verified->certificate_count &&
		       (!same_span(&names[i].subject, &top.issuer) ||
			names[i].tbs.data == top.tbs.data))
			i++;
		if (i == verified->certificate_count)
			break;
		top = names[i];
	}
	*tbs = top.tbs;
	return true;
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
		/* As in EDK2: the signer's first common name and the top-level TBS. */
		const mbedtls_x509_name *name = &signer.subject;
		struct ass_span tbs;

		while (name && MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid))
			name = name->next;
		if (!top_level_tbs(verified, &tbs))
			status = ASS_VERIFY_MALFORMED;
		else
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
