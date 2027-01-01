/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Protect the flash with locked ranges instead of with SMM. Each range is locked by its own
 * bit in DLOCK. FLOCKDN locks all of them, set or not, so it comes last.
 */

#include <ass_flash_layout.h>
#include <console/console.h>
#include <device/mmio.h>
#include <efi_variable_service.h>
#include <fast_spi_def.h>
#include <fmap_config.h>
#include <intelblocks/fast_spi.h>

#define STORE_BASE	FMAP_SECTION_SMMSTORE_START
#define STORE_END	(STORE_BASE + FMAP_SECTION_SMMSTORE_SIZE)
#define OPEN_END	(STORE_END + FMAP_SECTION_CONSOLE_SIZE)

_Static_assert(FMAP_SECTION_CONSOLE_START == STORE_END, "CONSOLE must follow SMMSTORE");
_Static_assert(STORE_BASE % (4 * KiB) == 0 && STORE_END % (64 * KiB) == 0 &&
	       FMAP_SECTION_CONSOLE_SIZE == 128 * KiB, "CONSOLE must be 128 KiB, on a 64 KiB boundary");
_Static_assert(OPEN_END + 4 * KiB <= CONFIG_ROM_SIZE && CONFIG_ROM_SIZE <= 128 * MiB,
	       "The flash must end after CONSOLE, within reach of a range");

#define PR(base, end)	(SPIBAR_FPR_WPE | SPI_FPR(base, (end) - 1))

enum { PR_LOW, PR_HIGH, PR_STORE, PR_SPARE, PR_BOOT_WINDOW };

static const uint32_t ranges[SPIBAR_FPR_MAX] = {
	[PR_LOW] = PR(0, STORE_BASE),
	[PR_HIGH] = PR(OPEN_END, CONFIG_ROM_SIZE),
	[PR_STORE] = PR(STORE_BASE, STORE_END),
	[PR_BOOT_WINDOW] = PR(ASS_BOOT_WINDOW_START, ASS_RUNTIME_WINDOW_START),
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

uintptr_t ass_soc_spi_bar(void)
{
	return (uintptr_t)fast_spi_get_bar();
}

bool ass_soc_spi_save(struct ass_spi_cycle *cycle)
{
	void *bar = fast_spi_get_bar();

	if (fast_spi_cycle_in_progress())
		return false;
	cycle->address = read32(bar + SPIBAR_FADDR);
	for (size_t i = 0; i < ARRAY_SIZE(cycle->data); i++)
		cycle->data[i] = read32(bar + SPIBAR_FDATA(i));
	return true;
}

void ass_soc_spi_restore(const struct ass_spi_cycle *cycle)
{
	void *bar = fast_spi_get_bar();

	write32(bar + SPIBAR_FADDR, cycle->address);
	for (size_t i = 0; i < ARRAY_SIZE(cycle->data); i++)
		write32(bar + SPIBAR_FDATA(i), cycle->data[i]);
}
