/* SPDX-License-Identifier: GPL-2.0-only */

#include "payload_mm_cms.h"
#include "payload_mm_crypto_platform.h"

#include <commonlib/helpers.h>
#include <ctype.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/sha512.h>
#include <mbedtls/x509_crt.h>

#include "crypto.h"
#include "payload_mm_authvar_ranges.h"

static bool valid_span(const struct payload_mm_crypto_span *span,
	size_t maximum)
{
	return span != NULL && span->data != NULL && span->size != 0U &&
		span->size <= maximum;
}

static bool parse_certificate(mbedtls_x509_crt *parsed,
	const struct payload_mm_crypto_span *certificate)
{
	return !mbedtls_x509_crt_parse_der_nocopy(parsed, certificate->data,
		certificate->size) &&
		parsed->raw.len == certificate->size;
}

static bool rsa_size_valid(const mbedtls_x509_crt *certificate)
{
	const size_t bits = mbedtls_pk_get_bitlen(&certificate->pk);

	return bits >= PAYLOAD_MM_CRYPTO_MIN_RSA_BITS && bits <= PAYLOAD_MM_CRYPTO_MAX_RSA_BITS;
}

static const mbedtls_md_type_t digest_types[] = {
	[PAYLOAD_MM_HASH_SHA256] = MBEDTLS_MD_SHA256,
	[PAYLOAD_MM_HASH_SHA384] = MBEDTLS_MD_SHA384,
	[PAYLOAD_MM_HASH_SHA512] = MBEDTLS_MD_SHA512,
};

static mbedtls_md_type_t digest_type(enum payload_mm_hash_algorithm algorithm)
{
	return (unsigned int)algorithm < ARRAY_SIZE(digest_types) ?
		digest_types[algorithm] : MBEDTLS_MD_NONE;
}

enum payload_mm_hash_algorithm payload_mm_hash_from_md(mbedtls_md_type_t md)
{
	for (size_t i = 1; i < ARRAY_SIZE(digest_types); i++)
		if (digest_types[i] == md)
			return i;
	return 0;
}

size_t payload_mm_hash_digest_size(enum payload_mm_hash_algorithm algorithm)
{
	return mbedtls_md_get_size(mbedtls_md_info_from_type(digest_type(algorithm)));
}

enum payload_mm_verify_status payload_mm_hash_stream(enum payload_mm_hash_algorithm algorithm,
	size_t count, payload_mm_hash_chunk_fn *next, void *context,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE])
{
	union {
		mbedtls_sha256_context sha256;
		mbedtls_sha512_context sha512;
	} hash;
	const bool narrow = algorithm == PAYLOAD_MM_HASH_SHA256;
	int status;

	if (!payload_mm_hash_digest_size(algorithm))
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	memset(digest, 0, PAYLOAD_MM_MAX_DIGEST_SIZE);
	if (narrow) {
		mbedtls_sha256_init(&hash.sha256);
		status = mbedtls_sha256_starts(&hash.sha256, 0);
	} else {
		mbedtls_sha512_init(&hash.sha512);
		status = mbedtls_sha512_starts(&hash.sha512,
			algorithm == PAYLOAD_MM_HASH_SHA384);
	}
	for (size_t i = 0; !status && i < count; i++) {
		struct payload_mm_crypto_span span;

		if (!next(context, i, &span)) {
			status = -1;
			break;
		}
		status = narrow ? mbedtls_sha256_update(&hash.sha256, span.data, span.size) :
			mbedtls_sha512_update(&hash.sha512, span.data, span.size);
	}
	if (!status)
		status = narrow ? mbedtls_sha256_finish(&hash.sha256, digest) :
			mbedtls_sha512_finish(&hash.sha512, digest);
	mbedtls_platform_zeroize(&hash, sizeof(hash));
	if (status)
		memset(digest, 0, PAYLOAD_MM_MAX_DIGEST_SIZE);
	return status ? PAYLOAD_MM_VERIFY_INTERNAL : PAYLOAD_MM_VERIFY_OK;
}

