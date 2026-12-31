/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <amdblocks/psp.h>
#include <amdblocks/iomap.h>
#include <amdblocks/lpc.h>
#include <bootmode.h>
#include <console/console.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/mtrr.h>
#include <cpu/x86/smm.h>
#include <device/device.h>
#include <drivers/efi/capsules.h>
#include <option.h>
#include <types.h>

void mp_init_cpus(struct bus *cpu_bus)
{
	extern const struct mp_ops amd_mp_ops_with_smm;
	if (mp_init_with_smm(cpu_bus, &amd_mp_ops_with_smm) != CB_SUCCESS)
		die_with_post_code(POSTCODE_HW_INIT_FAILURE,
				"mp_init_with_smm failed. Halting.\n");

	/* pre_mp_init made the flash not cacheable. Reset to WP for performance. */
	mtrr_use_temp_range(FLASH_BELOW_4GB_MAPPING_REGION_BASE,
			    FLASH_BELOW_4GB_MAPPING_REGION_SIZE, MTRR_TYPE_WRPROT);

	if (CONFIG(SOC_AMD_COMMON_BLOCK_SPI_MMAP_USE_ROM3)) {
		size_t rom3_size = 0;
		uint64_t rom3_start = lpc_get_rom3_region(&rom3_size);

		if (rom3_start && rom3_size) {
			/* The flash is now no longer cacheable. Reset to WP for performance. */
			rom3_size = 1 << log2_ceil(rom3_size);
			mtrr_use_temp_range(rom3_start, rom3_size, MTRR_TYPE_WRPROT);
		}
	}

	if (CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR)) {
		/* A resume never installs an update. */
		if (!acpi_is_wakeup_s3())
			efi_parse_capsules();
		/* A Setup option turns on ROM Armor 2, as the OS can't read the flash with it. */
		if (!CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR2) ||
		    get_uint_option("rom_armor", 0))
			psp_rom_armor_init(get_boot_mode() == LB_BOOT_MODE_FLASH_UPDATE);
	}
	/*
	 * Non-S3 boots register SMMINFO. The handler is reloaded on S3, so restore
	 * the incoming PSP command-ready path without registering again.
	 */
	if (!acpi_is_wakeup_s3())
		apm_control(APM_CNT_SMMINFO);
	else if (CONFIG(SOC_AMD_COMMON_BLOCK_PSP_SMI))
		apm_control(APM_CNT_PSP_SMI_RESUME);
}
