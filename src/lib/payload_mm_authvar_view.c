/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_bundle.h>
#include <boot/payload_mm_authvar_certdb.h>
#include <boot/payload_mm_authvar_service.h>
#include <boot/payload_mm_authvar_view.h>
#include <commonlib/helpers.h>
#include <string.h>

#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_ranges.h"

static const uint8_t global_guid[16] = {
	0x61, 0xdf, 0xe4, 0x8b, 0xca, 0x93, 0xd2, 0x11,
	0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c,
};
static const uint8_t disabled;
static const uint8_t enabled = 1U;
static const uint8_t cert_db_empty[] = { 4, 0, 0, 0 };
static const uint8_t signature_support[] = {
	0x12, 0xa5, 0x6c, 0x82, 0x10, 0xcf, 0xc9, 0x4a,
	0xb1, 0x87, 0xbe, 0x01, 0x49, 0x66, 0x31, 0xbd,
	0x26, 0x16, 0xc4, 0xc1, 0x4c, 0x50, 0x92, 0x40,
	0xac, 0xa9, 0x41, 0xf9, 0x36, 0x93, 0x43, 0x28,
	0x07, 0x53, 0x3e, 0xff, 0xd0, 0x9f, 0xc9, 0x48,
	0x85, 0xf1, 0x8a, 0xd5, 0x6c, 0x70, 0x1e, 0x01,
	0xae, 0x0f, 0x3e, 0x09, 0xc4, 0xa6, 0x50, 0x4f,
	0x9f, 0x1b, 0xd4, 0x1e, 0x2b, 0x89, 0xc1, 0x9a,
	0xe8, 0x66, 0x57, 0x3c, 0x9c, 0x26, 0x34, 0x4e,
	0xaa, 0x14, 0xed, 0x77, 0x6e, 0x85, 0xb3, 0xb6,
	0xa1, 0x59, 0xc0, 0xa5, 0xe4, 0x94, 0xa7, 0x4a,
	0x87, 0xb5, 0xab, 0x15, 0x5c, 0x2b, 0xf0, 0x72,
};

#define BOOT_RT (PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS | \
		 PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS)

static const struct {
	struct payload_mm_authvar_view_value value;
	uint8_t mode;
} synthetic[] = {
	{ { global_guid, u"SetupMode", NULL, sizeof(u"SetupMode"), 1, BOOT_RT },
	  PAYLOAD_MM_AUTHVAR_MODE_SETUP },
	{ { global_guid, u"SignatureSupport", signature_support, sizeof(u"SignatureSupport"),
	    sizeof(signature_support), BOOT_RT } },
	{ { global_guid, u"SecureBoot", NULL, sizeof(u"SecureBoot"), 1, BOOT_RT },
	  PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT },
	{ { authvar_certdb_guid, authvar_certdbv_name, cert_db_empty,
	    sizeof(authvar_certdbv_name), sizeof(cert_db_empty),
	    BOOT_RT | PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED } },
	{ { global_guid, u"VendorKeys", NULL, sizeof(u"VendorKeys"), 1, BOOT_RT },
	  PAYLOAD_MM_AUTHVAR_MODE_VENDOR_KEYS },
};

static int synthetic_key(const uint8_t vendor_guid[16], const void *name,
	size_t name_size)
{
	for (size_t i = 0U; i < ARRAY_SIZE(synthetic); i++)
		if (name_size == synthetic[i].value.name_size &&
		    !memcmp(vendor_guid, synthetic[i].value.vendor_guid, 16U) &&
		    !memcmp(name, synthetic[i].value.name, name_size))
			return (int)i;
	return -1;
}

static void entry_value(const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_store_entry *entry,
	struct payload_mm_authvar_view_value *value)
{
	*value = (struct payload_mm_authvar_view_value) {
		.vendor_guid = entry->vendor_guid,
		.name = index->store + entry->name_offset,
		.data = payload_mm_authvar_store_data(index, entry),
		.name_size = entry->name_size,
		.data_size = entry->data_size,
		.attributes = entry->attributes,
	};
}

static void synthetic_value(const struct payload_mm_authvar_view *view,
	size_t key, struct payload_mm_authvar_view_value *value)
{
	*value = synthetic[key].value;
	if (synthetic[key].mode)
		value->data = view->volatile_modes & synthetic[key].mode ? &enabled : &disabled;
}

bool payload_mm_authvar_view_key_reserved(const uint8_t vendor_guid[16],
	const void *name, size_t name_size)
{
	return authvar_range_valid(vendor_guid, 16U) && authvar_name_valid(name, name_size) &&
		synthetic_key(vendor_guid, name, name_size) >= 0;
}

