/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef PAYLOAD_MM_AUTHVAR_COORDINATOR_H
#define PAYLOAD_MM_AUTHVAR_COORDINATOR_H

#include <boot/payload_mm_authvar_policy.h>

enum { AUTHVAR_MODE_INVALID = -2, AUTHVAR_MODE_ABSENT = -1 };

int payload_mm_authvar_mode_byte(const struct payload_mm_authvar_store_index *index,
	enum payload_mm_authvar_mode_key key);
bool payload_mm_authvar_modes_read(const struct payload_mm_authvar_store_index *index,
	bool sealed, uint8_t *modes);

/* Bind sealed mode bits to a scanned candidate before publishing the bank. */
bool payload_mm_authvar_modes_valid(const struct payload_mm_authvar_store_index *source,
	const struct payload_mm_authvar_store_index *next, uint8_t old_modes, uint8_t new_modes,
	bool runtime, bool defer_secure_boot);

#endif
