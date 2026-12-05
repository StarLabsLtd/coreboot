/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <commonlib/endian.h>
#include <cpu/x86/smm.h>
#include <drivers/efi/capsule_regions.h>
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

static bool read_flash(size_t offset, void *data, size_t size)
{
#if CONFIG(SOC_AMD_PHOENIX_OPENSIL)
	const struct region_device *flash = psp_smm_flash_device();
#else
	const struct region_device *flash = boot_device_rw();
#endif

	/* Use the same SPI view as the writer, not cached mapped ROM. */
	return flash && rdev_readat(flash, data, offset, size) == (ssize_t)size;
}

/* Leave absent regions empty. A manifest selecting one must fail before
 * layout fallback. An unreadable or ambiguous running map is a platform error.
 */
static bool running_ranges(const char (*names)[16], struct ass_capsule_range *ranges,
	size_t count)
{
	struct fmap map;
	const size_t start = FMAP_SECTION_FMAP_START;

	_Static_assert(sizeof(map) <= FMAP_SECTION_FMAP_SIZE, "FMAP header must fit");
	if (!read_flash(start, &map, sizeof(map)) ||
	    memcmp(map.signature, FMAP_SIGNATURE, sizeof(map.signature)) ||
	    map.ver_major != FMAP_VER_MAJOR || map.ver_minor > FMAP_VER_MINOR ||
	    read_le32(&map.size) != CONFIG_ROM_SIZE ||
	    read_le16(&map.nareas) > (FMAP_SECTION_FMAP_SIZE - sizeof(map)) / sizeof(struct fmap_area))
		return false;
	memset(ranges, 0, count * sizeof(*ranges));
	for (size_t i = 0; i < read_le16(&map.nareas); i++) {
		struct fmap_area area;

		if (!read_flash(start + sizeof(map) + i * sizeof(area), &area, sizeof(area)))
			return false;
		for (size_t j = 0; j < count; j++) {
			if (strncmp((const char *)area.name, names[j], sizeof(area.name)))
				continue;
			uint32_t offset = read_le32(&area.offset), size = read_le32(&area.size);

			if (ranges[j].size || !size || offset >= CONFIG_ROM_SIZE ||
			    size > CONFIG_ROM_SIZE - offset)
				return false;
			ranges[j] = (struct ass_capsule_range) { offset, size };
		}
	}
	return true;
}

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
	static char names[ASS_CAPSULE_MAX_RANGES][16];
	static struct ass_capsule_range ranges[ARRAY_SIZE(names)];
	const char *input = efi_capsule_region_names();
	size_t count = 0;

	if (!state || !program ||
	    state->capsule_ram_end <= 1 * MiB)
		return NULL;
	memset(names, 0, sizeof(names));
	while (*input) {
		size_t length = 0;

		while (*input == ' ' || *input == '\t')
			input++;
		if (!*input)
			break;
		if (count == ARRAY_SIZE(names))
			return NULL;
		while (*input && *input != ' ' && *input != '\t') {
			if (length == sizeof(names[0]) - 1 || *input <= ' ' || *input > '~')
				return NULL;
			names[count][length++] = *input++;
		}
		for (size_t i = 0; i < count; i++)
			if (!strcmp(names[i], names[count]))
				return NULL;
		count++;
	}
	if (!count || !running_ranges(names, ranges, count))
		return NULL;
#if CONFIG(SOC_AMD_PHOENIX_OPENSIL)
	const size_t bios_offset = 0, bios_size = CONFIG_ROM_SIZE;
#else
	size_t bios_size;
	const size_t bios_offset = fast_spi_get_bios_region(&bios_size);
#endif
	if (!bios_size || bios_offset >= CONFIG_ROM_SIZE || bios_size > CONFIG_ROM_SIZE - bios_offset)
		return NULL;
	trust = (struct payload_mm_crypto_span) {
		.data = ass_capsule_trust_start,
		.size = (uintptr_t)ass_capsule_trust_end - (uintptr_t)ass_capsule_trust_start,
	};
	platform = (struct ass_capsule_platform) {
		.geometry = {
			.flash_size = CONFIG_ROM_SIZE, .block_size = EFI_CAPSULE_BLOCK_SIZE,
			.compiled_floor = state->capsule_version_floor,
			.allow_unrelated_fmap_changes = true,
			.read_flash = read_flash,
		},
		.fmap = { FMAP_SECTION_FMAP_START, FMAP_SECTION_FMAP_SIZE },
		.store = { FMAP_SECTION_SMMSTORE_START, FMAP_SECTION_SMMSTORE_SIZE },
		.bios = { bios_offset, bios_size },
		.names = names, .ranges = ranges, .count = count,
		.root = &trust, .map_source = map_capsule, .program = program,
	};
	memcpy(platform.geometry.image_guid, state->capsule_guid, sizeof(state->capsule_guid));
	capsule_state = state;
	return &platform;
}
