/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ASS_CRYPTO_H
#define ASS_CRYPTO_H

#include <mbedtls/md.h>

#include "ass_cms.h"

enum ass_verify_status ass_crypto_begin(
	struct ass_crypto_owner *owner);
enum ass_verify_status ass_crypto_end(
	struct ass_crypto_owner *owner,
	enum ass_verify_status status);

enum ass_hash_algorithm ass_hash_from_md(mbedtls_md_type_t md);
size_t ass_hash_digest_size(enum ass_hash_algorithm algorithm);
enum ass_verify_status ass_hash_spans(
	enum ass_hash_algorithm algorithm,
	const struct ass_span *spans, size_t count,
	uint8_t digest[ASS_MAX_DIGEST_SIZE]);
enum ass_verify_status ass_rsa_verify(
	const struct ass_span *certificate,
	enum ass_hash_algorithm algorithm, const uint8_t *digest,
	size_t digest_size, const struct ass_span *signature);
enum ass_verify_status ass_x509_chain_verify_detailed(
	const struct ass_span *leaf,
	const struct ass_span *intermediates,
	size_t intermediate_count,
	const struct ass_span *trust_anchor);

#endif
