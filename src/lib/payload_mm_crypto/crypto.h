/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef PAYLOAD_MM_CRYPTO_INTERNAL_H
#define PAYLOAD_MM_CRYPTO_INTERNAL_H

#include "payload_mm_cms.h"
#include <mbedtls/md.h>

struct payload_mm_capsule_signer_id {
	struct payload_mm_crypto_span issuer;
	struct payload_mm_crypto_span serial;
	struct payload_mm_crypto_span key_id;
};

#ifdef PAYLOAD_MM_CAPSULE_CRYPTO
#define ASS_CAPSULE_CMS_MAX_SIZE (64U * 1024U)

bool payload_mm_capsule_x509_anchor_valid(struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *der);
enum payload_mm_verify_status payload_mm_capsule_cms_verify(
	struct payload_mm_crypto_owner *owner, const struct payload_mm_crypto_span *cms,
	const struct payload_mm_crypto_span *anchor,
	payload_mm_cms_content_hash_fn *hash_content, void *hash_context,
	void *scratch, size_t scratch_size);

enum payload_mm_verify_status payload_mm_capsule_x509_verify(
	const struct payload_mm_crypto_span *certificates, size_t count,
	const struct payload_mm_capsule_signer_id *signer_id,
	const struct payload_mm_crypto_span *anchor,
	const struct payload_mm_crypto_span *attributes,
	const struct payload_mm_crypto_span *signature, void *scratch, size_t scratch_size);
#endif

struct mbedtls_asn1_named_data;
bool payload_mm_x509_name_equal(const struct mbedtls_asn1_named_data *left,
	const struct mbedtls_asn1_named_data *right);

enum payload_mm_verify_status payload_mm_crypto_begin(
	struct payload_mm_crypto_owner *owner);
enum payload_mm_verify_status payload_mm_crypto_end(
	struct payload_mm_crypto_owner *owner,
	enum payload_mm_verify_status status);
/*
 * Recovery only at a quiescent boundary after a verifier returned while
 * retaining ownership. Atomics serialize state transitions; they do not make
 * cancellation safe while crypto code still uses an arena allocation.
 */
bool payload_mm_crypto_abort(struct payload_mm_crypto_owner *owner);
bool payload_mm_crypto_idle(void);
bool payload_mm_crypto_owner_is_clean(
	const struct payload_mm_crypto_owner *owner);

typedef bool payload_mm_hash_chunk_fn(void *context, size_t index,
	struct payload_mm_crypto_span *span);
/* Each supplied span remains valid through the next hash update. */
enum payload_mm_verify_status payload_mm_hash_stream(enum payload_mm_hash_algorithm algorithm,
	size_t count, payload_mm_hash_chunk_fn *next, void *context,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE]);
size_t payload_mm_hash_digest_size(enum payload_mm_hash_algorithm algorithm);
enum payload_mm_verify_status payload_mm_hash_spans(
	enum payload_mm_hash_algorithm algorithm,
	const struct payload_mm_crypto_span *spans, size_t count,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE]);
enum payload_mm_verify_status payload_mm_rsa_verify(
	const struct payload_mm_crypto_span *certificate,
	enum payload_mm_hash_algorithm algorithm, const uint8_t *digest,
	size_t digest_size, const struct payload_mm_crypto_span *signature);
enum payload_mm_verify_status payload_mm_authvar_x509_chain_verify_detailed(
	const struct payload_mm_crypto_span *leaf,
	const struct payload_mm_crypto_span *intermediates,
	size_t intermediate_count,
	const struct payload_mm_crypto_span *trust_anchor);

#endif
