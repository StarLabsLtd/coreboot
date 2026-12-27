/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Protect the flash with locked ranges instead of with SMM. Each range is locked by its own
 * bit in DLOCK. FLOCKDN locks all of them, set or not, so it comes last.
 */

#include <boot_device.h>
#include <console/console.h>
#include <device/mmio.h>
#include <device/pci_ops.h>
#include <efi_variable_service.h>
#include <fast_spi_def.h>
#include <fmap_config.h>
#include <intelblocks/fast_spi.h>
#include <option.h>
#include <soc/pci_devs.h>

#define STORE_BASE	FMAP_SECTION_SMMSTORE_START
#define STORE_END	(STORE_BASE + FMAP_SECTION_SMMSTORE_SIZE)
/* CONSOLE is unused with ASS. Its first half is the boot window, the rest stays open. */
#define BOOT_WINDOW_END	(STORE_END + FMAP_SECTION_CONSOLE_SIZE / 2)
#define OPEN_END	(STORE_END + FMAP_SECTION_CONSOLE_SIZE)

_Static_assert(FMAP_SECTION_CONSOLE_START == STORE_END, "CONSOLE must follow SMMSTORE");
_Static_assert(STORE_BASE % (4 * KiB) == 0 && STORE_END % (64 * KiB) == 0 &&
	       FMAP_SECTION_CONSOLE_SIZE == 128 * KiB, "ASS needs two aligned 64 KiB windows");
_Static_assert(OPEN_END + 4 * KiB <= CONFIG_ROM_SIZE && CONFIG_ROM_SIZE <= 128 * MiB,
	       "The flash must end after CONSOLE, within reach of a range");

/* In the part of CONSOLE that stays open, behind the shorter runtime window. */
#define ARM_OFFSET	(STORE_END + FMAP_SECTION_CONSOLE_SIZE * 3 / 4)
#define TRACE_OFFSET	(ARM_OFFSET + 256)

#define PR(base, end)	(SPIBAR_FPR_WPE | (((end) - 1) >> 12) << 16 | (base) >> 12)

enum { PR_LOW, PR_HIGH, PR_STORE, PR_SPARE, PR_BOOT_WINDOW };

static const uint32_t ranges[SPIBAR_FPR_MAX] = {
	[PR_LOW] = PR(0, STORE_BASE),
	[PR_HIGH] = PR(OPEN_END, CONFIG_ROM_SIZE),
	[PR_STORE] = PR(STORE_BASE, STORE_END),
	[PR_BOOT_WINDOW] = PR(STORE_END, BOOT_WINDOW_END),
};

static bool range_locked(unsigned int i)
{
	void *bar = fast_spi_get_bar();

	return read32(bar + SPIBAR_FPR(i)) == ranges[i] &&
	       (read32(bar + SPIBAR_DLOCK) & (SPIBAR_DLOCK_PR0LOCKDN << i));
}

static bool lock_range(unsigned int i)
{
	void *bar = fast_spi_get_bar();

	if (range_locked(i))
		return true;
	write32(bar + SPIBAR_FPR(i), ranges[i]);
	/* Locking a wrong value would keep it until reset. */
	if (read32(bar + SPIBAR_FPR(i)) == ranges[i])
		setbits32(bar + SPIBAR_DLOCK, SPIBAR_DLOCK_PR0LOCKDN << i);
	if (range_locked(i))
		return true;
	printk(BIOS_ERR, "FAST_SPI: cannot lock protected range %u\n", i);
	return false;
}

bool fast_spi_lock_code_ranges(void)
{
	return lock_range(PR_LOW) && lock_range(PR_HIGH);
}

bool ass_soc_ranges_active(void)
{
	return range_locked(PR_LOW) && range_locked(PR_HIGH);
}

bool ass_soc_lock_store(void)
{
	return lock_range(PR_STORE);
}

bool ass_soc_seal_flash(void)
{
	const uint16_t lock = SPIBAR_HSFSTS_FLOCKDN | SPIBAR_HSFSTS_PRR34_LOCKDN |
			      SPIBAR_HSFSTS_WRSDIS;

	if (!ass_soc_ranges_active() || !lock_range(PR_STORE) || !lock_range(PR_BOOT_WINDOW))
		return false;
	fast_spi_lock_bar();
	return (read32(fast_spi_get_bar() + SPIBAR_HSFSTS_CTL) & lock) == lock;
}

#if CONFIG(ASS_FLASH_RANGES_ONE_BOOT)
/*
 * Leave a trace of an armed boot in the open window, after the arming words, as its console
 * is lost if it hangs. Arming the next boot erases it.
 */
void ass_soc_trace(uint32_t step, uint32_t a, uint32_t b)
{
	void *bar = fast_spi_get_bar();
	const struct region_device *flash = boot_device_rw();
	const uint32_t entry[8] = {
		step, a, b, read32(bar + SPIBAR_HSFSTS_CTL), read32(bar + SPIBAR_DLOCK),
		read32(bar + SPIBAR_FPR(PR_STORE)), read32(bar + SPIBAR_FPR(PR_BOOT_WINDOW)),
		pci_read_config32(PCH_DEV_SPI, SPI_BIOS_CONTROL),
	};
	uint32_t first;

	if (!flash || !ass_soc_ranges_active())
		return;
	for (size_t i = TRACE_OFFSET; i < ARM_OFFSET + 4 * KiB; i += sizeof(entry)) {
		if (rdev_readat(flash, &first, i, sizeof(first)) != sizeof(first))
			return;
		if (first == UINT32_MAX) {
			rdev_writeat(flash, entry, i, sizeof(entry));
			return;
		}
	}
}
#endif

#if ENV_RAMSTAGE && CONFIG(ASS_FLASH_RANGES_ONE_BOOT)
/*
 * The operating system arms one boot by storing a new number in ass_ranges_arm. The flash
 * keeps the number that was used last, so the same one never counts twice. The second word
 * stays erased until the next cold boot, so that only the armed boot resumes with ranges.
 */
bool fast_spi_ranges_armed(bool resume)
{
	const struct region_device *flash = boot_device_rw();
	const uint32_t number = get_uint_option("ass_ranges_arm", 0);
	const uint32_t ended = 0;
	uint32_t used[2];

	if (!flash || rdev_readat(flash, used, ARM_OFFSET, sizeof(used)) != sizeof(used))
		return false;
	if (resume)
		return number && used[0] == number && used[1] == UINT32_MAX;
	if (!number || used[0] == number) {
		if (used[1] == UINT32_MAX && used[0] != UINT32_MAX)
			rdev_writeat(flash, &ended, ARM_OFFSET + sizeof(used[0]), sizeof(ended));
		return false;
	}
	return rdev_eraseat(flash, ARM_OFFSET, 4 * KiB) == 4 * KiB &&
	       rdev_writeat(flash, &number, ARM_OFFSET, sizeof(number)) == sizeof(number) &&
	       rdev_readat(flash, used, ARM_OFFSET, sizeof(used)) == sizeof(used) &&
	       used[0] == number && used[1] == UINT32_MAX;
}
#endif
