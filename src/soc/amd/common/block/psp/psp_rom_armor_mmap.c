/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <cpu/x86/cache.h>
#include <cpu/x86/mp.h>
#include "psp_def.h"

/* Keep each access within one of the separate ROM2 and ROM3 windows. */
static size_t mmap_chunk_size(size_t offset, size_t len)
{
	return MIN(len, 4 * KiB - offset % (4 * KiB));
}

ssize_t psp_rom_armor_mmap_readat(const struct region_device *rd, void *buf,
				  size_t offset, size_t len)
{
	const struct region_device *flash = boot_device_ro();

	for (size_t done = 0; done < len;) {
		size_t addr = offset + done;
		size_t chunk = mmap_chunk_size(addr, len - done);

		/* The OS sets the window's cache type, so SMM drops cached lines first. */
		if (ENV_SMM)
			psp_rom_armor_invalidate_mmap(addr, chunk);
		if (rdev_readat(flash, (uint8_t *)buf + done, addr, chunk) != chunk)
			return -1;
		done += chunk;
	}
	return len;
}

void psp_rom_armor_invalidate_mmap(size_t offset, size_t len)
{
	const struct region_device *flash = boot_device_ro();

	while (len) {
		size_t chunk = mmap_chunk_size(offset, len);
		void *mapping = rdev_mmap(flash, offset, chunk);

		if (mapping) {
			clflush_region((uintptr_t)mapping, chunk);
			rdev_munmap(flash, mapping);
		}
		offset += chunk;
		len -= chunk;
	}
	mfence();
}
