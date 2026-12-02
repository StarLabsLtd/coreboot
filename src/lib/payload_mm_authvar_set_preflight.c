/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_bundle.h>
#include <boot/payload_mm_authvar_route.h>
#include <string.h>

#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_ranges.h"
#include "payload_mm_authvar_set_preflight.h"

#define NV PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE
#define BS PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS
#define RT PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS
#define AUTH PAYLOAD_MM_AUTHVAR_ATTR_AUTHENTICATED_WRITE
#define TIME_AUTH PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED

/* Monotonic count, UEFI GUID certificate header, and RSA2048/SHA256 block. */
#define COUNTER_AUTH_SIZE 560U

uint64_t payload_mm_authvar_set_preflight(struct authvar_set *set)
{
	const struct payload_mm_authvar_policy_request *request = set->request;
	const uint32_t attr = request->attributes;
	const bool timed = attr & TIME_AUTH;
	const bool append = attr & PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE;
	const size_t name_size = request->name_size;
	const void *name = request->name;
	size_t payload_size = request->data_size;

	if ((set->volatile_store && !payload_mm_authvar_store_index_valid(set->index)) ||
	    name_size < 4 || name_size > PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_NAME_SIZE ||
	    !authvar_name_valid(name, name_size) ||
	    !authvar_range_valid(request->data, payload_size) ||
	    attr & ~(PAYLOAD_MM_AUTHVAR_ATTR_SUPPORTED | AUTH) ||
	    (set->volatile_store && (attr & NV)))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if ((attr & (BS | RT)) == RT || (attr & PAYLOAD_MM_AUTHVAR_ATTR_SUPPORTED) == NV)
		return attr & AUTH ? PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED :
			PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if ((attr & AUTH) && timed)
		return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
	if (attr & PAYLOAD_MM_AUTHVAR_ATTR_HARDWARE_ERROR)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (attr & AUTH) {
		if (payload_size != COUNTER_AUTH_SIZE)
			return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
		payload_size = 0;
	} else if (timed) {
		if (payload_mm_authvar_auth2_parse(request->data, payload_size, &set->auth2) !=
		    PAYLOAD_MM_AUTHVAR_FORMAT_OK)
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		payload_size = set->auth2.payload.size;
	}
	const bool enable = payload_mm_authvar_mode_key_matches(request->vendor_guid, name,
		name_size, PAYLOAD_MM_AUTHVAR_MODE_KEY_SECURE_BOOT_ENABLE);
	const bool controlled = enable || payload_mm_authvar_mode_key_matches(
		request->vendor_guid, name, name_size, PAYLOAD_MM_AUTHVAR_MODE_KEY_CUSTOM_MODE);

	/* VarCheck exempts deletions from the fixed mode preference shape. */
	if (controlled && attr && (payload_size || append) &&
	    (attr != (NV | BS) || payload_size != 1))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	/* The strict reader rejects a stored preference above one. */
	if (CONFIG(SECURITY_FAIL_CLOSED) && enable && attr && payload_size &&
	    *(const uint8_t *)request->data > 1)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;

	const struct payload_mm_authvar_store_entry *existing = set->existing;
	if (existing) {
		if (set->at_runtime && !set->firmware_option && !(existing->attributes & RT))
			return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
		if (attr &&
		    (attr & ~PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE) != existing->attributes)
			return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
		if (!(attr & (AUTH | TIME_AUTH)) && (existing->attributes & (AUTH | TIME_AUTH)))
			return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
	}
	if (controlled && !set->trusted_physical_presence)
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	if (attr & AUTH)
		return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
	if (timed && (!payload_mm_authvar_auth2_metadata_valid(&set->auth2) ||
	    !payload_mm_authvar_timestamp_store_valid(set->auth2.timestamp) ||
	    (!append && !memcmp(set->auth2.timestamp, (uint8_t[16]) { 0 }, 16))))
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;

	const bool permit_defaults = !timed && set->allow_factory_defaults &&
		set->volatile_store && !set->at_runtime && (!attr || attr == (BS | RT));

	if (!controlled && payload_mm_authvar_bundle_key_reserved(request->vendor_guid,
	    name, name_size, permit_defaults))
		return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;

	const bool has_access = attr & (BS | RT);

	if (timed) {
		/* Authenticated requests must verify before reporting absence. */
		set->kind = PAYLOAD_MM_AUTHVAR_SET_AUTH2;
	} else {
		if (payload_mm_authvar_route_key_target(request->vendor_guid, name,
							name_size) !=
		    PAYLOAD_MM_AUTHVAR_TARGET_PRIVATE)
			return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
		if (append && !payload_size) {
			set->kind = PAYLOAD_MM_AUTHVAR_SET_NOOP;
			return 0;
		}
		if (!has_access || !payload_size) {
			set->kind = PAYLOAD_MM_AUTHVAR_SET_ORDINARY_DELETE;
			return existing ? 0 : PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
		}
		set->kind = PAYLOAD_MM_AUTHVAR_SET_ORDINARY_WRITE;
	}

	uint64_t status = 0;

	if (!has_access)
		status = PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
	else if (set->at_runtime && !set->firmware_option && (attr & (NV | RT)) != (NV | RT))
		status = PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	else if (!set->volatile_store && !(attr & NV))
		status = PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
	if (timed) {
		set->post_auth_status = status;
		return 0;
	}
	return status;
}
