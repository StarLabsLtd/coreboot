/* SPDX-License-Identifier: GPL-2.0-only */

#include "ass_store.h"
#include "ass_owner.h"
#include "ass_service.h"

int ass_mode_byte(const struct ass_store_index *index,
	enum ass_mode_key key)
{
	const struct ass_store_entry *entry =
		ass_mode_find(index, key);

	if (!entry)
		return ASS_MODE_ABSENT;
	const uint8_t *data = ass_store_data(index, entry);

	if (!data || entry->attributes != ass_mode_attributes(key) ||
	    entry->data_size != 1 ||
	    (key == ASS_MODE_KEY_VENDOR_KEYS_NV && *data > 1) ||
	    !ass_bytes_are(ass_store_timestamp(index, entry), 16, 0))
		return ASS_MODE_INVALID;
	return *data;
}

static int read_modes(const struct ass_store_index *index, uint8_t *projected)
{
	if (!ass_store_index_valid(index))
		return ASS_MODE_INVALID;
	const int vendor = ass_mode_byte(index,
		ASS_MODE_KEY_VENDOR_KEYS_NV);

	if (vendor < 0)
		return ASS_MODE_INVALID;
	*projected = (ass_mode_find(index, ASS_MODE_KEY_PK) ?
		0 : ASS_MODE_SETUP) |
		(vendor == 1 ? ASS_MODE_VENDOR_KEYS : 0);
	return ass_mode_byte(index,
		ASS_MODE_KEY_SECURE_BOOT_ENABLE);
}

bool ass_modes_read(const struct ass_store_index *index,
	bool sealed, uint8_t *modes)
{
	uint8_t projected;
	const int enable = read_modes(index, &projected);

	if (enable == ASS_MODE_INVALID)
		return false;
	/* Enable supplies the cold-boot preference. PK transitions own the
	 * published SecureBoot bit after the owner has opened.
	 */
	if (sealed)
		return (*modes & ~ASS_MODE_SECURE_BOOT) == projected;
	if (!(projected & ASS_MODE_SETUP) &&
	    (enable == ASS_MODE_ABSENT || enable == 1))
		projected |= ASS_MODE_SECURE_BOOT;
	*modes = projected;
	return true;
}

bool ass_modes_valid(const struct ass_store_index *source,
	const struct ass_store_index *next, uint8_t old_modes, uint8_t new_modes,
	bool runtime)
{
	const uint8_t changed = old_modes ^ new_modes;
	const bool secure = new_modes & ASS_MODE_SECURE_BOOT;
	uint8_t projected;
	const int enable = read_modes(next, &projected);

	if (enable == ASS_MODE_INVALID ||
	    (new_modes & ~ASS_MODE_SECURE_BOOT) != projected)
		return false;
	if (runtime && (changed & ASS_MODE_VENDOR_KEYS))
		return false;
	if (runtime || !(changed & ASS_MODE_SETUP))
		return !(changed & ASS_MODE_SECURE_BOOT) &&
			enable == ass_mode_byte(source,
				ASS_MODE_KEY_SECURE_BOOT_ENABLE);
	if (new_modes & ASS_MODE_SETUP)
		return !secure && enable == ASS_MODE_ABSENT;
	return secure && enable == 1;
}
