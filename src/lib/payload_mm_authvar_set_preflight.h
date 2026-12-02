/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef PAYLOAD_MM_AUTHVAR_SET_PREFLIGHT_H
#define PAYLOAD_MM_AUTHVAR_SET_PREFLIGHT_H

#include <boot/payload_mm_authvar_policy.h>
#include <boot/payload_mm_authvar_format.h>

enum payload_mm_authvar_set_kind {
	PAYLOAD_MM_AUTHVAR_SET_ORDINARY_WRITE = 1,
	PAYLOAD_MM_AUTHVAR_SET_ORDINARY_DELETE,
	PAYLOAD_MM_AUTHVAR_SET_NOOP,
	PAYLOAD_MM_AUTHVAR_SET_AUTH2,
};

struct authvar_set {
	const struct payload_mm_authvar_policy_request *request;
	/* The owner selects the immutable bank and looks up the request key once. */
	const struct payload_mm_authvar_store_index *index;
	const struct payload_mm_authvar_store_entry *existing;
	bool at_runtime;
	bool firmware_option;
	/* The snapshot indexes the owner's RAM bank, not its NOR-backed store. */
	bool volatile_store;
	bool allow_factory_defaults;
	bool trusted_physical_presence;
	enum payload_mm_authvar_set_kind kind;
	uint64_t post_auth_status;
	struct payload_mm_authvar_auth2_view auth2;
};

uint64_t payload_mm_authvar_set_preflight(struct authvar_set *set);

#endif
