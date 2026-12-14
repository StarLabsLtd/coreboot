/* SPDX-License-Identifier: GPL-2.0-only */

/* Hashes, RSA signatures and X.509 chains, on Mbed TLS. */

#include <commonlib/helpers.h>
#include <ctype.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/sha512.h>
#include <mbedtls/x509_crt.h>

#include "ass_crypto.h"
#include "ass_crypto_platform.h"

static bool valid_span(const struct ass_span *span,
	size_t maximum)
{
	return span != NULL && span->data != NULL && span->size != 0U &&
		span->size <= maximum;
}

static bool parse_certificate(mbedtls_x509_crt *parsed,
	const struct ass_span *certificate)
{
	return !mbedtls_x509_crt_parse_der_nocopy(parsed, certificate->data,
		certificate->size) &&
		parsed->raw.len == certificate->size;
}

static bool rsa_size_valid(const mbedtls_x509_crt *certificate)
{
	const size_t bits = mbedtls_pk_get_bitlen(&certificate->pk);

	return bits >= ASS_CRYPTO_MIN_RSA_BITS && bits <= ASS_CRYPTO_MAX_RSA_BITS;
}

static const mbedtls_md_type_t digest_types[] = {
	[ASS_HASH_SHA256] = MBEDTLS_MD_SHA256,
	[ASS_HASH_SHA384] = MBEDTLS_MD_SHA384,
	[ASS_HASH_SHA512] = MBEDTLS_MD_SHA512,
};

static mbedtls_md_type_t digest_type(enum ass_hash_algorithm algorithm)
{
	return (unsigned int)algorithm < ARRAY_SIZE(digest_types) ?
		digest_types[algorithm] : MBEDTLS_MD_NONE;
}

enum ass_hash_algorithm ass_hash_from_md(mbedtls_md_type_t md)
{
	for (size_t i = 1; i < ARRAY_SIZE(digest_types); i++)
		if (digest_types[i] == md)
			return i;
	return 0;
}

size_t ass_hash_digest_size(enum ass_hash_algorithm algorithm)
{
	return mbedtls_md_get_size(mbedtls_md_info_from_type(digest_type(algorithm)));
}

enum ass_verify_status ass_hash_spans(enum ass_hash_algorithm algorithm,
	const struct ass_span *spans, size_t count,
	uint8_t digest[ASS_MAX_DIGEST_SIZE])
{
	union {
		mbedtls_sha256_context sha256;
		mbedtls_sha512_context sha512;
	} hash;
	const bool narrow = algorithm == ASS_HASH_SHA256;
	int status;

	if (!ass_hash_digest_size(algorithm))
		return ASS_VERIFY_UNSUPPORTED;
	if (!count || count > ASS_HASH_MAX_SPANS)
		return ASS_VERIFY_INVALID;
	memset(digest, 0, ASS_MAX_DIGEST_SIZE);
	if (narrow) {
		mbedtls_sha256_init(&hash.sha256);
		status = mbedtls_sha256_starts(&hash.sha256, 0);
	} else {
		mbedtls_sha512_init(&hash.sha512);
		status = mbedtls_sha512_starts(&hash.sha512,
			algorithm == ASS_HASH_SHA384);
	}
	for (size_t i = 0; !status && i < count; i++)
		status = narrow ?
			mbedtls_sha256_update(&hash.sha256, spans[i].data, spans[i].size) :
			mbedtls_sha512_update(&hash.sha512, spans[i].data, spans[i].size);
	if (!status)
		status = narrow ? mbedtls_sha256_finish(&hash.sha256, digest) :
			mbedtls_sha512_finish(&hash.sha512, digest);
	mbedtls_platform_zeroize(&hash, sizeof(hash));
	if (status)
		memset(digest, 0, ASS_MAX_DIGEST_SIZE);
	return status ? ASS_VERIFY_INTERNAL : ASS_VERIFY_OK;
}

