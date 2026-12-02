/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include "payload_mm_authvar_private_binding.h"

#include "payload_mm_crypto/crypto.h"

#include <commonlib/helpers.h>
#include <mbedtls/asn1.h>
#include <mbedtls/constant_time.h>
#include <mbedtls/oid.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/x509_crt.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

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

static enum payload_mm_verify_status hash_binding(
	enum payload_mm_hash_algorithm algorithm, const mbedtls_x509_buf *common_name,
	const struct payload_mm_crypto_span *tbs,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE])
{
	uint8_t converted[EDK_PRIVATE_CN_CAPACITY];
	size_t converted_size;

	if (!convert_cn(common_name, converted, &converted_size))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	const struct payload_mm_crypto_span spans[] = {
		{ converted, strnlen((const char *)converted, converted_size) }, *tbs,
	};
	return payload_mm_hash_spans(algorithm, spans, ARRAY_SIZE(spans), digest);
}

enum payload_mm_verify_status payload_mm_authvar_private_binding_derive(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_cms_verified_signer *verified,
	struct payload_mm_authvar_private_binding *binding)
{
	mbedtls_x509_crt signer;
	enum payload_mm_verify_status status = payload_mm_crypto_begin(owner);

	if (status != PAYLOAD_MM_VERIFY_OK)
		return status;
	mbedtls_x509_crt_init(&signer);
	if (mbedtls_x509_crt_parse_der_nocopy(&signer, verified->signer_certificate.data,
	    verified->signer_certificate.size) || signer.next ||
	    signer.raw.len != verified->signer_certificate.size) {
		status = PAYLOAD_MM_VERIFY_MALFORMED;
	} else {
		/* In a one-signer CMS, EDK2 uses the signer's first common name and TBS. */
		const mbedtls_x509_name *name = &signer.subject;
		const struct payload_mm_crypto_span tbs = { signer.tbs.p, signer.tbs.len };

		while (name && MBEDTLS_OID_CMP(MBEDTLS_OID_AT_CN, &name->oid))
			name = name->next;
		status = name ? hash_binding(verified->digest_algorithm, &name->val, &tbs,
			binding->digest) : PAYLOAD_MM_VERIFY_REJECTED;
	}
	mbedtls_x509_crt_free(&signer);
	status = payload_mm_crypto_end(owner, status);
	if (status == PAYLOAD_MM_VERIFY_OK)
		binding->size = payload_mm_hash_digest_size(verified->digest_algorithm);
	return status;
}

enum payload_mm_verify_status payload_mm_authvar_private_binding_match(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_cms_verified_signer *verified,
	const struct payload_mm_authvar_certdb_binding *existing)
{
	const struct payload_mm_crypto_span *signer = &verified->signer_certificate;
	struct payload_mm_authvar_private_binding derived = { 0 };

	if (existing->size != payload_mm_hash_digest_size(verified->digest_algorithm)) {
		if (existing->size != LEGACY_CERT_STACK_HEADER_SIZE + signer->size ||
		    existing->data[0] != 1 || read_le32(existing->data + 1) != signer->size ||
		    memcmp(existing->data + LEGACY_CERT_STACK_HEADER_SIZE, signer->data,
			   signer->size))
			return PAYLOAD_MM_VERIFY_REJECTED;
		return PAYLOAD_MM_VERIFY_OK;
	}
	enum payload_mm_verify_status status =
		payload_mm_authvar_private_binding_derive(owner, verified, &derived);
	if (status == PAYLOAD_MM_VERIFY_OK &&
	    mbedtls_ct_memcmp(existing->data, derived.digest, existing->size))
		status = PAYLOAD_MM_VERIFY_REJECTED;
	mbedtls_platform_zeroize(&derived, sizeof(derived));
	return status;
}
