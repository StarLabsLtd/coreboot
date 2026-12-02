/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_AUTHORITY_H
#define BOOT_PAYLOAD_MM_AUTHVAR_AUTHORITY_H

#include <boot/payload_mm_authvar_route.h>
#include <boot/payload_mm_authvar_format.h>
#include <boot/payload_mm_authvar_certdb.h>
#include <boot/payload_mm_authvar_record.h>
#include <payload_mm_cms.h>

/* Changes borrow the locked owner's request, index and private scratch. */
struct authvar_change {
	const struct payload_mm_authvar_store_entry *existing;
	struct payload_mm_authvar_record_descriptor record;
	struct payload_mm_authvar_record_span spans[2];
	size_t span_count;
};

struct authvar_update {
	struct authvar_change changes[3];
	size_t count;
	uint8_t modes;
};

struct authvar_owner;
uint64_t payload_mm_authvar_authorize(struct authvar_owner *owner,
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_policy_request *request,
	const struct payload_mm_authvar_auth2_view *auth2,
	const struct payload_mm_authvar_store_entry *existing,
	bool trusted_presence, uint32_t confirmed, uint64_t post_auth_status,
	void *scratch, struct authvar_update *update);

#endif
