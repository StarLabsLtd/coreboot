/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_candidate.h>
#include <commonlib/helpers.h>
#include <string.h>

#include "payload_mm_authvar_internal.h"

bool payload_mm_authvar_rescan(const struct payload_mm_authvar_store_index *source,
	const struct payload_mm_authvar_store_limits *limits,
	struct payload_mm_authvar_store_index *scan)
{
	return payload_mm_authvar_store_scan(scan, source->store, source->store_size,
		limits) == CB_SUCCESS &&
		source->used_size == scan->used_size &&
		source->dirty_tail_offset == scan->dirty_tail_offset &&
		source->record_count == scan->record_count &&
		source->entry_count == scan->entry_count &&
		source->maximum_name_size == scan->maximum_name_size &&
		source->maximum_data_size == scan->maximum_data_size &&
		source->maximum_records == scan->maximum_records &&
		!memcmp(source->entries, scan->entries,
			(size_t)scan->entry_count * sizeof(*scan->entries));
}

bool authvar_emit_record(uint8_t *candidate, size_t capacity, size_t *used,
	const struct authvar_change *change)
{
	const struct payload_mm_authvar_record_descriptor *desc = &change->record;
	const bool zero_time =
		(desc->attributes & PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED) &&
		!memcmp(desc->timestamp, (uint8_t[16]) { 0 }, sizeof(desc->timestamp));

	uint32_t size;

	if (!payload_mm_authvar_record_encode(desc, change->spans, change->span_count,
	    zero_time ? PAYLOAD_MM_AUTHVAR_RECORD_TIMESTAMP_TRUSTED_ZERO :
	    PAYLOAD_MM_AUTHVAR_RECORD_TIMESTAMP_VALIDATED, candidate + *used, capacity - *used,
	    &size))
		return false;
	candidate[*used + 2] = PAYLOAD_MM_AUTHVAR_STATE_ADDED;
	*used += size;
	return true;
}

size_t authvar_pack_bank(const struct payload_mm_authvar_store_index *source,
	const struct authvar_change *changes, size_t count, uint8_t *candidate)
{
	size_t used = PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE;
	const uint8_t states[] = {
		PAYLOAD_MM_AUTHVAR_STATE_ADDED,
		PAYLOAD_MM_AUTHVAR_STATE_ADDED_IN_DELETED_TRANSITION,
	};

	memcpy(candidate, source->store, used);
	/* Keep physical order within each pass and promote surviving transitions last.
	 * Every record in a RAM bank is already in the added state.
	 */
	for (size_t pass = 0; pass < ARRAY_SIZE(states); pass++) {
		for (size_t i = 0; i < source->entry_count; i++) {
			const struct payload_mm_authvar_store_entry *entry =
				&source->entries[i];
			bool replaced = false;

			for (size_t j = 0; j < count; j++)
				replaced |= changes[j].existing == entry;
			if (replaced || source->store[entry->record_offset + 2] != states[pass])
				continue;
			const size_t size = authvar_entry_record_size(entry);

			memcpy(candidate + used, source->store + entry->record_offset, size);
			candidate[used + 2] = PAYLOAD_MM_AUTHVAR_STATE_ADDED;
			used += size;
		}
	}
	for (size_t i = 0; i < count; i++)
		if (changes[i].span_count &&
		    !authvar_emit_record(candidate, source->store_size, &used, &changes[i]))
			return 0;
	memset(candidate + used, 0xff, source->store_size - used);
	return used;
}

uint64_t payload_mm_authvar_build_candidate(const struct payload_mm_authvar_store_index *source,
	const struct authvar_update *update, bool volatile_store, uint8_t *candidate,
	const struct payload_mm_authvar_store_limits *limits, uint32_t maximum_data_size,
	struct payload_mm_authvar_store_index *next)
{
	size_t count = source->entry_count;

	for (size_t i = 0; i < update->count; i++) {
		const struct authvar_change *change = &update->changes[i];
		const struct payload_mm_authvar_store_entry *old = change->existing;
		size_t data_size = 0;

		if (old)
			count--;
		if (!change->span_count)
			continue;
		for (size_t j = 0; j < change->span_count; j++)
			if (__builtin_add_overflow(data_size, change->spans[j].size,
			    &data_size))
				return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
		if (data_size > maximum_data_size && (!old || data_size > old->data_size))
			return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
		if (!volatile_store) {
			const uint32_t length =
				authvar_record_size(change->record.name_size, data_size);

			if (!data_size ||
			    (old && old->attributes != change->record.attributes) ||
			    change->record.name_size > limits->maximum_name_size || !length ||
			    length > limits->maximum_store_size -
				    PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE)
				return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		}
		count++;
	}

	if (!volatile_store && count > limits->maximum_records)
		return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
	const size_t used =
		authvar_pack_bank(source, update->changes, update->count, candidate);

	if (!used)
		return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
	if (payload_mm_authvar_store_scan(next, candidate, source->store_size,
					  limits) != CB_SUCCESS ||
	    next->dirty_tail_offset || next->used_size != used ||
	    next->entry_count != count || next->record_count != count)
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	return 0;
}
