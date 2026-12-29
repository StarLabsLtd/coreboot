/* SPDX-License-Identifier: GPL-2.0-only */

/* The variables that the service treats by name. */

#include <string.h>
#include <Uefi/UefiBaseType.h>
#include <Guid/GlobalVariable.h>
#include <Guid/ImageAuthentication.h>
#include <Guid/MemoryOverwriteControl.h>
#include <IndustryStandard/MemoryOverwriteRequestControlLock.h>

#include "ass_store.h"

/* EDK2 made these two up; the UEFI specification does not have them. */
#define SECURE_BOOT_ENABLE_GUID \
	{ 0xf0a30bc7, 0xaf08, 0x4556, { 0x99, 0xc4, 0x00, 0x10, 0x09, 0xc9, 0x3a, 0x44 } }
#define CUSTOM_MODE_GUID \
	{ 0xc076ec0c, 0x7028, 0x4399, { 0xa0, 0x72, 0x71, 0xee, 0x5c, 0x44, 0x8b, 0x9f } }

#define NAME(guid, name) { guid, name, sizeof(name) }

const struct ass_known_name ass_known_names[ASS_UNKNOWN] = {
	[ASS_PK] = NAME(EFI_GLOBAL_VARIABLE, u"PK"),
	[ASS_KEK] = NAME(EFI_GLOBAL_VARIABLE, u"KEK"),
	[ASS_DB] = NAME(EFI_IMAGE_SECURITY_DATABASE_GUID, u"db"),
	[ASS_DBX] = NAME(EFI_IMAGE_SECURITY_DATABASE_GUID, u"dbx"),
	[ASS_DBT] = NAME(EFI_IMAGE_SECURITY_DATABASE_GUID, u"dbt"),
	[ASS_SETUP_MODE] = NAME(EFI_GLOBAL_VARIABLE, u"SetupMode"),
	[ASS_SIGNATURE_SUPPORT] = NAME(EFI_GLOBAL_VARIABLE, u"SignatureSupport"),
	[ASS_SECURE_BOOT] = NAME(EFI_GLOBAL_VARIABLE, u"SecureBoot"),
	[ASS_VENDOR_KEYS] = NAME(EFI_GLOBAL_VARIABLE, u"VendorKeys"),
	[ASS_CUSTOM_MODE] = NAME(CUSTOM_MODE_GUID, u"CustomMode"),
	[ASS_SECURE_BOOT_ENABLE] = NAME(SECURE_BOOT_ENABLE_GUID, u"SecureBootEnable"),
	/* 1 once the stored keys replace those from CBFS. */
	[ASS_CUSTOM_KEYS] = NAME(CUSTOM_MODE_GUID, u"CustomKeys"),
	[ASS_MOR] = NAME(MEMORY_ONLY_RESET_CONTROL_GUID, u"MemoryOverwriteRequestControl"),
	[ASS_MOR_LOCK] = NAME(MEMORY_OVERWRITE_REQUEST_CONTROL_LOCK_GUID,
			      u"MemoryOverwriteRequestControlLock"),
	/* The policy list of the last boot. Only this service writes it. */
	[ASS_LOCKED_NAMES] = NAME(CUSTOM_MODE_GUID, ASS_POLICY_VARIABLE_NAME),
};

static bool is_hex_digit(uint16_t c, bool lower_case)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
		(lower_case && c >= 'a' && c <= 'f');
}

bool ass_name_matches(const uint16_t *pattern, const uint16_t *name, bool lower_case)
{
	for (; *pattern && *name; pattern++, name++) {
		if (*pattern == '#' && !is_hex_digit(*name, lower_case))
			return false;
		if (*pattern != '#' && *pattern != *name)
			return false;
	}
	return *pattern == *name;
}

enum ass_known ass_identify(const void *guid, const void *name, size_t name_size)
{
	enum ass_known i;

	for (i = 0; i < ASS_UNKNOWN; i++) {
		const struct ass_known_name *known = &ass_known_names[i];

		if (name_size == known->name_size && !memcmp(guid, &known->guid, 16) &&
		    !memcmp(name, known->name, name_size))
			break;
	}
	return i;
}

bool ass_store_find_known(const struct ass_store *store, enum ass_known known,
			  struct ass_var *var)
{
	const struct ass_known_name *name = &ass_known_names[known];

	return ass_store_find(store, &name->guid, name->name, name->name_size, var);
}
