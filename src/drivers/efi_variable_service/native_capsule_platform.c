/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <cpu/x86/smm.h>
#include <efi_variable_service.h>
#include <fmap.h>
#if CONFIG(SOC_AMD_PHOENIX_OPENSIL)
#include <amdblocks/psp.h>
#else
#include <intelblocks/fast_spi.h>
#endif
#include <payload_mm_cms.h>
#include <string.h>

#include "state.h"
#include "native_capsule.h"
#include "native_smm.h"

extern const uint8_t ass_capsule_trust_start[], ass_capsule_trust_end[];

static const struct efi_variable_service_state *capsule_state;

static const void *map_capsule(uint64_t address, size_t size)
{
	uintptr_t mailbox;
	size_t mailbox_size;

	smm_get_efi_variable_service_buffer(&mailbox, &mailbox_size);
	if (!ass_capsule_source_in_ram(address, size, 1 * MiB, capsule_state->capsule_ram_end,
	    mailbox, mailbox_size) || smm_points_to_smram((const void *)(uintptr_t)address, size))
		return NULL;
	if (CONFIG(SOC_AMD_PHOENIX_OPENSIL))
		return (const void *)(uintptr_t)address;

	for (size_t i = 0; i < capsule_state->capsule_ram_count; i++) {
		const struct capsule_ram_range *range = &capsule_state->capsule_ram[i];

		if (address >= range->start && address < range->end && size <= range->end - address)
			return (const void *)(uintptr_t)address;
	}
	return NULL;
}

const struct ass_capsule_platform *ass_native_smm_capsule_platform(
	const struct efi_variable_service_state *state, ass_capsule_program_fn *program)
{
	static struct ass_capsule_platform platform;
	static struct payload_mm_crypto_span trust;
	static uint8_t installed_fmap[FMAP_SECTION_FMAP_SIZE];

	if (!state || !program || state->capsule_ram_end <= 1 * MiB)
		return NULL;

#if CONFIG(SOC_AMD_PHOENIX_OPENSIL)
	const size_t bios_offset = 0, bios_size = CONFIG_ROM_SIZE;
	const struct region_device *flash = psp_smm_flash_device();
#else
	const struct region_device *flash = boot_device_rw();
	size_t bios_size;
	const size_t bios_offset = fast_spi_get_bios_region(&bios_size);
#endif
	if (!bios_size || bios_offset >= CONFIG_ROM_SIZE || bios_size > CONFIG_ROM_SIZE - bios_offset)
		return NULL;
	if (!flash || rdev_readat(flash, installed_fmap, FMAP_SECTION_FMAP_START,
	    sizeof(installed_fmap)) != sizeof(installed_fmap))
		return NULL;
	trust = (struct payload_mm_crypto_span) {
		.data = ass_capsule_trust_start,
		.size = (uintptr_t)ass_capsule_trust_end - (uintptr_t)ass_capsule_trust_start,
	};
	platform = (struct ass_capsule_platform) {
		.geometry = {
			.flash_size = CONFIG_ROM_SIZE, .block_size = EFI_CAPSULE_BLOCK_SIZE,
			.compiled_floor = state->capsule_version_floor,
			.installed_fmap = installed_fmap,
		},
		.installed_fmap_size = sizeof(installed_fmap),
		.store = { FMAP_SECTION_SMMSTORE_START, FMAP_SECTION_SMMSTORE_SIZE },
		.bios = { bios_offset, bios_size },
		.root = &trust, .map_source = map_capsule, .program = program,
	};
	memcpy(platform.geometry.image_guid, state->capsule_guid, sizeof(state->capsule_guid));
	capsule_state = state;
	return &platform;
}
