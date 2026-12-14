/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <cpu/x86/smm.h>
#include <efi_variable_service.h>
#include <fmap.h>
#include <string.h>

#include "ass_handoff.h"
#include "ass_capsule.h"

static uintptr_t ram_end;

const void *ass_capsule_map(uint64_t address, size_t size)
{
	uintptr_t mailbox;
	size_t mailbox_size;

	smm_get_ass_mailbox(&mailbox, &mailbox_size);
	if (!ass_capsule_source_in_ram(address, size, 1 * MiB, ram_end, mailbox,
	    mailbox_size) || smm_points_to_smram((const void *)(uintptr_t)address, size))
		return NULL;
	return (const void *)(uintptr_t)address;
}

const struct ass_capsule_platform *ass_smm_capsule_platform(
	const struct ass_handoff *handoff)
{
	static struct ass_capsule_platform platform;
	static uint8_t installed_fmap[FMAP_SECTION_FMAP_SIZE];

	if (!handoff || handoff->capsule_ram_end <= 1 * MiB)
		return NULL;

	const struct region_device *flash = boot_device_rw();
	const struct region bios = efi_variable_service_soc_bios_region();
	if (!region_sz(&bios) || region_offset(&bios) >= CONFIG_ROM_SIZE ||
	    region_sz(&bios) > CONFIG_ROM_SIZE - region_offset(&bios))
		return NULL;
	if (!flash || rdev_readat(flash, installed_fmap, FMAP_SECTION_FMAP_START,
	    sizeof(installed_fmap)) != sizeof(installed_fmap))
		return NULL;
	platform = (struct ass_capsule_platform) {
		.geometry = {
			.flash_size = CONFIG_ROM_SIZE, .block_size = ASS_CAPSULE_BLOCK_SIZE,
			.installed_fmap = installed_fmap,
		},
		.installed_fmap_size = sizeof(installed_fmap),
		.store = { FMAP_SECTION_SMMSTORE_START, FMAP_SECTION_SMMSTORE_SIZE },
		.bios = { region_offset(&bios), region_sz(&bios) },
	};
	memcpy(platform.geometry.image_guid, handoff->capsule_guid,
	       sizeof(handoff->capsule_guid));
	ram_end = handoff->capsule_ram_end;
	return &platform;
}
