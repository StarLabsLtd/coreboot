/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <cbfs.h>
#include <commonlib/mem_pool.h>
#include <endian.h>
#include <fmap_config.h>
#include <spi_flash.h>
#include <amdblocks/psp.h>
#include <amdblocks/spi.h>

#if CONFIG_ROM_SIZE >= (16 * MiB)
#define ROM_SIZE (16 * MiB)
#else
#define ROM_SIZE CONFIG_ROM_SIZE
#endif

/* The ROM is memory mapped just below 4GiB. Form a pointer for the base. */
#define rom_base ((void *)(uintptr_t)(0x100000000ULL-ROM_SIZE))

static const struct mem_region_device boot_dev =
	MEM_REGION_DEV_RO_INIT(rom_base, ROM_SIZE);

#if CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR2) && (ENV_RAMSTAGE || ENV_SMM)
/*
 * ROM Armor 2 blocks the memory mapped flash. Users keep this device across that point,
 * so choose how to read the flash on each access. A mapping made later is a copy in RAM.
 */
#if ENV_SMM
/* SMM only maps the FMAP. */
static uint8_t fmap_copy[FMAP_SECTION_FMAP_SIZE] __aligned(CONFIG_CBFS_CACHE_ALIGN);
static struct mem_pool flash_cache =
	MEM_POOL_INIT(fmap_copy, sizeof(fmap_copy), CONFIG_CBFS_CACHE_ALIGN);
#else
#define flash_cache cbfs_cache
#endif

static ssize_t armor_readat(const struct region_device *rd, void *buf, size_t offset,
			    size_t len)
{
	if (!psp_get_hsti_state_rom_armor_enforced())
		return rdev_readat(&boot_dev.rdev, buf, offset, len);

	return rdev_readat(ENV_SMM ? &rom_armor_smm_rw : &rom_armor_apm_call_rw, buf, offset,
			   len);
}

static void *armor_mmap(const struct region_device *rd, size_t offset, size_t len)
{
	if (!psp_get_hsti_state_rom_armor_enforced())
		return rdev_mmap(&boot_dev.rdev, offset, len);

	return mmap_helper_rdev_mmap(rd, offset, len);
}

static const struct region_device_ops armor_ops = {
	.readat = armor_readat,
	.mmap = armor_mmap,
	/* Does nothing for a pointer into the memory mapped flash. */
	.munmap = mmap_helper_rdev_munmap,
};

static const struct mmap_helper_region_device armor_boot_dev =
	MMAP_HELPER_DEV_INIT(&armor_ops, 0, ROM_SIZE, &flash_cache);

#define BOOT_DEV_RO	(&armor_boot_dev.rdev)
#else
#define BOOT_DEV_RO	(&boot_dev.rdev)
#endif

static bool is_rom2_remapped(uint32_t rom2_start, uint32_t offset)
{
	uint32_t rom2_mask = (CONFIG_ROM_SIZE - 1) & 0xff000000;

	return ((fch_spi_get_rom2_page(rom2_start) & rom2_mask) != (offset & rom2_mask));
}

const struct region_device *boot_device_ro(void)
{
	/*
	 * When ROM Armor is enabled, don't call FCH SPI functions
	 * because the SPIBAR is no longer accessible.
	 */
	if (!psp_get_hsti_state_rom_armor_enforced()) {
		/*
		 * The following code assumes that ROM2 is mapped at flash offset 0.
		 * This is the default configuration currently enforced by soft-straps.
		 */
		if (is_rom2_remapped((uint32_t)(uintptr_t)rom_base, 0))
			die("Non default ROM2 remapping is not supported!");

		/* FSP might reconfigure 4DW burst, so initialize again in every stage */
		fch_spi_configure_4dw_burst();
	}

	return BOOT_DEV_RO;
}

uint32_t spi_flash_get_mmap_windows(struct flash_mmap_window *table)
{
	table->flash_base = 0;
	table->host_base = (uint32_t)(uintptr_t)rom_base;
	table->size = ROM_SIZE;

	return 1;
}
