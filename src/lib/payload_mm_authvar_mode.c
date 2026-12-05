/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_bundle.h>

#include "payload_mm_authvar_coordinator.h"
#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_ranges.h"

int payload_mm_authvar_mode_byte(const struct payload_mm_authvar_store_index *index,
	enum payload_mm_authvar_mode_key key)
{
	const struct payload_mm_authvar_store_entry *entry = payload_mm_authvar_mode_find(index, key);

	if (!entry)
		return AUTHVAR_MODE_ABSENT;
	const uint8_t *data = payload_mm_authvar_store_data(index, entry);

	if (!data || entry->attributes != payload_mm_authvar_mode_attributes(key) ||
	    entry->data_size != 1 || (key == PAYLOAD_MM_AUTHVAR_MODE_KEY_VENDOR_KEYS_NV && *data > 1) ||
	    !authvar_bytes_are(index->store + entry->record_offset + 16, 16, 0))
		return AUTHVAR_MODE_INVALID;
	return *data;
}

static int read_modes(const struct payload_mm_authvar_store_index *index, uint8_t *projected)
{
	if (!payload_mm_authvar_store_index_valid(index))
		return AUTHVAR_MODE_INVALID;
	const int vendor = payload_mm_authvar_mode_byte(index,
		PAYLOAD_MM_AUTHVAR_MODE_KEY_VENDOR_KEYS_NV);

	if (vendor < 0)
		return AUTHVAR_MODE_INVALID;
	*projected = (payload_mm_authvar_mode_find(index, PAYLOAD_MM_AUTHVAR_MODE_KEY_PK) ?
		0 : PAYLOAD_MM_AUTHVAR_MODE_SETUP) |
		(vendor == 1 ? PAYLOAD_MM_AUTHVAR_MODE_VENDOR_KEYS : 0);
	return payload_mm_authvar_mode_byte(index, PAYLOAD_MM_AUTHVAR_MODE_KEY_SECURE_BOOT_ENABLE);
}

bool payload_mm_authvar_modes_read(const struct payload_mm_authvar_store_index *index,
	bool sealed, uint8_t *modes)
{
	uint8_t projected;
	const int enable = read_modes(index, &projected);

	if (enable == AUTHVAR_MODE_INVALID)
		return false;
	/* Enable supplies the cold-boot preference. PK transitions own the
	 * published SecureBoot bit after the owner has opened.
	 */
	if (sealed)
		return (*modes & ~PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT) == projected;
	if (!(projected & PAYLOAD_MM_AUTHVAR_MODE_SETUP) &&
	    (enable == AUTHVAR_MODE_ABSENT || enable == 1))
		projected |= PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT;
	*modes = projected;
	return true;
}

bool payload_mm_authvar_modes_valid(const struct payload_mm_authvar_store_index *source,
	const struct payload_mm_authvar_store_index *next, uint8_t old_modes, uint8_t new_modes,
	bool runtime, bool defer_secure_boot)
{
	const uint8_t changed = old_modes ^ new_modes;
	const bool secure = new_modes & PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT;
	uint8_t projected;
	const int enable = read_modes(next, &projected);

	if (enable == AUTHVAR_MODE_INVALID ||
	    (new_modes & ~PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT) != projected)
		return false;
	if (runtime && (changed & PAYLOAD_MM_AUTHVAR_MODE_VENDOR_KEYS))
		return false;
	if (runtime || !(changed & PAYLOAD_MM_AUTHVAR_MODE_SETUP))
		return !(changed & PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT) &&
			enable == payload_mm_authvar_mode_byte(source,
				PAYLOAD_MM_AUTHVAR_MODE_KEY_SECURE_BOOT_ENABLE);
	if (new_modes & PAYLOAD_MM_AUTHVAR_MODE_SETUP)
		return !secure && enable == AUTHVAR_MODE_ABSENT;
	return secure == !defer_secure_boot && enable == secure;
}
