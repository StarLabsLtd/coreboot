/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_CAPSULE_REGIONS_H
#define EFI_CAPSULE_REGIONS_H

static inline const char *efi_capsule_region_names(void)
{
	/* Publish the installed policy even when producing a standalone EC capsule. */
	return CONFIG_DRIVERS_EFI_CAPSULE_REGIONS;
}

#endif
