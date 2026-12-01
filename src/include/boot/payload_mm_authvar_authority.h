/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_AUTHORITY_H
#define BOOT_PAYLOAD_MM_AUTHVAR_AUTHORITY_H

#include <boot/payload_mm_authvar_policy.h>
#include <boot/payload_mm_authvar_route.h>
#include <payload_mm_cms.h>

#define PAYLOAD_MM_AUTHVAR_AUTHORITY_SIGNED_SPANS 5U

struct payload_mm_authvar_authority_verification {
	enum payload_mm_authvar_authority accepted_authority;
	size_t new_binding_size;
	uint8_t new_binding[PAYLOAD_MM_MAX_DIGEST_SIZE];
};

enum payload_mm_authvar_authority_intent {
	PAYLOAD_MM_AUTHVAR_INTENT_ENTER_USER_MODE = 1U << 0,
	PAYLOAD_MM_AUTHVAR_INTENT_ENTER_SETUP_MODE = 1U << 1,
	PAYLOAD_MM_AUTHVAR_INTENT_MARK_VENDOR_KEYS = 1U << 2,
	PAYLOAD_MM_AUTHVAR_INTENT_ADD_PRIVATE_BINDING = 1U << 3,
	PAYLOAD_MM_AUTHVAR_INTENT_REMOVE_PRIVATE_BINDING = 1U << 4,
};

struct payload_mm_authvar_authority_facts {
	bool setup_mode;
	bool custom_mode;
	bool trusted_physical_presence;
};

struct payload_mm_authvar_authority_verify_request {
	struct payload_mm_crypto_owner *owner;
	const struct payload_mm_crypto_span *pkcs7;
	const struct payload_mm_crypto_span *content;
	size_t content_count;
	const struct payload_mm_authvar_store_index *index;
	const struct payload_mm_authvar_route_plan *route;
	const struct payload_mm_crypto_span *new_payload;
};

struct payload_mm_authvar_authority_snapshot {
	const struct payload_mm_authvar_confirmed_operation *confirmed_operation;
	const struct payload_mm_authvar_policy_request *request;
	const struct payload_mm_authvar_store_index *index;
	struct payload_mm_crypto_owner *owner;
	struct payload_mm_authvar_authority_facts facts;
	bool volatile_store;
	void *append_workspace;
	size_t append_workspace_size;
};

enum payload_mm_authvar_authority_outcome {
	PAYLOAD_MM_AUTHVAR_OUTCOME_NONE = 0,
	PAYLOAD_MM_AUTHVAR_OUTCOME_MUTATION,
	PAYLOAD_MM_AUTHVAR_OUTCOME_NOOP,
	PAYLOAD_MM_AUTHVAR_OUTCOME_NOT_FOUND,
};

struct payload_mm_authvar_authority_decision {
	enum payload_mm_authvar_authority_outcome outcome;
	struct payload_mm_authvar_policy_mutation mutation;
	const void *data;
	size_t data_size;
	uint32_t intents;
	enum payload_mm_authvar_target target;
	enum payload_mm_authvar_authority accepted_authority;
	size_t new_binding_size;
	uint8_t new_binding[PAYLOAD_MM_MAX_DIGEST_SIZE];
};

/*
 * Authorize an Auth2 variable update using the caller's immutable snapshot.
 * NOT_FOUND is a SetVariable result only after authorization succeeds.
 * The decision borrows update data from the snapshot or append workspace.
 * The caller must keep them valid and commit the variable update and its
 * side effects atomically before reporting success.
 */
enum payload_mm_verify_status payload_mm_authvar_authority_decide(
	const struct payload_mm_authvar_authority_snapshot *snapshot,
	struct payload_mm_authvar_authority_decision *decision);

#endif
