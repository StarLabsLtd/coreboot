/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <cpu/x86/smm.h>
#include <efi_variable_service.h>
#include <fmap.h>
#include <intelblocks/fast_spi.h>
#include <string.h>

#include "state.h"
#include "native_capsule.h"
#include "native_smm.h"

static uintptr_t ram_end;

static const void *map_capsule(uint64_t address, size_t size)
{
	uintptr_t mailbox;
	size_t mailbox_size;

	smm_get_efi_variable_service_buffer(&mailbox, &mailbox_size);
	if (!ass_capsule_source_in_ram(address, size, 1 * MiB, ram_end, mailbox,
	    mailbox_size) || smm_points_to_smram((const void *)(uintptr_t)address, size))
		return NULL;
	return (const void *)(uintptr_t)address;
}

const struct ass_capsule_platform *ass_native_smm_capsule_platform(
	const struct efi_variable_service_state *state, ass_capsule_program_fn *program)
{
	static struct ass_capsule_platform platform;
	static uint8_t installed_fmap[FMAP_SECTION_FMAP_SIZE];

	if (!state || !program || state->capsule_ram_end <= 1 * MiB)
		return NULL;

	const struct region_device *flash = boot_device_rw();
	size_t bios_size;
	const size_t bios_offset = fast_spi_get_bios_region(&bios_size);
	if (!bios_size || bios_offset >= CONFIG_ROM_SIZE ||
	    bios_size > CONFIG_ROM_SIZE - bios_offset)
		return NULL;
	if (!flash || rdev_readat(flash, installed_fmap, FMAP_SECTION_FMAP_START,
	    sizeof(installed_fmap)) != sizeof(installed_fmap))
		return NULL;
	platform = (struct ass_capsule_platform) {
		.geometry = {
			.flash_size = CONFIG_ROM_SIZE, .block_size = EFI_CAPSULE_BLOCK_SIZE,
			.compiled_floor = state->capsule_version_floor,
			.installed_fmap = installed_fmap,
		},
		.installed_fmap_size = sizeof(installed_fmap),
		.store = { FMAP_SECTION_SMMSTORE_START, FMAP_SECTION_SMMSTORE_SIZE },
		.bios = { bios_offset, bios_size },
		.map_source = map_capsule, .program = program,
	};
	memcpy(platform.geometry.image_guid, state->capsule_guid, sizeof(state->capsule_guid));
	ram_end = state->capsule_ram_end;
	return &platform;
}
