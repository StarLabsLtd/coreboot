/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <bootmode.h>
#include <bootstate.h>
#include <cbmem.h>
#include <console/console.h>
#include <drivers/efi/capsules.h>
#include <efi_variable_service.h>
#include <intelblocks/cfg.h>
#include <intelblocks/fast_spi.h>
#include <intelblocks/lpc_lib.h>
#include <intelblocks/pcr.h>
#include <intelblocks/rtc.h>
#include <intelblocks/systemagent.h>
#include <intelpch/lockdown.h>
#include <intelblocks/gpmr.h>
#include <option.h>
#include <reset.h>
#include <security/lockdown/lockdown.h>
#include <soc/pci_devs.h>
#include <soc/pcr_ids.h>
#include <soc/soc_chip.h>

/*
 * This function will get lockdown config specific to soc.
 *
 * Return values:
 *  0 = CHIPSET_LOCKDOWN_COREBOOT = Use coreboot to lockdown IPs
 *  1 = CHIPSET_LOCKDOWN_FSP = use FSP's lockdown functionality to lockdown IPs
 */
int get_lockdown_config(void)
{
	const struct soc_intel_common_config *common_config;
	common_config = chip_get_common_soc_structure();

	return common_config->chipset_lockdown;
}

static void gpmr_lockdown_cfg(void)
{
	if (!CONFIG(SOC_INTEL_COMMON_BLOCK_GPMR))
		return;

	/*
	 * GCS reg
	 *
	 * When set, prevents GCS.BBS from being changed
	 * GCS.BBS: (Boot BIOS Strap) This field determines the destination
	 * of accesses to the BIOS memory range.
	 *	Bits Description
	 *	"0b": SPI
	 *	"1b": LPC/eSPI
	 */
	gpmr_or32(GPMR_GCS, GPMR_GCS_BILD);

	/*
	 * Set Secure Register Lock (SRL) bit in DMI control register to lock
	 * DMI configuration and bypass when IOC instead of DMI
	 */
	if (!CONFIG(SOC_INTEL_COMMON_BLOCK_IOC))
		gpmr_or32(GPMR_DMICTL, GPMR_DMICTL_SRLOCK);
}

/*
 * Protect the flash with locked ranges. Return false if SMM must protect it instead: when
 * the option is off, on a boot that installs a capsule, or if the ranges cannot be locked.
 * S3 resume does what the cold boot did, as bios_lock may have changed in setup since then.
 */
static bool lock_flash_ranges(int chipset_lockdown)
{
	if (!CONFIG(ASS_FLASH_RANGES) || chipset_lockdown != CHIPSET_LOCKDOWN_COREBOOT)
		return false;

	const bool resume = acpi_is_wakeup_s3();
	uint32_t *used;

	if (resume) {
		/* ASS resets the board if this differs from what it keeps in SMRAM. */
		used = cbmem_find(CBMEM_ID_ASS_RANGES);
		if (!used || !*used)
			return false;
	} else {
		if (CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)) {
			/* ASS only checks for disk delivery. Replay has updated OsIndications. */
			efi_parse_capsules();
			if (get_boot_mode() == LB_BOOT_MODE_FLASH_UPDATE) {
				printk(BIOS_INFO, "FAST_SPI: no locked ranges, installing a capsule\n");
				return false;
			}
		}
		if (!enable_smm_bios_protection()) {
			printk(BIOS_INFO, "FAST_SPI: no locked ranges, the BIOS lock is off\n");
			return false;
		}
		used = cbmem_add(CBMEM_ID_ASS_RANGES, sizeof(*used));
		if (!used)
			goto failed;
		*used = 0;
	}
	if (fast_spi_cycle_in_progress())
		goto failed;
	fast_spi_clear_outstanding_status();
	/* On S3, restore all the locks before the operating system resumes. */
	if (!fast_spi_lock_code_ranges() || (resume && !ass_soc_seal_flash()))
		goto failed;
	*used = 1;
	printk(BIOS_INFO, "FAST_SPI: locked ranges protect the flash\n");
	return true;

