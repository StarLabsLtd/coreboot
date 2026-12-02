/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_default_store.h>
#include <boot/payload_mm_authvar_service.h>
#include <boot/payload_mm_authvar_store.h>
#include <commonlib/payload_mm_authvar_fv.h>
#include <commonlib/helpers.h>
#include <string.h>

#include "payload_mm_authvar_ranges.h"

#define NV_BS \
	(PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE | PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS)
#define TIME_AUTH PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED
#define HEADER_SIZE PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE

/* These fixed SetupMode defaults use the same record header as the writer. */
static const struct {
	uint8_t guid[16];
	const uint16_t *name;
	uint8_t name_size;
	uint8_t data_size;
	uint8_t data[4];
	uint32_t attributes;
} defaults[] = {
	{ { 0x0c, 0xec, 0x76, 0xc0, 0x28, 0x70, 0x99, 0x43,
	    0xa0, 0x72, 0x71, 0xee, 0x5c, 0x44, 0x8b, 0x9f },
	  u"CustomMode", sizeof(u"CustomMode"), 1, { 0 }, NV_BS },
	{ { 0x6e, 0xe5, 0xbe, 0xd9, 0xdc, 0x75, 0xd9, 0x49,
	    0xb4, 0xd7, 0xb5, 0x34, 0x21, 0x0f, 0x63, 0x7a },
	  u"certdb", sizeof(u"certdb"), 4, { 4 },
	  NV_BS | TIME_AUTH | PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS },
	{ { 0xe0, 0xe4, 0x73, 0x90, 0xec, 0x60, 0x6e, 0x4b,
	    0x99, 0x03, 0x4c, 0x22, 0x3c, 0x26, 0x0f, 0x3c },
	  u"VendorKeysNv", sizeof(u"VendorKeysNv"), 1, { 1 }, NV_BS | TIME_AUTH },
};

bool authvar_default_store(void *image, size_t size, size_t block_size)
{
	struct payload_mm_authvar_fv_geometry geometry;
	static const uint8_t timestamp[16];
	const size_t fv = PAYLOAD_MM_AUTHVAR_FV_PREFIX_SIZE;
	size_t prefix = fv;
	uint8_t *record = image;

	for (size_t i = 0; i < ARRAY_SIZE(defaults); i++)
		prefix += ALIGN_UP(HEADER_SIZE + defaults[i].name_size +
				   defaults[i].data_size, 4);
	if (!authvar_range_valid(image, size) ||
	    !payload_mm_authvar_fv_geometry(&geometry, size, block_size) ||
	    geometry.variable_size < prefix ||
	    !payload_mm_authvar_fv_format_header(image, size, size, block_size))
		return false;
	record += fv;
	memset(record, 0xff, size - fv);
	for (size_t i = 0; i < ARRAY_SIZE(defaults); i++) {
		const typeof(defaults[0]) *entry = &defaults[i];
		const size_t data = HEADER_SIZE + entry->name_size;

		efi_record_format_header(record, true, entry->attributes, entry->name_size,
			entry->data_size, entry->guid, timestamp);
		record[2] = PAYLOAD_MM_AUTHVAR_STATE_ADDED;
		memcpy(record + HEADER_SIZE, entry->name, entry->name_size);
		memcpy(record + data, entry->data, entry->data_size);
		record += ALIGN_UP(data + entry->data_size, 4);
	}
	return true;
}
