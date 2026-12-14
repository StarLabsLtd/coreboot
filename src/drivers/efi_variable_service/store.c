/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Read the EDK2 authenticated variable store format: scan the records of a
 * store into an index, and parse the authentication header of a signed write.
 */

#include <commonlib/endian.h>
#include <drivers/efi/efivars.h>
#include <string.h>

#include "ass_store.h"

static bool authentication_fields_valid(const uint8_t *header, uint32_t attributes)
{
	return !(attributes & EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS) ||
		(!header[3] && !read_le64(header + 8) && !read_le32(header + 32));
}

static struct ass_store_entry *find_entry(
	const struct ass_store_index *index,
	const uint8_t guid[16], const void *name, size_t name_size)
{
	for (size_t i = 0; i < index->entry_count; i++) {
		struct ass_store_entry *entry = &index->entries[i];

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
	RECORD_HEADER_ONLY,
	RECORD_DAMAGED,
	RECORD_INVALID,
};

static bool record_visible(uint8_t state)
{
	return state == VAR_ADDED ||
		state == ASS_STATE_ADDED_IN_DELETED_TRANSITION;
}

static uint32_t store_size(const uint8_t *store, size_t buffer_size,
	const struct ass_store_limits *limits)
{
	if (!store || !limits || buffer_size < ASS_STORE_HEADER_SIZE ||
	    buffer_size > limits->maximum_store_size || limits->maximum_name_size < 4 ||
	    (limits->maximum_name_size & 1) || !limits->maximum_data_size ||
	    !limits->maximum_records || !efi_auth_store_valid(store))
		return 0;
	const uint32_t size = read_le32(store + 16);

	return size >= ASS_STORE_HEADER_SIZE && size <= buffer_size ? size : 0;
}

/*
 * EDK2 gives a record whose state it never programmed no name and no data, so
 * its next record starts straight after the header.
 */
static bool header_only_record(const uint8_t *header, size_t remaining)
{
	return remaining >= ASS_RECORD_HEADER_SIZE + 2U && header[2] == ASS_STATE_ERASED &&
		read_le16(header) == VARIABLE_DATA &&
		read_le16(header + ASS_RECORD_HEADER_SIZE) == VARIABLE_DATA;
}

static enum record_result unbounded_record(const uint8_t *header, size_t remaining)
{
	/* A torn header is recoverable only when it cannot hide a later record. */
	if (remaining > 2U && header[2] == ASS_STATE_ERASED &&
	    (remaining <= ASS_RECORD_HEADER_SIZE ||
	     ass_bytes_are(header + ASS_RECORD_HEADER_SIZE,
		remaining - ASS_RECORD_HEADER_SIZE, 0xff)))
		return RECORD_DIRTY_TAIL;
	return header_only_record(header, remaining) ? RECORD_HEADER_ONLY : RECORD_INVALID;
}

/*
 * EDK2 steps over a record it cannot use and drops it at the next reclaim.
 * A fail-closed build refuses the store instead.
 */
static enum record_result damaged_record(void)
{
	return CONFIG(SECURITY_FAIL_CLOSED) ? RECORD_INVALID : RECORD_DAMAGED;
}

static struct efi_record_cursor record_cursor(const uint8_t *store, size_t size, size_t offset)
{
	return (struct efi_record_cursor) {
		.image = store, .size = size, .offset = offset, .profile = EFI_RECORD_ASS,
	};
}

static enum record_result decode_record(struct efi_record_cursor *cursor,
	const struct ass_store_limits *limits,
	struct ass_store_entry *entry)
{
	const size_t offset = cursor->offset;
	const size_t remaining = cursor->size - offset;
	const uint8_t *header = cursor->image + offset;
	struct efi_record item;

	if (ass_bytes_are(header, remaining, 0xff))
		return RECORD_END;
	enum efi_record_status status = efi_record_read(cursor, &item);

	if (status == EFI_RECORD_NO_HEADER || status == EFI_RECORD_BAD_BOUNDS ||
	    item.name_size > limits->maximum_name_size ||
	    item.data_size > limits->maximum_data_size)
		return unbounded_record(header, remaining);
	if (status != EFI_RECORD_OK)
		return damaged_record();
	*entry = (struct ass_store_entry) {
		.record_offset = offset, .attributes = item.attributes,
		.name_offset = offset + item.header_size, .name_size = item.name_size,
		.data_offset = offset + item.header_size + item.name_size,
		.data_size = item.data_size,
	};
	const size_t record_end = entry->data_offset + entry->data_size;

	/*
	 * An append never programs past its own record, so a header that was
	 * never given a state and has a record straight after it is EDK2's.
	 */
	if (item.state == ASS_STATE_ERASED && header_only_record(header, remaining) &&
	    !ass_bytes_are(cursor->image + cursor->offset, cursor->size - cursor->offset, 0xff))
		return RECORD_HEADER_ONLY;
	/* The legacy writer programs the bounds before it writes the body. */
	if (item.state == ASS_STATE_ERASED ||
	    item.state == VAR_HEADER_VALID_ONLY)
		return RECORD_VALID;
	if (!entry->attributes ||
	    entry->attributes & ~ASS_ATTR_SUPPORTED ||
	    entry->attributes & EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS ||
	    entry->attributes & EFI_VARIABLE_APPEND_WRITE ||
	    ((entry->attributes & EFI_VARIABLE_RUNTIME_ACCESS) &&
	     !(entry->attributes & EFI_VARIABLE_BOOTSERVICE_ACCESS)) ||
	    (record_visible(item.state) && !entry->data_size) ||
	    (record_visible(item.state) &&
	     !(entry->attributes & EFI_VARIABLE_BOOTSERVICE_ACCESS)) ||
	    ((entry->attributes & EFI_VARIABLE_HARDWARE_ERROR_RECORD) &&
	     (entry->attributes & (EFI_VARIABLE_NON_VOLATILE |
				   EFI_VARIABLE_BOOTSERVICE_ACCESS |
				   EFI_VARIABLE_RUNTIME_ACCESS)) !=
			   (EFI_VARIABLE_NON_VOLATILE |
				    EFI_VARIABLE_BOOTSERVICE_ACCESS |
				    EFI_VARIABLE_RUNTIME_ACCESS)) ||
	    !authentication_fields_valid(header, entry->attributes) ||
	    !ass_name_valid(cursor->image + entry->name_offset, entry->name_size) ||
	    !ass_bytes_are(cursor->image + record_end, cursor->offset - record_end, 0xff))
		return damaged_record();
	memcpy(entry->vendor_guid, item.guid, sizeof(entry->vendor_guid));
	return RECORD_VALID;
}

bool ass_store_index_valid(const struct ass_store_index *index)
{
	/* The scanner publishes store only after checking all record and index bounds. */
	return index && index->store &&
		index->store_size <= ASS_STORE_DEFAULT_MAX_SIZE &&
		index->maximum_name_size <= ASS_STORE_DEFAULT_MAX_NAME_SIZE &&
		index->maximum_data_size <= ASS_STORE_DEFAULT_MAX_DATA_SIZE &&
		index->maximum_records <= ASS_STORE_DEFAULT_MAX_RECORDS;
}

/* Return the first other visible copy of the winner in its scanned bank, or 0,
 * and mark every such copy deleted in candidate when one is given.
 */
uint32_t ass_find_stale(const struct ass_store_index *index,
	const struct ass_store_entry *winner, uint8_t *candidate)
{
	if (!winner)
		return 0;

	struct efi_record_cursor cursor = record_cursor(index->store,
		index->dirty_tail_offset ? index->dirty_tail_offset : index->used_size,
		ASS_STORE_HEADER_SIZE);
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
			candidate[offset + 2] = record.state & VAR_DELETED;
		if (!first)
			first = offset;
	}
	return first;
}

