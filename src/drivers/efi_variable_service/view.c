/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Answer reads from both stores, with the Secure Boot mode variables that
 * exist only as computed values.
 */

#include <commonlib/helpers.h>
#include <string.h>

#include "ass_store.h"

static const uint8_t disabled;
static const uint8_t enabled = 1U;
/* The hash and certificate types the payload's image verification accepts. */
static const EFI_GUID signature_support[] = {
	EFI_CERT_SHA1_GUID, EFI_CERT_SHA256_GUID, EFI_CERT_SHA384_GUID,
	EFI_CERT_SHA512_GUID, EFI_CERT_RSA2048_GUID, EFI_CERT_X509_GUID,
};

static const struct {
	struct ass_view_value value;
	uint8_t mode;
} synthetic[] = {
	{ { ass_global_guid, u"SetupMode", NULL, sizeof(u"SetupMode"), 1,
	    VARIABLE_ATTRIBUTE_BS_RT },
	  ASS_MODE_SETUP },
	{ { ass_global_guid, u"SignatureSupport", signature_support,
	    sizeof(u"SignatureSupport"), sizeof(signature_support),
	    VARIABLE_ATTRIBUTE_BS_RT } },
	{ { ass_global_guid, u"SecureBoot", NULL, sizeof(u"SecureBoot"), 1,
	    VARIABLE_ATTRIBUTE_BS_RT },
	  ASS_MODE_SECURE_BOOT },
	{ { ass_global_guid, u"VendorKeys", NULL, sizeof(u"VendorKeys"), 1,
	    VARIABLE_ATTRIBUTE_BS_RT },
	  ASS_MODE_VENDOR_KEYS },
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

static void entry_value(const struct ass_store_index *index,
	const struct ass_store_entry *entry,
	struct ass_view_value *value)
{
	*value = (struct ass_view_value) {
		.vendor_guid = entry->vendor_guid,
		.name = index->store + entry->name_offset,
		.data = ass_store_data(index, entry),
		.name_size = entry->name_size,
		.data_size = entry->data_size,
		.attributes = entry->attributes,
	};
}

static void synthetic_value(const struct ass_view *view,
	size_t key, struct ass_view_value *value)
{
	*value = synthetic[key].value;
	if (synthetic[key].mode)
		value->data = view->volatile_modes & synthetic[key].mode ? &enabled : &disabled;
}

bool ass_view_key_reserved(const uint8_t vendor_guid[16],
	const void *name, size_t name_size)
{
	return ass_name_valid(name, name_size) &&
		synthetic_key(vendor_guid, name, name_size) >= 0;
}

enum cb_err ass_view_init(struct ass_view *view,
	const struct ass_store_index *persistent,
	uint8_t volatile_modes, bool at_runtime)
{
	if (volatile_modes & ~(ASS_MODE_SETUP |
		ASS_MODE_SECURE_BOOT | ASS_MODE_VENDOR_KEYS) ||
	    !ass_store_index_valid(persistent))
		return CB_ERR_ARG;
	for (size_t i = 0; i < ARRAY_SIZE(synthetic); i++) {
		const struct ass_view_value *value = &synthetic[i].value;

		if (ass_store_find(persistent, value->vendor_guid,
		    value->name, value->name_size))
			return CB_ERR_ARG;
	}
	*view = (struct ass_view) {
		.persistent = persistent, .volatile_modes = volatile_modes,
		.at_runtime = at_runtime,
	};
	return CB_SUCCESS;
}

static bool visible(const struct ass_view *view,
	const struct ass_store_entry *entry)
{
	return entry && (!view->at_runtime ||
		(entry->attributes & EFI_VARIABLE_RUNTIME_ACCESS));
}

bool ass_view_get(const struct ass_view *view,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	struct ass_view_value *value)
{
	const int key = synthetic_key(vendor_guid, name, name_size);

	if (key >= 0) {
		synthetic_value(view, key, value);
		return true;
	}
	for (const struct ass_store_index *index = view->persistent; index;
	     index = index == view->persistent ? view->ram : NULL) {
		const struct ass_store_entry *entry =
			ass_store_find(index, vendor_guid, name, name_size);

		if (visible(view, entry)) {
			entry_value(index, entry, value);
			return true;
		}
	}
	return false;
}

uint32_t ass_view_get_next(const struct ass_view *view,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	struct ass_view_value *value)
{
	const struct ass_store_index *index = view->persistent;
	const struct ass_store_entry *cursor =
		ass_store_find(view->ram, vendor_guid, name, name_size);
	const int key = name_size ? synthetic_key(vendor_guid, name, name_size) : -1;
	size_t start = 0;

	if (!cursor && (!name_size || key >= 0)) {
		if ((size_t)(key + 1) < ARRAY_SIZE(synthetic)) {
			synthetic_value(view, key + 1, value);
			return 0;
		}
	} else {
		if (cursor)
			index = view->ram;
		else
			cursor = ass_store_find(index, vendor_guid, name,
				name_size);
		if (!visible(view, cursor))
			return ASS_STATUS_INVALID_PARAMETER;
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
	return ASS_STATUS_NOT_FOUND;
}

uint32_t ass_view_query(const struct ass_view *view,
	uint32_t attributes, struct ass_query_result *result)
{
	const bool nv = attributes & EFI_VARIABLE_NON_VOLATILE;
	const bool bs = attributes & EFI_VARIABLE_BOOTSERVICE_ACCESS;
	const bool rt = attributes & EFI_VARIABLE_RUNTIME_ACCESS;
	const bool timed = attributes & EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS;
	const struct ass_store_index *index = nv ? view->persistent : view->ram;

	if (!index)
		return ASS_STATUS_INVALID_PARAMETER;
	if (attributes & ~ASS_ATTR_SUPPORTED ||
	    attributes & EFI_VARIABLE_HARDWARE_ERROR_RECORD ||
	    (timed && (!nv || !CONFIG(ASS_UEFI_VERIFIER))))
		return ASS_STATUS_UNSUPPORTED;
	if (!bs || (view->at_runtime && !rt))
		return ASS_STATUS_INVALID_PARAMETER;

	const uint64_t maximum = index->store_size - ASS_STORE_HEADER_SIZE;
	uint64_t used = index->used_size - ASS_STORE_HEADER_SIZE;

	/* Before runtime, NV quota counts the bytes that would survive reclaim. */
	if (nv && !view->at_runtime) {
		used = 0;
		for (size_t i = 0; i < index->entry_count; i++)
			used += ass_entry_record_size(&index->entries[i]);
	} else if (nv && index->dirty_tail_offset) {
		/* Runtime cannot reclaim, so count the unusable tail as used. */
		used = maximum;
	}
	const uint64_t remaining = maximum - used;
	*result = (struct ass_query_result) {
		.maximum_storage = maximum,
		.remaining_storage = remaining,
		.maximum_variable = remaining > ASS_RECORD_HEADER_SIZE ?
			remaining - ASS_RECORD_HEADER_SIZE : 0,
	};
	return 0;
}
