/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/gpio.h>
#include <variants.h>
#include <cbmem.h>

static void mainboard_romstage_gpios(int is_recovery)
{
	const struct soc_amd_gpio *pads;
	size_t num;

	pads = variant_romstage_gpio_table(&num);
	gpio_configure_pads(pads, num);
}

/*
 * The openSIL romstage has no mainboard hook; CBMEM creation is the earliest
 * point after DRAM.
 */
CBMEM_CREATION_HOOK(mainboard_romstage_gpios);
