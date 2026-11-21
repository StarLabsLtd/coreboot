/* SPDX-License-Identifier: GPL-2.0-only */

#include "apcb.h"

#include <amdblocks/apob_cache.h>
#include <bootstate.h>
#include <commonlib/endian.h>
#include <commonlib/region.h>
#include <commonlib/bsd/xxhash.h>
#include <console/console.h>
#include <cpu/x86/cache.h>
#include <fmap.h>
#include <pc80/mc146818rtc.h>
#include <string.h>

/* The ABL wire record reserves either one or two sockets, independent of CPUs present. */
static bool normal_memory_boot(const struct apob_base_header *apob)
{
	const uint8_t *bytes = (const void *)apob;
	size_t offset = apob->offset_of_first_entry;
	bool found = false;

	if (offset < sizeof(*apob) || offset > apob->size)
		return false;
	while (offset < apob->size) {
		if (apob->size - offset < 48)
			return false;
		const uint8_t *entry = bytes + offset;
		size_t size = read_le32(entry + 12);
		if (size < 48 || size % 4 || size > apob->size - offset)
			return false;
		if (read_le32(entry) == 1 && read_le32(entry + 4) == 16 &&
		    read_le32(entry + 8) == 0) {
			if (found || (size != 168 && size != 264))
				return false;
			/* Stable trailer: DIMM change, recovery, BIST, policy, four DWORDs. */
			if (read_le32(entry + 48) != 0x60 || entry[size - 20] ||
			    entry[size - 19])
				return false;
			found = true;
		}
		offset += size;
	}
	return found;
}

static bool valid_apob(const struct apob_base_header *ram, size_t dram_size, size_t cache_size)
{
	return cache_size >= sizeof(*ram) + sizeof(uint64_t) &&
		ram->signature == APOB_SIGNATURE && ram->size >= sizeof(*ram) &&
		ram->size <= dram_size &&
		ram->size <= cache_size - sizeof(uint64_t) && normal_memory_boot(ram);
}

static bool saved_context_matches(const struct apob_base_header *ram, const void *nv,
				  size_t size)
{
	uint64_t hash = read_le64((const uint8_t *)nv + size - sizeof(uint64_t));
	return !memcmp(ram, nv, ram->size) && xxh64(ram, ram->size, 0) == hash;
}

static uint8_t saved_context_flags(uint8_t flags)
{
	/* Preserve discard/APCB-change flags; clear boot failure and mark saved. */
	return (flags & ~BIT(0)) | BIT(2);
}

/* Match AMI MemRestoreLib's sign-off, after an authenticated normal boot. */
static void restore_sign_off(void *unused)
{
	struct region_device region;
	const struct apob_base_header *ram = (void *)(uintptr_t)CONFIG_PSP_APOB_DRAM_ADDRESS;
	if (CONFIG(SOC_AMD_COMMON_BLOCK_APOB_NV_DISABLE) || !phoenix_apcb_authenticated() ||
	    fmap_locate_area_as_rdev("RW_MRC_CACHE", &region))
		return;
	size_t size = region_device_sz(&region);
	if (!valid_apob(ram, CONFIG_PSP_APOB_DRAM_SIZE, size))
		return;

	void *nv = rdev_mmap_full(&region);
	if (!nv)
		return;
	/* The preceding cache update may have left old WP-cached ROM lines. */
	clflush_region((uintptr_t)nv, size);
	bool valid = saved_context_matches(ram, nv, size);
	rdev_munmap(&region, nv);
	if (!valid) {
		printk(BIOS_ERR, "APCB init: memory context sign-off refused; cache unverified\n");
		return;
	}

	uint8_t flags = cmos_read(0x8d);
	cmos_write(saved_context_flags(flags), 0x8d);
	printk(BIOS_NOTICE, "APCB init: verified memory context sign-off %02x->%02x\n",
	       flags, cmos_read(0x8d));
}

BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_BOOT, BS_ON_ENTRY, restore_sign_off, NULL);
