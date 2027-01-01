/* SPDX-License-Identifier: GPL-2.0-only */

/* A variable store in RAM: read it, change it, and pack it into another buffer. */

#include <commonlib/helpers.h>
#include <string.h>

#include <drivers/efi/efivars.h>
#include "ass_store.h"

#define STATE_OFFSET offsetof(VARIABLE_HEADER, State)
#define STATE_IN_TRANSITION (VAR_ADDED & VAR_IN_DELETED_TRANSITION)
#define RECORD_HEADER_SIZE sizeof(AUTHENTICATED_VARIABLE_HEADER)

static struct efi_record_cursor store_cursor(const struct ass_store *store, size_t offset)
{
	return (struct efi_record_cursor) {
		.image = store->bytes, .size = store->size,
		.offset = MAX(offset, EFI_FV_PREFIX_SIZE), .authenticated = true,
	};
}

static bool state_live(uint8_t state)
{
	return state == VAR_ADDED || state == STATE_IN_TRANSITION;
}

/* Records that hold no variable are passed over. */
static bool next_record(const struct ass_store *store, size_t *offset, struct ass_var *var,
			uint8_t *state)
{
	struct efi_record_cursor cursor = store_cursor(store, *offset);

	while (cursor.offset < store->used) {
		const size_t start = cursor.offset;
		const uint8_t *bytes = store->bytes + start;
		struct efi_record record;
		const enum efi_record_status status = efi_record_read(&cursor, &record);

		if (status != EFI_RECORD_OK && status != EFI_RECORD_CORRUPT)
			return false;
		*offset = cursor.offset;
		if (status != EFI_RECORD_OK || !state_live(record.state) ||
		    record.name_size <= sizeof(CHAR16) ||
		    !ass_name_valid(bytes + RECORD_HEADER_SIZE, record.name_size))
			continue;
		*state = record.state;
		*var = (struct ass_var) {
			.guid = bytes + offsetof(AUTHENTICATED_VARIABLE_HEADER, VendorGuid),
			.name = bytes + RECORD_HEADER_SIZE,
			.data = bytes + RECORD_HEADER_SIZE + record.name_size,
			.timestamp = bytes + offsetof(AUTHENTICATED_VARIABLE_HEADER, TimeStamp),
			.name_size = record.name_size, .data_size = record.data_size,
			.attributes = record.attributes, .offset = start,
		};
		return true;
	}
	return false;
}

bool ass_store_find(const struct ass_store *store, const void *guid, const void *name,
		    size_t name_size, struct ass_var *var)
{
	struct ass_var candidate;
	bool found = false;
	size_t offset = 0;
	uint8_t state;

	/* A record in transition counts until its replacement is complete. */
	while (next_record(store, &offset, &candidate, &state)) {
		if (candidate.name_size != name_size ||
		    memcmp(candidate.guid, guid, sizeof(EFI_GUID)) ||
		    memcmp(candidate.name, name, name_size))
			continue;
		*var = candidate;
		found = true;
		if (state == VAR_ADDED)
			break;
	}
	return found;
}

bool ass_store_next(const struct ass_store *store, size_t *offset, struct ass_var *var)
{
	struct ass_var winner;
	uint8_t state;

	while (next_record(store, offset, var, &state)) {
		/* Only an unclean store can hold two records of one variable. */
		if (store->clean ||
		    (ass_store_find(store, var->guid, var->name, var->name_size, &winner) &&
		     winner.offset == var->offset))
			return true;
	}
	return false;
}

static bool all_found(const struct ass_store *from, const struct ass_store *in,
		      const void *guid)
{
	struct ass_var var, other;
	size_t offset = 0;

	while (ass_store_next(from, &offset, &var))
		if ((!guid || !memcmp(var.guid, guid, sizeof(EFI_GUID))) &&
		    (!ass_store_find(in, var.guid, var.name, var.name_size, &other) ||
		     other.attributes != var.attributes || other.data_size != var.data_size ||
		     memcmp(other.timestamp, var.timestamp, sizeof(EFI_TIME)) ||
		     memcmp(other.data, var.data, var.data_size)))
			return false;
	return true;
}

bool ass_store_differs(const struct ass_store *a, const struct ass_store *b, const void *guid)
{
	return !all_found(a, b, guid) || !all_found(b, a, guid);
}

void ass_store_init(struct ass_store *store, void *bytes, size_t size)
{
	*store = (struct ass_store) {
		.bytes = bytes, .size = size, .used = EFI_FV_PREFIX_SIZE, .clean = true,
	};
	memset(bytes, 0xff, size);
}

enum cb_err ass_store_load(struct ass_store *store, const struct region_device *bank)
{
	struct efi_record_cursor cursor = store_cursor(store, 0);
	enum efi_record_status status;
	struct efi_record record;

	if (region_device_sz(bank) != store->size ||
	    rdev_readat(bank, store->bytes, 0, store->size) != store->size)
		return CB_EFI_ACCESS_ERROR;

	store->clean = true;
	while (true) {
		const uint8_t *bytes = store->bytes + cursor.offset;

		status = efi_record_read(&cursor, &record);
		if (status != EFI_RECORD_OK && status != EFI_RECORD_CORRUPT)
			break;
		if (status == EFI_RECORD_CORRUPT || record.state == STATE_IN_TRANSITION ||
		    record.state == VAR_HEADER_VALID_ONLY || record.state == UINT8_MAX ||
		    (record.state == VAR_ADDED &&
		     (record.name_size <= sizeof(CHAR16) ||
		      !ass_name_valid(bytes + RECORD_HEADER_SIZE, record.name_size))))
			store->clean = false;
	}
	store->used = cursor.offset;
	if (!ass_bytes_are(store->bytes + store->used, store->size - store->used, 0xff))
		store->clean = false;
	return CB_SUCCESS;
}

static bool record_size(const struct ass_var *var, size_t *size)
{
	return efi_variable_record_bounds(RECORD_HEADER_SIZE, var->name_size, var->data_size,
					  size);
}

bool ass_store_fits(const struct ass_store *store, const struct ass_var *var)
{
	size_t size;

	return record_size(var, &size) && size <= store->size - store->used;
}

bool ass_store_add(struct ass_store *store, const struct ass_var *var)
{
	uint8_t *bytes = store->bytes + store->used;
	size_t size;

	if (!ass_store_fits(store, var) || !record_size(var, &size))
		return false;
	efi_record_format_header(bytes, true, var->attributes, var->name_size, var->data_size,
				 var->guid, var->timestamp);
	bytes[STATE_OFFSET] = VAR_ADDED;
	memcpy(bytes + RECORD_HEADER_SIZE, var->name, var->name_size);
	if (var->data_size)
		memcpy(bytes + RECORD_HEADER_SIZE + var->name_size, var->data, var->data_size);
	store->used += size;
	return true;
}

void ass_store_remove(struct ass_store *store, const struct ass_var *var)
{
	store->bytes[var->offset + STATE_OFFSET] = STATE_IN_TRANSITION & VAR_DELETED;
}

void ass_store_compact(struct ass_store *to, const struct ass_store *from,
		       const struct ass_var *omit)
{
	struct ass_var var;
	size_t offset = 0;

	ass_store_init(to, to->bytes, from->size);
	while (ass_store_next(from, &offset, &var))
		if (!omit || var.offset != omit->offset)
			ass_store_add(to, &var);
}
