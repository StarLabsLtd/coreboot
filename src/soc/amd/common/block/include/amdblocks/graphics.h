/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef AMD_BLOCK_GRAPHICS_H
#define AMD_BLOCK_GRAPHICS_H

#include <device/device.h>
#include <device/pci_rom.h>

void fsp_graphics_init(struct device *const dev);
void amd_pei_gop_init(struct device *const dev);

/* The GOP driver changes the ATOMBIOS tables, so the VBIOS needs a new checksum. */
void graphics_update_vbios_checksum(struct rom_header *vbios);

#endif /* AMD_BLOCK_GRAPHICS_H */
