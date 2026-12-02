/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_BUNDLE_H
#define BOOT_PAYLOAD_MM_AUTHVAR_BUNDLE_H

#include <boot/payload_mm_authvar_policy.h>

#define PAYLOAD_MM_AUTHVAR_MODE_SETUP		(1U << 0)
#define PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT	(1U << 1)
#define PAYLOAD_MM_AUTHVAR_MODE_VENDOR_KEYS	(1U << 2)

static inline uint32_t payload_mm_authvar_mode_attributes(enum payload_mm_authvar_mode_key key)
{
	return PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE |
		PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS |
		(key == PAYLOAD_MM_AUTHVAR_MODE_KEY_VENDOR_KEYS_NV ?
		 PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED : 0);
}

bool payload_mm_authvar_bundle_key_reserved(const uint8_t vendor_guid[16],
	const void *name, size_t name_size, bool permit_factory_defaults);

#endif
