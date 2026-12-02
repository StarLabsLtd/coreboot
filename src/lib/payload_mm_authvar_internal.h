/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef PAYLOAD_MM_AUTHVAR_INTERNAL_H
#define PAYLOAD_MM_AUTHVAR_INTERNAL_H

#include <boot/payload_mm_authvar_policy.h>
#include <boot/payload_mm_authvar_store.h>
#include <commonlib/helpers.h>

uint32_t authvar_find_stale(const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_store_entry *winner, uint8_t *candidate);
uint32_t authvar_record_size(size_t name_size, size_t data_size);

/* Offsets in the scanner index include the format's checked record bounds. */
static inline size_t authvar_entry_record_size(
	const struct payload_mm_authvar_store_entry *entry)
{
	return ALIGN_UP((size_t)entry->data_offset + entry->data_size, 4) -
		entry->record_offset;
}

struct payload_mm_authvar_write_plan;
void authvar_append_steps(struct payload_mm_authvar_write_plan *plan,
	uint32_t replaced, uint8_t old_state);

struct payload_mm_authvar_bundle_mutation;

const struct payload_mm_authvar_store_entry *payload_mm_authvar_mode_find(
	const struct payload_mm_authvar_store_index *index,
	enum payload_mm_authvar_mode_key key);
bool payload_mm_authvar_mode_key_matches(const uint8_t vendor_guid[16],
	const void *name, size_t name_size, enum payload_mm_authvar_mode_key key);

#endif