enum cb_err ass_store_scan(struct ass_store_index *index,
	const void *image, size_t size, const struct ass_store_limits *limits)
{
	if (!index)
		return CB_ERR;
	*index = (struct ass_store_index) {
		.entries = index->entries, .entry_capacity = index->entry_capacity,
	};
	if (!index->entries || !index->entry_capacity)
		return CB_ERR;
	const uint8_t *store = image;
	const uint32_t end = store_size(store, size, limits);

	if (!end)
		return CB_ERR;
	struct ass_store_index scan = *index;
	struct efi_record_cursor cursor =
		record_cursor(store, end, ASS_STORE_HEADER_SIZE);

	scan.store = store;
	scan.store_size = end;
	while (cursor.offset < end) {
		const size_t at = cursor.offset;
		struct ass_store_entry record;
		const enum record_result result = decode_record(&cursor, limits, &record);

		if (result == RECORD_END)
			break;
		/* The owner rewrites the store without these records when it opens it. */
		if (result == RECORD_HEADER_ONLY || result == RECORD_DAMAGED) {
			if (result == RECORD_HEADER_ONLY)
				cursor.offset = at + ASS_RECORD_HEADER_SIZE;
			scan.repack = true;
			if (++scan.record_count > limits->maximum_records)
				return CB_ERR;
			continue;
		}
		if (result == RECORD_DIRTY_TAIL || (result == RECORD_VALID &&
		    store[at + 2] == ASS_STATE_ERASED &&
		    ass_bytes_are(store + cursor.offset, end - cursor.offset, 0xff))) {
			scan.dirty_tail_offset = at;
			cursor.offset = end;
			break;
		}
		if (result != RECORD_VALID || ++scan.record_count > limits->maximum_records)
			return CB_ERR;
		if (!record_visible(store[at + 2]))
			continue;
		struct ass_store_entry *old = find_entry(&scan,
			record.vendor_guid, store + record.name_offset, record.name_size);

		if (old) {
			const bool old_added =
				store[old->record_offset + 2] == VAR_ADDED;

			/* As in EDK2, the first added record wins over any other copy, and
			 * the last record in transition wins over earlier ones.
			 */
			if (old_added && store[at + 2] == VAR_ADDED &&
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

const struct ass_store_entry *ass_store_find(
	const struct ass_store_index *index,
	const uint8_t vendor_guid[16], const void *name, size_t name_size)
{
	return index && index->store && vendor_guid && name ?
		find_entry(index, vendor_guid, name, name_size) : NULL;
}

#define AUTH2_TIMESTAMP_SIZE 16U
#define AUTH2_CERTIFICATE_OFFSET 16U
#define AUTH2_CERTIFICATE_HEADER_SIZE 24U
#define AUTH2_PKCS7_OFFSET 40U
#define SIGNATURE_LIST_HEADER_SIZE 28U
#define SIGNATURE_OWNER_SIZE 16U

static const EFI_GUID pkcs7_guid = EFI_CERT_TYPE_PKCS7_GUID;

static bool timestamp_reserved_fields_valid(
	const uint8_t timestamp[AUTH2_TIMESTAMP_SIZE])
{
	return !timestamp[7] && !read_le32(timestamp + 8) &&
		!read_le16(timestamp + 12) && !timestamp[14] && !timestamp[15];
}

static bool timestamp_valid(const uint8_t timestamp[AUTH2_TIMESTAMP_SIZE])
{
	static const uint8_t days_per_month[] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31,
	};
	uint16_t year;
	uint8_t maximum_day;

	if (ass_bytes_are(timestamp, AUTH2_TIMESTAMP_SIZE, 0))
		return true;
	if (!timestamp_reserved_fields_valid(timestamp))
		return false;
	year = read_le16(timestamp);
	if (year < 1900 || year > 9999 || timestamp[2] < 1 || timestamp[2] > 12)
		return false;
	maximum_day = days_per_month[timestamp[2] - 1U];
	if (timestamp[2] == 2 && (!(year % 4) && ((year % 100) || !(year % 400))))
		maximum_day++;
	if (timestamp[3] < 1 || timestamp[3] > maximum_day || timestamp[4] > 23 ||
	    timestamp[5] > 59 || timestamp[6] > 59)
		return false;
	return true;
}

enum ass_format_result ass_auth2_parse(
	const void *data, size_t size, struct ass_auth2_view *view)
{
	const uint8_t *bytes = data;
	uint32_t certificate_size;
	size_t payload_offset;

	if (!view)
		return ASS_FORMAT_MALFORMED;
	memset(view, 0, sizeof(*view));
	if (!bytes || size < AUTH2_PKCS7_OFFSET)
		return ASS_FORMAT_MALFORMED;
	certificate_size = read_le32(bytes + AUTH2_CERTIFICATE_OFFSET);
	if (certificate_size < AUTH2_CERTIFICATE_HEADER_SIZE ||
	    certificate_size > size - AUTH2_CERTIFICATE_OFFSET)
		return ASS_FORMAT_MALFORMED;
	payload_offset = AUTH2_CERTIFICATE_OFFSET + certificate_size;
	memcpy(view->timestamp, bytes, sizeof(view->timestamp));
	view->certificate_revision = read_le16(bytes + 20U);
	view->certificate_type = read_le16(bytes + 22U);
	memcpy(view->certificate_guid, bytes + 24U, sizeof(view->certificate_guid));
	view->pkcs7.data = bytes + AUTH2_PKCS7_OFFSET;
	view->pkcs7.size = certificate_size - AUTH2_CERTIFICATE_HEADER_SIZE;
	view->payload.data = bytes + payload_offset;
	view->payload.size = size - payload_offset;
	return ASS_FORMAT_OK;
}

bool ass_auth2_metadata_valid(
	const struct ass_auth2_view *view)
{
	return view && timestamp_reserved_fields_valid(view->timestamp) &&
		view->certificate_type == WIN_CERT_TYPE_EFI_GUID &&
		!memcmp(view->certificate_guid, &pkcs7_guid, sizeof(pkcs7_guid));
}

bool ass_timestamp_valid(const uint8_t timestamp[16])
{
	return timestamp && timestamp_valid(timestamp);
}

bool ass_signature_list_begin(
	struct ass_signature_list_cursor *cursor,
	const void *data, size_t size)
{
	if (!cursor)
		return false;
	memset(cursor, 0, sizeof(*cursor));
	if (size && !data)
		return false;
	cursor->next = data;
	cursor->remaining = size;
	return true;
}

enum ass_format_result ass_signature_list_next(
	struct ass_signature_list_cursor *cursor,
	struct ass_signature_list_view *view)
{
	const uint8_t *list;
	uint32_t list_size;
	uint32_t header_size;
	uint32_t signature_size;
	size_t payload_size;

	if (!view)
		return ASS_FORMAT_MALFORMED;
	memset(view, 0, sizeof(*view));
	if (!cursor || (cursor->remaining && !cursor->next))
		return ASS_FORMAT_MALFORMED;
	if (!cursor->remaining)
		return ASS_FORMAT_DONE;
	if (cursor->remaining < SIGNATURE_LIST_HEADER_SIZE)
		return ASS_FORMAT_MALFORMED;
	list = cursor->next;
	list_size = read_le32(list + 16U);
	header_size = read_le32(list + 20U);
	signature_size = read_le32(list + 24U);
	if (list_size < SIGNATURE_LIST_HEADER_SIZE || list_size > cursor->remaining ||
	    header_size > list_size - SIGNATURE_LIST_HEADER_SIZE ||
	    signature_size < SIGNATURE_OWNER_SIZE)
		return ASS_FORMAT_MALFORMED;
	payload_size = list_size - SIGNATURE_LIST_HEADER_SIZE - header_size;
	if (payload_size % signature_size)
		return ASS_FORMAT_MALFORMED;
	memcpy(view->type_guid, list, sizeof(view->type_guid));
	view->header.data = list + SIGNATURE_LIST_HEADER_SIZE;
	view->header.size = header_size;
	view->signatures.data = view->header.data + header_size;
	view->signatures.size = payload_size;
	view->signature_size = signature_size;
	view->signature_count = (uint32_t)(payload_size / signature_size);
	cursor->next += list_size;
	cursor->remaining -= list_size;
	return ASS_FORMAT_OK;
}