failed:
	if (resume) {
		printk(BIOS_ERR, "Cannot lock the flash on S3 resume\n");
		board_reset();
	}
	printk(BIOS_ERR, "Cannot lock the flash ranges, SMM protects the flash instead\n");
	return false;
}

static void fast_spi_lockdown_cfg(int chipset_lockdown, bool ranges)
{
	if (!CONFIG(SOC_INTEL_COMMON_BLOCK_FAST_SPI))
		return;

	/* Set FAST_SPI opcode menu */
	fast_spi_set_opcode_menu();

	/* Locking the ranges already cleared the status, and the payload locks the BAR. */
	if (!ranges) {
		fast_spi_pr_dlock();

		/* Check if SPI transaction is pending */
		fast_spi_cycle_in_progress();

		/* Clear any outstanding status bits like AEL, FCERR, FDONE, H_AEL, etc. */
		fast_spi_clear_outstanding_status();

		/* Lock FAST_SPIBAR */
		fast_spi_lock_bar();
	}

	/* Set Vendor Component Lock (VCL) */
	fast_spi_vscc0_lock();

	/* Set BIOS Interface Lock, BIOS Lock */
	if (chipset_lockdown == CHIPSET_LOCKDOWN_COREBOOT) {
		/* BIOS Interface Lock */
		fast_spi_set_bios_interface_lock_down();

		/* A driver in the operating system must be able to write the open window. */
		if (ranges)
			return;

		/* Only allow writes in SMM */
		if (enable_smm_bios_protection()) {
			fast_spi_set_eiss();
			fast_spi_enable_wp();
		}

		/* BIOS Lock */
		fast_spi_set_lock_enable();

		/* EXT BIOS Lock */
		fast_spi_set_ext_bios_lock_enable();
	}
}

static void lpc_lockdown_config(int chipset_lockdown, bool ranges)
{
	/* Set BIOS Interface Lock, BIOS Lock */
	if (chipset_lockdown == CHIPSET_LOCKDOWN_COREBOOT) {
		/* BIOS Interface Lock */
		lpc_set_bios_interface_lock_down();

		/* Only allow writes in SMM */
		if (!ranges && enable_smm_bios_protection()) {
			lpc_set_eiss();
			lpc_enable_wp();
		}

		/* BIOS Lock */
		lpc_set_lock_enable();
	}
}

static void sa_lockdown_config(int chipset_lockdown)
{
	if (!CONFIG(SOC_INTEL_COMMON_BLOCK_SA))
		return;

	if (chipset_lockdown == CHIPSET_LOCKDOWN_COREBOOT)
		sa_lock_pam();
}

static void rtc_lockdown_config(void)
{
	if (CONFIG(SOC_INTEL_COMMON_BLOCK_RTC_LOCK_PROTECTED_MEMORY))
		rtc_conf_lock_cmos_memory();
}

/*
 * platform_lockdown_config has 2 major part.
 * 1. Common SoC lockdown configuration.
 * 2. SoC specific lockdown configuration as per Silicon
 * guideline.
 */
static void platform_lockdown_config(void *unused)
{
	int chipset_lockdown;
	chipset_lockdown = get_lockdown_config();

	const bool ranges = lock_flash_ranges(chipset_lockdown);

	/* SPI lock down configuration */
	fast_spi_lockdown_cfg(chipset_lockdown, ranges);

	/* LPC/eSPI lock down configuration */
	lpc_lockdown_config(chipset_lockdown, ranges);

	/* GPMR lock down configuration */
	gpmr_lockdown_cfg();

	/* SA lock down configuration */
	sa_lockdown_config(chipset_lockdown);

	/* RTC lock down configuration */
	rtc_lockdown_config();

	/* SoC lock down configuration */
	soc_lockdown_config(chipset_lockdown);
}

BOOT_STATE_INIT_ENTRY(BS_DEV_RESOURCES, BS_ON_EXIT, platform_lockdown_config,
				NULL);
