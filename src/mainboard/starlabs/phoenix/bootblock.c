/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/espi.h>
#include <bootblock_common.h>
#include <console/console.h>
#include <variants.h>
#include <soc/espi.h>

void mb_set_up_early_espi(void)
{
	const struct soc_amd_gpio *pads;
	size_t num;

	pads = variant_espi_gpio_table(&num);
	gpio_configure_pads(pads, num);

	espi_switch_to_spi1_pads();
}

void bootblock_mainboard_early_init(void)
{
	const struct soc_amd_gpio *pads;
	size_t num;

	pads = variant_early_gpio_table(&num);
	gpio_configure_pads(pads, num);
}
