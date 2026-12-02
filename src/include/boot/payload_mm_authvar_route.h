/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_ROUTE_H
#define BOOT_PAYLOAD_MM_AUTHVAR_ROUTE_H

#include <boot/payload_mm_authvar_policy.h>

enum payload_mm_authvar_target {
	PAYLOAD_MM_AUTHVAR_TARGET_PRIVATE,
	PAYLOAD_MM_AUTHVAR_TARGET_PK = PAYLOAD_MM_AUTHVAR_CONFIRMED_KEY_PK,
	PAYLOAD_MM_AUTHVAR_TARGET_KEK = PAYLOAD_MM_AUTHVAR_CONFIRMED_KEY_KEK,
	PAYLOAD_MM_AUTHVAR_TARGET_DB = PAYLOAD_MM_AUTHVAR_CONFIRMED_KEY_DB,
	PAYLOAD_MM_AUTHVAR_TARGET_DBX = PAYLOAD_MM_AUTHVAR_CONFIRMED_KEY_DBX,
	PAYLOAD_MM_AUTHVAR_TARGET_DBT = PAYLOAD_MM_AUTHVAR_CONFIRMED_KEY_DBT,
};

enum payload_mm_authvar_target payload_mm_authvar_route_key_target(
	const uint8_t vendor_guid[16], const void *name, size_t name_size);
const struct payload_mm_authvar_store_entry *payload_mm_authvar_key_find(
	const struct payload_mm_authvar_store_index *index, uint32_t key);

#endif