enum ass_verify_status ass_rsa_verify(
	const struct ass_span *certificate,
	enum ass_hash_algorithm algorithm, const uint8_t *digest,
	size_t digest_size,
	const struct ass_span *signature)
{
	mbedtls_x509_crt parsed;
	enum ass_verify_status status;
	const size_t expected_digest_size = ass_hash_digest_size(algorithm);

	if (!expected_digest_size)
		return ASS_VERIFY_INVALID;
	if (!valid_span(certificate,
		ASS_CRYPTO_MAX_CERTIFICATE_SIZE) || digest == NULL ||
	    digest_size != expected_digest_size ||
	    !valid_span(signature, ASS_CRYPTO_MAX_SIGNATURE_SIZE))
		return ASS_VERIFY_INVALID;

	mbedtls_x509_crt_init(&parsed);
	if (!parse_certificate(&parsed, certificate))
		status = ASS_VERIFY_MALFORMED;
	else if (!mbedtls_pk_can_do(&parsed.pk, MBEDTLS_PK_RSA))
		status = ASS_VERIFY_UNSUPPORTED;
	else if (!rsa_size_valid(&parsed) ||
		 mbedtls_pk_get_len(&parsed.pk) != signature->size ||
		 mbedtls_pk_verify(&parsed.pk, digest_type(algorithm), digest,
			digest_size, signature->data, signature->size))
		status = ASS_VERIFY_REJECTED;
	else
		status = ASS_VERIFY_OK;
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

enum ass_verify_status ass_x509_chain_verify_detailed(
	const struct ass_span *leaf,
	const struct ass_span *intermediates,
	size_t intermediate_count,
	const struct ass_span *trust_anchor)
{
	bool used[ASS_CRYPTO_MAX_CERTIFICATES] = { true };
	enum ass_verify_status status = ASS_VERIFY_MALFORMED;
	uint32_t flags;

	if (!valid_span(leaf, ASS_CRYPTO_MAX_CERTIFICATE_SIZE) ||
	    !valid_span(trust_anchor, ASS_CRYPTO_MAX_CERTIFICATE_SIZE) ||
	    intermediate_count >= ASS_CRYPTO_MAX_CERTIFICATES ||
	    (intermediate_count && !intermediates))
		return ASS_VERIFY_INVALID;

	/* The parsed chain and anchor take about 7 KiB: too much for the SMM stack. */
	const size_t count = intermediate_count + 1;
	mbedtls_x509_crt *parsed = ass_crypto_calloc(count + 1, sizeof(*parsed));

	if (!parsed)
		return ASS_VERIFY_NO_MEMORY;
	mbedtls_x509_crt *anchor = &parsed[count];

	for (size_t i = 0; i <= count; i++)
		mbedtls_x509_crt_init(&parsed[i]);
	if (!parse_certificate(&parsed[0], leaf) || !parse_certificate(anchor, trust_anchor))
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
	status = ASS_VERIFY_REJECTED;
	while (!signer_is_anchor && !x509_name_equal(&child->issuer, &anchor->subject)) {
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
	status = ASS_VERIFY_INVALID;
	if (total > ASS_CRYPTO_MAX_CERTIFICATE_BYTES)
		goto out;
	status = ASS_VERIFY_REJECTED;
	for (size_t i = 0; i < count; i++) {
		if (!used[i])
			continue;
		if (parsed[i].raw.len > ASS_CRYPTO_MAX_CERTIFICATE_SIZE) {
			status = ASS_VERIFY_INVALID;
			goto out;
		}
		if (!mbedtls_pk_can_do(&parsed[i].pk, MBEDTLS_PK_RSA) ||
		    !rsa_size_valid(&parsed[i]))
			goto out;
	}
	if (!mbedtls_pk_can_do(&anchor->pk, MBEDTLS_PK_RSA) || !rsa_size_valid(anchor))
		goto out;

	const int ret =
		mbedtls_x509_crt_verify(&parsed[0], anchor, NULL, NULL, &flags, NULL, NULL);

	/* Mbed TLS requires a self-issued leaf for direct trust. The verified
	 * CMS signer can instead be trusted by exact enrollment, with the
	 * other verification flags still enforced.
	 */
	if ((!ret && !flags) ||
	    (signer_is_anchor && ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED &&
				flags == MBEDTLS_X509_BADCERT_NOT_TRUSTED))
		status = ASS_VERIFY_OK;
out:
	for (size_t i = 0; i <= count; i++) {
		/* The linked certificates are array elements, not Mbed TLS allocations. */
		parsed[i].next = NULL;
		mbedtls_x509_crt_free(&parsed[i]);
	}
	return status;
}
