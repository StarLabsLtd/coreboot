/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_record.h>
#include <boot/payload_mm_authvar_format.h>
#include <commonlib/payload_mm_authvar_fv.h>
#include <boot/payload_mm_authvar_store.h>
#include <string.h>

#include "payload_mm_authvar_ranges.h"
#include "payload_mm_authvar_internal.h"

uint32_t authvar_record_size(size_t name_size, size_t data_size)
{
	size_t length;

	return efi_variable_record_bounds(PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE,
		name_size, data_size, &length) && length <= UINT32_MAX ? length : 0;
}

static bool authvar_record_timestamp_valid(const uint8_t timestamp[16], uint32_t attributes,
	bool trusted_zero)
{
	const bool authenticated = attributes & PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED;
	const bool zero = authvar_bytes_are(timestamp, 16, 0);

	if (trusted_zero)
		return authenticated && zero;
	if (!authenticated)
		return zero;
	return !zero && payload_mm_authvar_timestamp_store_valid(timestamp);
}

bool payload_mm_authvar_record_encode(
	const struct payload_mm_authvar_record_descriptor *source,
	const struct payload_mm_authvar_record_span *spans, size_t span_count,
	enum payload_mm_authvar_record_timestamp timestamp_mode,
	void *record, size_t capacity, uint32_t *output_size)
{
	u8 *bytes = record;
	size_t data_size = 0U;

	if (!span_count || span_count > PAYLOAD_MM_AUTHVAR_RECORD_MAX_DATA_SPANS ||
	    source->name_size < 4 ||
	    !authvar_name_valid(source->name, source->name_size) ||
	    source->attributes & (~PAYLOAD_MM_AUTHVAR_ATTR_SUPPORTED |
		PAYLOAD_MM_AUTHVAR_ATTR_AUTHENTICATED_WRITE |
		PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE) ||
	    !(source->attributes & PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS) ||
	    timestamp_mode > PAYLOAD_MM_AUTHVAR_RECORD_TIMESTAMP_TRUSTED_ZERO ||
	    !authvar_record_timestamp_valid(source->timestamp, source->attributes,
		timestamp_mode == PAYLOAD_MM_AUTHVAR_RECORD_TIMESTAMP_TRUSTED_ZERO))
		return false;
	for (size_t i = 0; i < span_count; i++)
		if (!spans[i].size || !authvar_range_valid(spans[i].data, spans[i].size) ||
		    __builtin_add_overflow(data_size, spans[i].size, &data_size))
			return false;
	const uint32_t record_size = authvar_record_size(source->name_size, data_size);

	if (!record_size || record_size > capacity)
		return false;

	efi_record_format_header(bytes, true, source->attributes, source->name_size,
		data_size, source->vendor_guid, source->timestamp);
	memcpy(bytes + PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE, source->name,
	       source->name_size);
	size_t at = PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE + source->name_size;

	for (size_t i = 0U; i < span_count; i++) {
		memcpy(bytes + at, spans[i].data, spans[i].size);
		at += spans[i].size;
	}
	memset(bytes + at, 0xff, record_size - at);
	*output_size = record_size;
	return true;
}
