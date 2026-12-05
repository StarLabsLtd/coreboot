/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/psp.h>
#include <boot_device.h>
#include <cpu/x86/cache.h>
#include "psp_def.h"
#include "psp_rom_armor_apmc.h"

ssize_t psp_rom_armor_mmap_readat(const struct region_device *rd, void *buf,
				 size_t offset, size_t length)
{
	if (ENV_SMM && CONFIG(ASS) && !psp_rom_armor_smm_direct_access() &&
	    !psp_rom_armor_spi_transaction_available())
		return -1;

	const struct region_device *flash = boot_device_ro();
	size_t limit = MIN(region_device_sz(rd), region_device_sz(flash));

	if (!buf || !length || length > limit || offset > limit - length)
		return -1;

	/* Do not span the separate ROM2 and ROM3 mapping windows. */
	for (size_t done = 0; done < length;) {
		size_t addr = offset + done;
		size_t chunk = MIN(length - done, 4 * KiB - (addr & (4 * KiB - 1)));

		if (rdev_readat(flash, (uint8_t *)buf + done, addr, chunk) != chunk)
			return -1;
		done += chunk;
	}
	return length;
}

/* Each caller invalidates its own stage's mapped flash aliases. */
void psp_rom_armor_invalidate_mmap(size_t offset, size_t length)
{
	if (!CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR3) ||
	    length > CONFIG_ROM_SIZE || offset > CONFIG_ROM_SIZE - length)
		return;

	const struct region_device *flash = boot_device_ro();

	while (length) {
		/* Do not span the separate ROM2 and ROM3 mapping windows. */
		size_t size = MIN(length, 4 * KiB - (offset & (4 * KiB - 1)));
		void *mapping = rdev_mmap(flash, offset, size);
		if (mapping) {
			clflush_region((uintptr_t)mapping, size);
			rdev_munmap(flash, mapping);
		}
		offset += size;
		length -= size;
	}
	asm volatile ("mfence" ::: "memory");
}
