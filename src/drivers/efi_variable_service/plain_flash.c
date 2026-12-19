/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * The platform hooks for flash that SMM can always write. With AMD ROM Armor, only the
 * PSP writes the flash, and it takes commands only from SMM. Without it, SMM uses the SPI
 * controller at the address that it read before the payload ran. QEMU has no protection
 * at all. None has a write window to open or an SPI controller address to seal.
 */

#include <boot_device.h>
#include <commonlib/region.h>
#include <efi_variable_service.h>

bool ass_soc_spi_begin(struct ass_spi_window *window)
{
	return true;
}

bool ass_soc_spi_end(const struct ass_spi_window *window)
{
	return true;
}

/* With ROM Armor, SMM has no writable boot device until the PSP enforces it. */
bool ass_soc_flash_allowed(void)
{
	return boot_device_rw() != NULL;
}

bool ass_soc_request_allowed(void)
{
	return ass_soc_flash_allowed();
}

bool ass_soc_seal_spi_bar(uint32_t *retained, bool resume)
{
	return ass_soc_flash_allowed();
}

/* The PSP refuses a write that its policy does not allow, but does not list the ranges. */
bool ass_soc_range_write_protected(const struct region *range)
{
	return false;
}

/* There is no flash descriptor. coreboot owns the whole flash. */
struct region ass_soc_bios_region(void)
{
	const struct region_device *flash = boot_device_rw();

	if (!flash || region_device_sz(flash) != CONFIG_ROM_SIZE)
		return region_create(0, 0);
	return region_create(0, CONFIG_ROM_SIZE);
}

bool ass_soc_image_bios_region(const uint8_t *image, struct region *bios)
{
	return false;
}
