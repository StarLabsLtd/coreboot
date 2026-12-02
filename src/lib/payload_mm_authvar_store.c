/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_store.h>
#include <commonlib/authvar_service.h>
#include <commonlib/endian.h>
#include <commonlib/payload_mm_authvar_fv.h>
#include <string.h>

#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_ranges.h"

static bool authentication_fields_valid(const uint8_t *header, uint32_t attributes)
{
	return !(attributes & PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED) ||
		(!header[3] && !read_le64(header + 8) && !read_le32(header + 32));
}

static struct payload_mm_authvar_store_entry *find_entry(
	const struct payload_mm_authvar_store_index *index,
	const uint8_t guid[16], const void *name, size_t name_size)
{
	for (size_t i = 0; i < index->entry_count; i++) {
		struct payload_mm_authvar_store_entry *entry = &index->entries[i];

		if (entry->name_size == name_size && !memcmp(entry->vendor_guid, guid, 16) &&
		    !memcmp(index->store + entry->name_offset, name, name_size))
			return entry;
	}
	return NULL;
}

enum record_result {
	RECORD_VALID,
	RECORD_END,
	RECORD_DIRTY_TAIL,
	RECORD_INVALID,
};

static bool record_visible(uint8_t state)
{
	return state == PAYLOAD_MM_AUTHVAR_STATE_ADDED ||
		state == PAYLOAD_MM_AUTHVAR_STATE_ADDED_IN_DELETED_TRANSITION;
}

static uint32_t store_size(const uint8_t *store, size_t buffer_size,
	const struct payload_mm_authvar_store_limits *limits)
{
	if (!store || !limits || buffer_size < PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE ||
	    buffer_size > limits->maximum_store_size || limits->maximum_name_size < 4 ||
	    (limits->maximum_name_size & 1) || !limits->maximum_data_size ||
	    !limits->maximum_records || !efi_auth_store_valid(store))
		return 0;
	const uint32_t size = read_le32(store + 16);

	return size >= PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE && size <= buffer_size ? size : 0;
}

static enum record_result unbounded_record(const uint8_t *header, size_t remaining)
{
	/* A torn header is recoverable only when it cannot hide a later record. */
	if (remaining > 2U && header[2] == PAYLOAD_MM_AUTHVAR_STATE_ERASED &&
	    (remaining <= PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE ||
	     authvar_bytes_are(header + PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE,
		remaining - PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE, 0xff)))
		return RECORD_DIRTY_TAIL;
	return RECORD_INVALID;
}

static struct efi_record_cursor record_cursor(const uint8_t *store, size_t size, size_t offset)
{
	return (struct efi_record_cursor) {
		.image = store, .size = size, .offset = offset, .profile = EFI_RECORD_ASS,
	};
}

static enum record_result decode_record(struct efi_record_cursor *cursor,
	const struct payload_mm_authvar_store_limits *limits,
	struct payload_mm_authvar_store_entry *entry)
{
	const size_t offset = cursor->offset;
	const size_t remaining = cursor->size - offset;
	const uint8_t *header = cursor->image + offset;
	struct efi_record item;

	if (authvar_bytes_are(header, remaining, 0xff))
		return RECORD_END;
	enum efi_record_status status = efi_record_read(cursor, &item);

	if (status == EFI_RECORD_NO_HEADER || status == EFI_RECORD_BAD_BOUNDS ||
	    (status == EFI_RECORD_OK && (item.name_size > limits->maximum_name_size ||
					item.data_size > limits->maximum_data_size)))
		return unbounded_record(header, remaining);
	if (status != EFI_RECORD_OK)
		return RECORD_INVALID;
	*entry = (struct payload_mm_authvar_store_entry) {
		.record_offset = offset, .attributes = item.attributes,
		.name_offset = offset + item.header_size, .name_size = item.name_size,
		.data_offset = offset + item.header_size + item.name_size,
		.data_size = item.data_size,
	};
	const size_t record_end = entry->data_offset + entry->data_size;

	/* The legacy writer programs the bounds before it writes the body. */
	if (item.state == PAYLOAD_MM_AUTHVAR_STATE_ERASED ||
	    item.state == PAYLOAD_MM_AUTHVAR_STATE_HEADER_VALID_ONLY)
		return RECORD_VALID;
	if (!entry->attributes ||
	    entry->attributes & ~PAYLOAD_MM_AUTHVAR_ATTR_SUPPORTED ||
	    entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_AUTHENTICATED_WRITE ||
	    entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE ||
	    ((entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS) &&
	     !(entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS)) ||
	    (record_visible(item.state) && !entry->data_size) ||
	    (record_visible(item.state) &&
	     !(entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS)) ||
	    ((entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_HARDWARE_ERROR) &&
	     (entry->attributes & (PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE |
				   PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS |
				   PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS)) !=
			   (PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE |
				    PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS |
				    PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS)) ||
	    !authentication_fields_valid(header, entry->attributes) ||
	    !authvar_name_valid(cursor->image + entry->name_offset, entry->name_size) ||
	    !authvar_bytes_are(cursor->image + record_end, cursor->offset - record_end, 0xff))
		return RECORD_INVALID;
	memcpy(entry->vendor_guid, item.guid, sizeof(entry->vendor_guid));
	return RECORD_VALID;
}