static bool span_at(void *context, size_t index, struct payload_mm_crypto_span *span)
{
	const struct payload_mm_crypto_span *const *spans = context;

	*span = (*spans)[index];
	return true;
}

enum payload_mm_verify_status payload_mm_hash_spans(
	enum payload_mm_hash_algorithm algorithm,
	const struct payload_mm_crypto_span *spans, size_t count,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE])
{
	if (!digest || !spans || !count || count > PAYLOAD_MM_HASH_MAX_SPANS ||
	    !payload_mm_hash_digest_size(algorithm))
		return PAYLOAD_MM_VERIFY_INVALID;
	size_t remaining = PAYLOAD_MM_CRYPTO_MAX_MESSAGE_SIZE;
	for (size_t i = 0; i < count; i++) {
		if (spans[i].size > remaining ||
		    !authvar_range_valid(spans[i].data, spans[i].size)) {
			memset(digest, 0, PAYLOAD_MM_MAX_DIGEST_SIZE);
			return PAYLOAD_MM_VERIFY_INVALID;
		}
		remaining -= spans[i].size;
	}
	return payload_mm_hash_stream(algorithm, count, span_at, &spans, digest);
}

enum payload_mm_verify_status payload_mm_rsa_verify(
	const struct payload_mm_crypto_span *certificate,
	enum payload_mm_hash_algorithm algorithm, const uint8_t *digest,
	size_t digest_size,
	const struct payload_mm_crypto_span *signature)
{
	mbedtls_x509_crt parsed;
	enum payload_mm_verify_status status;
	const size_t expected_digest_size = payload_mm_hash_digest_size(algorithm);

	if (!expected_digest_size)
		return PAYLOAD_MM_VERIFY_INVALID;
	if (!valid_span(certificate,
		PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_SIZE) || digest == NULL ||
	    digest_size != expected_digest_size ||
	    !valid_span(signature, PAYLOAD_MM_CRYPTO_MAX_SIGNATURE_SIZE))
		return PAYLOAD_MM_VERIFY_INVALID;

	mbedtls_x509_crt_init(&parsed);
	if (!parse_certificate(&parsed, certificate))
		status = PAYLOAD_MM_VERIFY_MALFORMED;
	else if (!mbedtls_pk_can_do(&parsed.pk, MBEDTLS_PK_RSA))
		status = PAYLOAD_MM_VERIFY_UNSUPPORTED;
	else if (!rsa_size_valid(&parsed) ||
		 mbedtls_pk_get_len(&parsed.pk) != signature->size ||
		 mbedtls_pk_verify(&parsed.pk, digest_type(algorithm), digest,
			digest_size, signature->data, signature->size))
		status = PAYLOAD_MM_VERIFY_REJECTED;
	else
		status = PAYLOAD_MM_VERIFY_OK;
	mbedtls_x509_crt_free(&parsed);
	return status;
}

static bool x509_string_equal(const mbedtls_x509_buf *left,
	const mbedtls_x509_buf *right)
{
	size_t index;

	if (left->tag == right->tag && left->len == right->len &&
	    !memcmp(left->p, right->p, left->len))
		return true;
	if ((left->tag != MBEDTLS_ASN1_UTF8_STRING &&
	     left->tag != MBEDTLS_ASN1_PRINTABLE_STRING) ||
	    (right->tag != MBEDTLS_ASN1_UTF8_STRING &&
	     right->tag != MBEDTLS_ASN1_PRINTABLE_STRING) ||
	    left->len != right->len)
		return false;
	for (index = 0U; index < left->len; index++)
		if (tolower(left->p[index]) != tolower(right->p[index]))
			return false;
	return true;
}

static bool x509_name_equal(const mbedtls_x509_name *left,
	const mbedtls_x509_name *right)
{
	while (left != NULL || right != NULL) {
		if (left == NULL || right == NULL ||
		    left->oid.tag != right->oid.tag ||
		    left->oid.len != right->oid.len ||
		    memcmp(left->oid.p, right->oid.p, left->oid.len) ||
		    !x509_string_equal(&left->val, &right->val) ||
		    left->MBEDTLS_PRIVATE(next_merged) !=
			right->MBEDTLS_PRIVATE(next_merged))
			return false;
		left = left->next;
		right = right->next;
	}
	return true;
}

