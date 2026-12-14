/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * The variables ASS knows by name: the Secure Boot keys, which decide how a
 * write is checked, and the mode variables derived from them.
 */

#include <commonlib/helpers.h>
#include <string.h>

#include "ass_store.h"

const uint8_t ass_global_guid[16] = {
	0x61, 0xdf, 0xe4, 0x8b, 0xca, 0x93, 0xd2, 0x11,
	0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c,
};
const uint8_t ass_image_guid[16] = {
	0xcb, 0xb2, 0x19, 0xd7, 0x3a, 0x3d, 0x96, 0x45,
	0xa3, 0xbc, 0xda, 0xd0, 0x0e, 0x67, 0x65, 0x6f,
};

const uint8_t ass_certdb_guid[16] = {
	0x6e, 0xe5, 0xbe, 0xd9, 0xdc, 0x75, 0xd9, 0x49,
	0xb4, 0xd7, 0xb5, 0x34, 0x21, 0x0f, 0x63, 0x7a,
};
const uint16_t ass_certdb_name[] = u"certdb";

static const uint8_t vendor_keys_nv_guid[16] = {
	0xe0, 0xe4, 0x73, 0x90, 0xec, 0x60, 0x6e, 0x4b,
	0x99, 0x03, 0x4c, 0x22, 0x3c, 0x26, 0x0f, 0x3c,
};
static const uint8_t secure_boot_enable_guid[16] = {
	0xc7, 0x0b, 0xa3, 0xf0, 0x08, 0xaf, 0x56, 0x45,
	0x99, 0xc4, 0x00, 0x10, 0x09, 0xc9, 0x3a, 0x44,
};
static const uint8_t custom_mode_guid[16] = {
	0x0c, 0xec, 0x76, 0xc0, 0x28, 0x70, 0x99, 0x43,
	0xa0, 0x72, 0x71, 0xee, 0x5c, 0x44, 0x8b, 0x9f,
};
#define KEY(guid, name) { guid, name, sizeof(name) }

struct managed_key {
	const uint8_t *guid;
	const uint16_t *name;
	size_t size;
};

static const struct managed_key keys[] = {
	[ASS_TARGET_PK] = KEY(ass_global_guid, u"PK"),
	[ASS_TARGET_KEK] = KEY(ass_global_guid, u"KEK"),
	[ASS_TARGET_DB] = KEY(ass_image_guid, u"db"),
	[ASS_TARGET_DBX] = KEY(ass_image_guid, u"dbx"),
	[ASS_TARGET_DBT] = KEY(ass_image_guid, u"dbt"),
	[ASS_MODE_KEY_SECURE_BOOT_ENABLE] =
		KEY(secure_boot_enable_guid, u"SecureBootEnable"),
	[ASS_MODE_KEY_VENDOR_KEYS_NV] =
		KEY(vendor_keys_nv_guid, u"VendorKeysNv"),
	[ASS_MODE_KEY_CUSTOM_MODE] = KEY(custom_mode_guid, u"CustomMode"),
};

static bool key_matches(const struct managed_key *key, const uint8_t guid[16],
	const void *name, size_t size)
{
	return size == key->size && !memcmp(guid, key->guid, 16) &&
		!memcmp(name, key->name, size);
}

enum ass_target ass_route_key_target(
	const uint8_t vendor_guid[16], const void *name, size_t name_size)
{
	for (size_t i = ASS_TARGET_PK; i <= ASS_TARGET_DBT; i++)
		if (key_matches(&keys[i], vendor_guid, name, name_size))
			return i;
	return ASS_TARGET_PRIVATE;
}

const struct ass_store_entry *ass_key_find(
	const struct ass_store_index *index, uint32_t key)
{
	if (key >= ARRAY_SIZE(keys) || !keys[key].name)
		return NULL;
	return ass_store_find(index, keys[key].guid, keys[key].name,
		keys[key].size);
}

bool ass_mode_request(uint32_t key,
	struct ass_policy_request *request)
{
	if (!request || key >= ARRAY_SIZE(keys) || !keys[key].name)
		return false;
	memcpy(request->vendor_guid, keys[key].guid, sizeof(request->vendor_guid));
	request->name = keys[key].name;
	request->name_size = keys[key].size;
	return true;
}

bool ass_mode_key_matches(const uint8_t vendor_guid[16],
	const void *name, size_t size, enum ass_mode_key key)
{
	return (unsigned int)key < ARRAY_SIZE(keys) && keys[key].name &&
		key_matches(&keys[key], vendor_guid, name, size);
}

bool ass_bundle_key_reserved(const uint8_t vendor_guid[16],
	const void *name, size_t name_size, bool permit_factory_defaults)
{
	/* The first entries are reserved even where factory defaults are writable. */
	enum { FACTORY_DEFAULTS_START = 3 };
	static const struct managed_key reserved[] = {
		KEY(ass_certdb_guid, ass_certdb_name),
		KEY(ass_global_guid, u"AuditMode"),
		KEY(ass_global_guid, u"DeployedMode"),
		[FACTORY_DEFAULTS_START] = KEY(ass_global_guid, u"KEKDefault"),
		KEY(ass_global_guid, u"PKDefault"),
		KEY(ass_global_guid, u"dbDefault"),
		KEY(ass_global_guid, u"dbxDefault"),
		KEY(ass_global_guid, u"dbtDefault"),
	};
	const size_t count = permit_factory_defaults ? FACTORY_DEFAULTS_START :
		ARRAY_SIZE(reserved);

	if (ass_view_key_reserved(vendor_guid, name, name_size))
		return true;
	for (enum ass_mode_key key =
		     ASS_MODE_KEY_SECURE_BOOT_ENABLE;
	     key <= ASS_MODE_KEY_CUSTOM_MODE; key++)
		if (ass_mode_key_matches(vendor_guid, name, name_size, key))
			return true;
	for (size_t i = 0; i < count; i++)
		if (key_matches(&reserved[i], vendor_guid, name, name_size))
			return true;
	return false;
}
