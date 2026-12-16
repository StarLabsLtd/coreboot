/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>
#include <drivers/efi/efivars.h>
#include <string.h>

#include "ass_verify.h"
#include "ass_store.h"
#include "wire.h"

uint32_t ass_record_size(size_t name_size, size_t data_size)
{
	size_t length;

	return efi_variable_record_bounds(ASS_RECORD_HEADER_SIZE,
		name_size, data_size, &length) && length <= UINT32_MAX ? length : 0;
}

/* Append one record in its added state. Only time-authenticated records carry time. */
bool ass_emit_record(uint8_t *candidate, size_t capacity, size_t *used,
	const struct ass_change *change)
{
	const struct ass_record_descriptor *desc = &change->record;
	uint8_t *bytes = candidate + *used;
	size_t data_size = 0;

	if (!change->span_count || change->span_count > ARRAY_SIZE(change->spans) ||
	    desc->name_size < 4 || !ass_name_valid(desc->name, desc->name_size) ||
	    desc->attributes & (~ASS_ATTR_SUPPORTED | ASS_ATTR_APPEND_WRITE) ||
	    !(desc->attributes & ASS_ATTR_BOOTSERVICE_ACCESS) ||
	    (!(desc->attributes & ASS_ATTR_TIME_AUTHENTICATED) &&
	     !ass_bytes_are(desc->timestamp, 16, 0)))
		return false;
	for (size_t i = 0; i < change->span_count; i++)
		if (!change->spans[i].size ||
		    __builtin_add_overflow(data_size, change->spans[i].size, &data_size))
			return false;
	const uint32_t size = ass_record_size(desc->name_size, data_size);

	if (!size || size > capacity - *used)
		return false;
	efi_record_format_header(bytes, true, desc->attributes, desc->name_size,
		data_size, desc->vendor_guid, desc->timestamp);
	memcpy(bytes + ASS_RECORD_HEADER_SIZE, desc->name, desc->name_size);
	size_t at = ASS_RECORD_HEADER_SIZE + desc->name_size;

	for (size_t i = 0; i < change->span_count; i++) {
		memcpy(bytes + at, change->spans[i].data, change->spans[i].size);
		at += change->spans[i].size;
	}
	memset(bytes + at, 0xff, size - at);
	bytes[2] = ASS_STATE_ADDED;
	*used += size;
	return true;
}

size_t ass_pack_bank(const struct ass_store_index *source,
	const struct ass_change *changes, size_t count, uint8_t *candidate)
{
	size_t used = ASS_STORE_HEADER_SIZE;
	const uint8_t states[] = {
		ASS_STATE_ADDED,
		ASS_STATE_ADDED_IN_DELETED_TRANSITION,
	};

	memcpy(candidate, source->store, used);
	/* Keep physical order within each pass and promote surviving transitions last.
	 * Every record in a RAM bank is already in the added state.
	 */
	for (size_t pass = 0; pass < ARRAY_SIZE(states); pass++) {
		for (size_t i = 0; i < source->entry_count; i++) {
			const struct ass_store_entry *entry =
				&source->entries[i];
			bool replaced = false;

			for (size_t j = 0; j < count; j++)
				replaced |= changes[j].existing == entry;
			if (replaced || source->store[entry->record_offset + 2] != states[pass])
				continue;
			const size_t size = ass_entry_record_size(entry);

			memcpy(candidate + used, source->store + entry->record_offset, size);
			candidate[used + 2] = ASS_STATE_ADDED;
			used += size;
		}
	}
	for (size_t i = 0; i < count; i++)
		if (changes[i].span_count &&
		    !ass_emit_record(candidate, source->store_size, &used, &changes[i]))
			return 0;
	memset(candidate + used, 0xff, source->store_size - used);
	return used;
}

uint64_t ass_build_candidate(const struct ass_store_index *source,
	const struct ass_update *update, uint8_t *candidate,
	const struct ass_store_limits *limits, uint32_t maximum_data_size,
	struct ass_store_index *next)
{
	size_t count = source->entry_count;

	for (size_t i = 0; i < update->count; i++) {
		const struct ass_change *change = &update->changes[i];
		const struct ass_store_entry *old = change->existing;
		size_t data_size = 0;

		if (old)
			count--;
		if (!change->span_count)
			continue;
		for (size_t j = 0; j < change->span_count; j++)
			if (__builtin_add_overflow(data_size, change->spans[j].size,
			    &data_size))
				return ASS_STATUS_OUT_OF_RESOURCES;
		if (data_size > maximum_data_size && (!old || data_size > old->data_size))
			return ASS_STATUS_OUT_OF_RESOURCES;
		const uint32_t length = ass_record_size(change->record.name_size, data_size);

		if (!data_size || (old && old->attributes != change->record.attributes))
			return ASS_STATUS_DEVICE_ERROR;
		/* A signed request can name a record that does not fit in the store. */
		if (change->record.name_size > limits->maximum_name_size || !length ||
		    length > limits->maximum_store_size - ASS_STORE_HEADER_SIZE)
			return ASS_STATUS_OUT_OF_RESOURCES;
		/* An empty or duplicate append can refresh the timestamp of a retained value. */
		const bool retains_data = old && change->span_count == 1 &&
			change->spans[0].data == ass_store_data(source, old) &&
			data_size == old->data_size;

		if (!retains_data && !ass_variable_fits_readback(change->record.name_size, data_size))
			return ASS_STATUS_INVALID_PARAMETER;
		count++;
	}

	if (count > limits->maximum_records)
		return ASS_STATUS_OUT_OF_RESOURCES;
	const size_t used =
		ass_pack_bank(source, update->changes, update->count, candidate);

	if (!used)
		return ASS_STATUS_OUT_OF_RESOURCES;
	if (ass_store_scan(next, candidate, source->store_size,
					  limits) != CB_SUCCESS ||
	    next->dirty_tail_offset || next->used_size != used ||
	    next->entry_count != count || next->record_count != count)
		return ASS_STATUS_DEVICE_ERROR;
	return 0;
}