enum payload_mm_verify_status payload_mm_authvar_x509_chain_verify_detailed(
	const struct payload_mm_crypto_span *leaf,
	const struct payload_mm_crypto_span *intermediates,
	size_t intermediate_count,
	const struct payload_mm_crypto_span *trust_anchor)
{
	mbedtls_x509_crt parsed[PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES];
	mbedtls_x509_crt anchor;
	bool used[ARRAY_SIZE(parsed)] = { true };
	enum payload_mm_verify_status status = PAYLOAD_MM_VERIFY_MALFORMED;
	uint32_t flags;

	if (!valid_span(leaf, PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_SIZE) ||
	    !valid_span(trust_anchor, PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_SIZE) ||
	    intermediate_count >= ARRAY_SIZE(parsed) || (intermediate_count && !intermediates))
		return PAYLOAD_MM_VERIFY_INVALID;

	const size_t count = intermediate_count + 1;
	for (size_t i = 0; i < count; i++)
		mbedtls_x509_crt_init(&parsed[i]);
	mbedtls_x509_crt_init(&anchor);
	if (!parse_certificate(&parsed[0], leaf) || !parse_certificate(&anchor, trust_anchor))
		goto out;
	for (size_t i = 1; i < count; i++)
		if (!parse_certificate(&parsed[i], &intermediates[i - 1]))
			goto out;

	const bool signer_is_anchor = leaf->size == trust_anchor->size &&
		!memcmp(leaf->data, trust_anchor->data, leaf->size);

	/* An issuer name must identify exactly one unused candidate. Give Mbed TLS
	 * only that path so trust cannot depend on certificate ordering.
	 */
	mbedtls_x509_crt *child = &parsed[0];
	size_t total = leaf->size + trust_anchor->size;
	status = PAYLOAD_MM_VERIFY_REJECTED;
	while (!signer_is_anchor && !x509_name_equal(&child->issuer, &anchor.subject)) {
		size_t match = 0;

		for (size_t i = 1; i < count; i++) {
			if (used[i] || !x509_name_equal(&child->issuer, &parsed[i].subject))
				continue;
			if (match)
				goto out;
			match = i;
		}
		if (!match)
			goto out;
		total += parsed[match].raw.len;
		used[match] = true;
		child->next = &parsed[match];
		child = child->next;
	}
	status = PAYLOAD_MM_VERIFY_INVALID;
	if (total > PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_BYTES)
		goto out;
	status = PAYLOAD_MM_VERIFY_REJECTED;
	for (size_t i = 0; i < count; i++) {
		if (!used[i])
			continue;
		if (parsed[i].raw.len > PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_SIZE) {
			status = PAYLOAD_MM_VERIFY_INVALID;
			goto out;
		}
		if (!mbedtls_pk_can_do(&parsed[i].pk, MBEDTLS_PK_RSA) ||
		    !rsa_size_valid(&parsed[i]))
			goto out;
	}
	if (!mbedtls_pk_can_do(&anchor.pk, MBEDTLS_PK_RSA) || !rsa_size_valid(&anchor))
		goto out;

	const int ret =
		mbedtls_x509_crt_verify(&parsed[0], &anchor, NULL, NULL, &flags, NULL, NULL);

	/* Mbed TLS requires a self-issued leaf for direct trust. The verified
	 * CMS signer can instead be trusted by exact enrollment, with the
	 * other verification flags still enforced.
	 */
	if ((!ret && !flags) ||
	    (signer_is_anchor && ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED &&
				flags == MBEDTLS_X509_BADCERT_NOT_TRUSTED))
		status = PAYLOAD_MM_VERIFY_OK;
out:
	for (size_t i = 0; i < count; i++) {
		/* Free X.509 allocations. The linked certificate structs live on our stack. */
		parsed[i].next = NULL;
		mbedtls_x509_crt_free(&parsed[i]);
	}
	mbedtls_x509_crt_free(&anchor);
	return status;
}
