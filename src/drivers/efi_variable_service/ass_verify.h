/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_VERIFY_H
#define ASS_VERIFY_H

#include "ass_store.h"
#include "ass_crypto.h"

/* Changes borrow the locked owner's request, index and private scratch. */
struct ass_change {
	const struct ass_store_entry *existing;
	struct ass_record_descriptor record;
	struct ass_span spans[2];
	size_t span_count;
};

struct ass_update {
	struct ass_change changes[3];
	size_t count;
	uint8_t modes;
};

struct ass_owner;
uint32_t ass_authorize(struct ass_owner *owner,
	const struct ass_store_index *index,
	const struct ass_policy_request *request,
	const struct ass_auth2_view *auth2,
	const struct ass_store_entry *existing,
	bool trusted_presence, uint32_t post_auth_status, void *scratch,
	struct ass_update *update);

struct ass_set;

enum ass_signature_db_profile {
	ASS_SIGNATURE_DB = 0,
	ASS_PLATFORM_KEY,
};

/*
 * Validate one immutable protected snapshot against the signature types that
 * EDK2 SecurityPkg/Library/AuthVariableLib/AuthService.c supports. Every X.509
 * entry must contain one exact RSA DER certificate. A PK is exactly one
 * list containing one X.509 entry.
 */
enum ass_verify_status ass_signature_db_validate(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile);

typedef enum ass_verify_status ass_x509_visitor(
	void *context, const struct ass_span *certificate);

/*
 * Validate the structure of the immutable snapshot, then visit the X.509
 * entries that hold a usable certificate in list order. Return the first
 * visitor status other than REJECTED, without parsing the entries after it,
 * or REJECTED when the entries are exhausted. A null visitor only validates
 * the snapshot, and every certificate must then be usable.
 */
enum ass_verify_status ass_signature_db_visit_x509(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile,
	ass_x509_visitor *visit, void *context);

/*
 * Emit only append entries absent from current. Equality is the complete
 * EFI_SIGNATURE_DATA (owner and data), and is considered only between lists
 * with equal type and stride. Inputs and output must be disjoint protected
 * ranges. output_size and output bytes are changed only on success.
 */
enum ass_verify_status ass_signature_db_filter_append(
	struct ass_crypto_owner *owner,
	const void *current, size_t current_size,
	const void *append, size_t append_size,
	void *output, size_t output_capacity, size_t *output_size);

enum ass_verify_status ass_trust_store_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_store_index *index,
	enum ass_target target);

struct ass_private_binding {
	size_t size;
	uint8_t digest[ASS_MAX_DIGEST_SIZE];
};

enum ass_verify_status ass_private_trust_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_policy_request *request,
	const struct ass_store_index *index,
	const struct ass_store_entry *certdb, bool existing, bool has_payload,
	struct ass_private_binding *binding);

/* The signer is returned by CMS verification on the owner's immutable input. */
enum ass_verify_status ass_private_binding_derive(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *verified,
	struct ass_private_binding *binding);
enum ass_verify_status ass_private_binding_match(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *verified,
	const struct ass_span *existing);

#endif