bool payload_mm_authvar_store_index_valid(const struct payload_mm_authvar_store_index *index)
{
	/* The scanner publishes store only after checking all record and index bounds. */
	return index && index->store &&
		index->store_size <= PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_SIZE &&
		index->maximum_name_size <= PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_NAME_SIZE &&
		index->maximum_data_size <= PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_DATA_SIZE &&
		index->maximum_records <= PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_RECORDS;
}

/* Return the first other visible copy of the winner in its scanned bank, or 0,
 * and mark every such copy deleted in candidate when one is given.
 */
uint32_t authvar_find_stale(const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_store_entry *winner, uint8_t *candidate)
{
	if (!winner)
		return 0;

	struct efi_record_cursor cursor = record_cursor(index->store,
		index->dirty_tail_offset ? index->dirty_tail_offset : index->used_size,
		PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE);
	uint32_t first = 0;

	while (cursor.offset < cursor.size) {
		const size_t offset = cursor.offset;
		struct efi_record record;

		if (efi_record_read(&cursor, &record) != EFI_RECORD_OK)
			return UINT32_MAX;
		if (offset == winner->record_offset || !record_visible(record.state) ||
		    record.name_size != winner->name_size ||
		    memcmp(record.guid, winner->vendor_guid, sizeof(record.guid)) ||
		    memcmp(index->store + offset + record.header_size,
			index->store + winner->name_offset, record.name_size))
			continue;
		if (candidate)
			candidate[offset + 2] = record.state & PAYLOAD_MM_AUTHVAR_STATE_DELETED;
		if (!first)
			first = offset;
	}
	return first;
}

enum cb_err payload_mm_authvar_store_scan(struct payload_mm_authvar_store_index *index,
	const void *image, size_t size, const struct payload_mm_authvar_store_limits *limits)
{
	if (!index)
		return CB_ERR;
	*index = (struct payload_mm_authvar_store_index) {
		.entries = index->entries, .entry_capacity = index->entry_capacity,
	};
	if (!index->entries || !index->entry_capacity)
		return CB_ERR;
	const uint8_t *store = image;
	const uint32_t end = store_size(store, size, limits);

	if (!end)
		return CB_ERR;
	struct payload_mm_authvar_store_index scan = *index;
	struct efi_record_cursor cursor =
		record_cursor(store, end, PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE);

	scan.store = store;
	scan.store_size = end;
	while (cursor.offset < end) {
		const size_t at = cursor.offset;
		struct payload_mm_authvar_store_entry record;
		const enum record_result result = decode_record(&cursor, limits, &record);

		if (result == RECORD_END)
			break;
		if (result == RECORD_DIRTY_TAIL || (result == RECORD_VALID &&
		    store[at + 2] == PAYLOAD_MM_AUTHVAR_STATE_ERASED &&
		    authvar_bytes_are(store + cursor.offset, end - cursor.offset, 0xff))) {
			scan.dirty_tail_offset = at;
			cursor.offset = end;
			break;
		}
		if (result != RECORD_VALID || ++scan.record_count > limits->maximum_records)
			return CB_ERR;
		if (!record_visible(store[at + 2]))
			continue;
		struct payload_mm_authvar_store_entry *old = find_entry(&scan,
			record.vendor_guid, store + record.name_offset, record.name_size);

		if (old) {
			const bool old_added =
				store[old->record_offset + 2] == PAYLOAD_MM_AUTHVAR_STATE_ADDED;

			/* As in EDK2, the first added record wins over any other copy, and
			 * the last record in transition wins over earlier ones.
			 */
			if (old_added && store[at + 2] == PAYLOAD_MM_AUTHVAR_STATE_ADDED &&
			    CONFIG(SECURITY_FAIL_CLOSED))
				return CB_ERR;
			if (old_added)
				continue;
			--scan.entry_count;
			memmove(old, old + 1,
				(scan.entries + scan.entry_count - old) * sizeof(*old));
		}
		if (scan.entry_count == scan.entry_capacity)
			return CB_ERR;
		scan.entries[scan.entry_count++] = record;
	}

	scan.used_size = cursor.offset;
	scan.maximum_name_size = limits->maximum_name_size;
	scan.maximum_data_size = limits->maximum_data_size;
	scan.maximum_records = limits->maximum_records;
	*index = scan;
	return CB_SUCCESS;
}

const struct payload_mm_authvar_store_entry *payload_mm_authvar_store_find(
	const struct payload_mm_authvar_store_index *index,
	const uint8_t vendor_guid[16], const void *name, size_t name_size)
{
	return index && index->store && vendor_guid && name ?
		find_entry(index, vendor_guid, name, name_size) : NULL;
}