enum cb_err payload_mm_authvar_view_init(struct payload_mm_authvar_view *view,
	const struct payload_mm_authvar_store_index *persistent,
	uint8_t volatile_modes, bool at_runtime)
{
	if (volatile_modes & ~(PAYLOAD_MM_AUTHVAR_MODE_SETUP |
		PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT | PAYLOAD_MM_AUTHVAR_MODE_VENDOR_KEYS) ||
	    !payload_mm_authvar_store_index_valid(persistent))
		return CB_ERR_ARG;
	for (size_t i = 0; i < ARRAY_SIZE(synthetic); i++) {
		const struct payload_mm_authvar_view_value *value = &synthetic[i].value;

		if (payload_mm_authvar_store_find(persistent, value->vendor_guid,
		    value->name, value->name_size))
			return CB_ERR_ARG;
	}
	*view = (struct payload_mm_authvar_view) {
		.persistent = persistent, .volatile_modes = volatile_modes,
		.at_runtime = at_runtime,
	};
	return CB_SUCCESS;
}

static bool visible(const struct payload_mm_authvar_view *view,
	const struct payload_mm_authvar_store_entry *entry)
{
	return entry && (!view->at_runtime ||
		(entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS));
}

static bool has_ram_value(const struct payload_mm_authvar_view *view, int key)
{
	return view->ram && synthetic[key].value.name == authvar_certdbv_name;
}

bool payload_mm_authvar_view_get(const struct payload_mm_authvar_view *view,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	struct payload_mm_authvar_view_value *value)
{
	const int key = synthetic_key(vendor_guid, name, name_size);

	if (key >= 0 && !has_ram_value(view, key)) {
		synthetic_value(view, key, value);
		return true;
	}
	for (const struct payload_mm_authvar_store_index *index = view->persistent; index;
	     index = index == view->persistent ? view->ram : NULL) {
		const struct payload_mm_authvar_store_entry *entry =
			payload_mm_authvar_store_find(index, vendor_guid, name, name_size);

		if (visible(view, entry)) {
			entry_value(index, entry, value);
			return true;
		}
	}
	return false;
}

uint64_t payload_mm_authvar_view_get_next(const struct payload_mm_authvar_view *view,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	struct payload_mm_authvar_view_value *value)
{
	const struct payload_mm_authvar_store_index *index = view->persistent;
	const struct payload_mm_authvar_store_entry *cursor =
		payload_mm_authvar_store_find(view->ram, vendor_guid, name, name_size);
	const int key = name_size ? synthetic_key(vendor_guid, name, name_size) : -1;
	size_t start = 0;

	if (!cursor && (!name_size || key >= 0)) {
		for (size_t i = key + 1; i < ARRAY_SIZE(synthetic); i++) {
			if (!has_ram_value(view, i)) {
				synthetic_value(view, i, value);
				return 0;
			}
		}
	} else {
		if (cursor)
			index = view->ram;
		else
			cursor = payload_mm_authvar_store_find(index, vendor_guid, name,
				name_size);
		if (!visible(view, cursor))
			return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
		start = cursor - index->entries + 1;
	}

	for (; index; index = index == view->persistent ? view->ram : NULL) {
		for (size_t i = start; i < index->entry_count; i++) {
			if (visible(view, &index->entries[i])) {
				entry_value(index, &index->entries[i], value);
				return 0;
			}
		}
		start = 0;
	}
	return PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
}

uint64_t payload_mm_authvar_view_query(const struct payload_mm_authvar_view *view,
	uint32_t attributes, struct payload_mm_authvar_query_result *result)
{
	const bool nv = attributes & PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE;
	const bool bs = attributes & PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS;
	const bool rt = attributes & PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS;
	const bool hw = attributes & PAYLOAD_MM_AUTHVAR_ATTR_HARDWARE_ERROR;
	const struct payload_mm_authvar_store_index *index = nv ? view->persistent : view->ram;

	if (!index)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (attributes & ~PAYLOAD_MM_AUTHVAR_ATTR_SUPPORTED)
		return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
	if ((!bs && (!nv || rt)) || (view->at_runtime && !rt) || (!nv && hw) ||
	    (attributes & ~PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE) ==
		PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (hw)
		return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;

	const uint64_t maximum = index->store_size - PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE;
	uint64_t used = index->used_size - PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE;

	/* Before runtime, NV quota counts the bytes that would survive reclaim. */
	if (nv && !view->at_runtime) {
		used = 0;
		for (size_t i = 0; i < index->entry_count; i++)
			used += authvar_entry_record_size(&index->entries[i]);
	} else if (nv && index->dirty_tail_offset) {
		/* Runtime cannot reclaim, so count the unusable tail as used. */
		used = maximum;
	}
	const uint64_t remaining = maximum - used;
	*result = (struct payload_mm_authvar_query_result) {
		.maximum_storage = maximum,
		.remaining_storage = remaining,
		.maximum_variable = remaining > PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE ?
			remaining - PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE : 0,
	};
	return 0;
}
