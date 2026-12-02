/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_STATE_H
#define EFI_VARIABLE_SERVICE_STATE_H

#include <efi_variable_service.h>
#include <stdint.h>

#define EFI_CAPSULE_BLOCK_SIZE (64 * 1024)
#define EFI_VARIABLE_SERVICE_STATE_SIGNATURE 0x53564645

struct efi_variable_service_state {
	uint32_t signature;
	uint32_t buffer;
	uint32_t spi_bar;
	uint32_t store_offset;
	uint32_t store_size;
	uint32_t store_block_size;
	uint32_t capsule_ram_end;
	uint32_t capsule_version_floor;
	uint8_t capsule_guid[16];
};

_Static_assert(sizeof(struct efi_variable_service_state) <= EFI_VARIABLE_SERVICE_STATE_AREA_SIZE,
	"Native ASS metadata exceeds its reserved page");

#endif
