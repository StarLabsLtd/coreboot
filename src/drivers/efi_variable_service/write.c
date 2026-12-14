/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Check a SetVariable request against the stored variable, then build the
 * store that results from it.
 */

#include <commonlib/helpers.h>
#include <console/console.h>
#include <drivers/efi/efivars.h>
#include <string.h>

#include "ass_owner.h"
#include "ass_store.h"
#include "ass_verify.h"

#define NV EFI_VARIABLE_NON_VOLATILE
#define BS EFI_VARIABLE_BOOTSERVICE_ACCESS
#define RT EFI_VARIABLE_RUNTIME_ACCESS
#define AUTH EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS
#define TIME_AUTH EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS

/* Monotonic count, UEFI GUID certificate header, and RSA2048/SHA256 block. */
#define COUNTER_AUTH_SIZE 560U

/* Check the name and attributes of a request, before its data is looked at. */
static uint32_t check_name_and_attributes(const struct ass_set *set)
{
	const struct ass_policy_request *request = set->request;
	const uint32_t attr = request->attributes;
	const bool timed = attr & TIME_AUTH;
	const size_t name_size = request->name_size;
	const void *name = request->name;

	if ((set->volatile_store && !ass_store_index_valid(set->index)) ||
	    name_size < 4 || name_size > ASS_STORE_DEFAULT_MAX_NAME_SIZE ||
	    !ass_name_valid(name, name_size) ||
	    !ass_range_valid(request->data, request->data_size) ||
	    attr & ~(ASS_ATTR_SUPPORTED | AUTH) ||
	    (set->volatile_store && (attr & NV)))
		return ASS_STATUS_INVALID_PARAMETER;
	if ((attr & (BS | RT)) == RT || (attr & ASS_ATTR_SUPPORTED) == NV)
		return attr & AUTH ? ASS_STATUS_UNSUPPORTED :
			ASS_STATUS_INVALID_PARAMETER;
	if ((attr & AUTH) && timed)
		return ASS_STATUS_UNSUPPORTED;
	if (attr & EFI_VARIABLE_HARDWARE_ERROR_RECORD)
		return ASS_STATUS_INVALID_PARAMETER;
	/* Signed variables are kept only in the non-volatile store. */
	if (timed && set->volatile_store)
		return ASS_STATUS_UNSUPPORTED;
	/* Refuse what this build cannot check. */
	if (timed && (!CONFIG(ASS_UEFI_VERIFIER) || (!CONFIG(ASS_CHECK_SB_OBJECTS) &&
	    ass_route_key_target(request->vendor_guid, name, name_size) !=
	    ASS_TARGET_PRIVATE))) {
		printk(BIOS_WARNING, "ASS: signed write refused: no verifier in this build\n");
		return ASS_STATUS_WRITE_PROTECTED;
	}
	return ASS_STATUS_SUCCESS;
}

/* A write may not change the attributes or the protection of the stored variable. */
static uint32_t check_against_existing(const struct ass_set *set)
{
	const struct ass_store_entry *existing = set->existing;
	const uint32_t attr = set->request->attributes;

	if (!existing)
		return ASS_STATUS_SUCCESS;
	if (set->at_runtime && !set->firmware_option && !(existing->attributes & RT))
		return ASS_STATUS_WRITE_PROTECTED;
	if (attr && (attr & ~EFI_VARIABLE_APPEND_WRITE) != existing->attributes)
		return ASS_STATUS_INVALID_PARAMETER;
	if (!(attr & (AUTH | TIME_AUTH)) && (existing->attributes & (AUTH | TIME_AUTH)))
		return ASS_STATUS_WRITE_PROTECTED;
	return ASS_STATUS_SUCCESS;
}

uint32_t ass_set_preflight(struct ass_set *set)
{
	const struct ass_policy_request *request = set->request;
	const uint32_t attr = request->attributes;
	const bool timed = attr & TIME_AUTH;
	const bool append = attr & EFI_VARIABLE_APPEND_WRITE;
	const size_t name_size = request->name_size;
	const void *name = request->name;
	size_t payload_size = request->data_size;

	uint32_t status = check_name_and_attributes(set);

	if (status)
		return status;
	if (attr & AUTH) {
		if (payload_size != COUNTER_AUTH_SIZE)
			return ASS_STATUS_UNSUPPORTED;
		payload_size = 0;
	} else if (timed) {
		if (ass_auth2_parse(request->data, payload_size, &set->auth2) !=
		    ASS_FORMAT_OK)
			return ASS_STATUS_SECURITY_VIOLATION;
		payload_size = set->auth2.payload.size;
	}
	const bool enable = ass_mode_key_matches(request->vendor_guid, name,
		name_size, ASS_MODE_KEY_SECURE_BOOT_ENABLE);
	const bool controlled = enable || ass_mode_key_matches(
		request->vendor_guid, name, name_size, ASS_MODE_KEY_CUSTOM_MODE);

	/* VarCheck exempts deletions from the fixed mode preference shape. */
	if (controlled && attr && (payload_size || append) &&
	    (attr != (NV | BS) || payload_size != 1))
		return ASS_STATUS_INVALID_PARAMETER;
	/* The strict reader rejects a stored preference above one. */
	if (CONFIG(SECURITY_FAIL_CLOSED) && enable && attr && payload_size &&
	    *(const uint8_t *)request->data > 1)
		return ASS_STATUS_INVALID_PARAMETER;

	const struct ass_store_entry *existing = set->existing;

	status = check_against_existing(set);
	if (status)
		return status;
	if (controlled && !set->trusted_physical_presence)
		return ASS_STATUS_SECURITY_VIOLATION;
	if (attr & AUTH)
		return ASS_STATUS_UNSUPPORTED;
	if (timed && !ass_auth2_metadata_valid(&set->auth2))
		return ASS_STATUS_SECURITY_VIOLATION;

	const bool permit_defaults = !timed && set->allow_factory_defaults &&
		set->volatile_store && !set->at_runtime && (!attr || attr == (BS | RT));

	if (!controlled && ass_bundle_key_reserved(request->vendor_guid,
	    name, name_size, permit_defaults))
		return ASS_STATUS_WRITE_PROTECTED;

	const bool has_access = attr & (BS | RT);

	if (timed) {
		/* Authenticated requests must verify before reporting absence. */
		set->kind = ASS_SET_AUTH2;
	} else {
		if (ass_route_key_target(request->vendor_guid, name,
							name_size) !=
		    ASS_TARGET_PRIVATE)
			return ASS_STATUS_INVALID_PARAMETER;
		if (append && !payload_size) {
			set->kind = ASS_SET_NOOP;
			return 0;
		}
		if (!has_access || !payload_size) {
			set->kind = ASS_SET_ORDINARY_DELETE;
			return existing ? 0 : ASS_STATUS_NOT_FOUND;
		}
		set->kind = ASS_SET_ORDINARY_WRITE;
	}

	status = 0;
	if (!has_access)
		status = ASS_STATUS_NOT_FOUND;
	else if (set->at_runtime && !set->firmware_option && (attr & (NV | RT)) != (NV | RT))
		status = ASS_STATUS_INVALID_PARAMETER;
	else if (!set->volatile_store && !(attr & NV))
		status = ASS_STATUS_UNSUPPORTED;
	if (timed) {
		set->post_auth_status = status;
		return 0;
	}
	return status;
}
