/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef DRIVERS_EFI_FW_VERSION_H
#define DRIVERS_EFI_FW_VERSION_H

#include <stdint.h>

static inline uint32_t efi_fw_version_from_localversion(void)
{
	const char *localversion = CONFIG_LOCALVERSION;
	uint32_t major = 0;
	uint32_t minor = 0;
	const char *p = localversion;

	while (*p != '\0' && (*p < '0' || *p > '9'))
		p++;

	while (*p >= '0' && *p <= '9') {
		major = major * 10 + (*p - '0');
		p++;
	}

	if (*p != '.')
		return 0;
	p++;

	while (*p >= '0' && *p <= '9') {
		minor = minor * 10 + (*p - '0');
		p++;
	}

	if (major > 0xffff || minor > 0xffff)
		return 0;

	return (major << 16) | minor;
}

static inline void efi_resolve_fw_versions(uint32_t *version, uint32_t *lowest_supported_version)
{
	*version = CONFIG_DRIVERS_EFI_MAIN_FW_VERSION;
	if (!*version)
		*version = efi_fw_version_from_localversion();
	*lowest_supported_version = CONFIG_DRIVERS_EFI_MAIN_FW_LSV;
	if (!*lowest_supported_version)
		*lowest_supported_version = *version;
}

#endif /* DRIVERS_EFI_FW_VERSION_H */
