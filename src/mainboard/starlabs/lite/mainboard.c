/* SPDX-License-Identifier: GPL-2.0-only */

#include <device/device.h>
#include <ec/starlabs/merlin/ec.h>
#include <intelblocks/cpulib.h>
#include <variants.h>

static void init_mainboard(void *chip_info)
{
	const struct pad_config *pads;
	size_t num;

	pads = variant_gpio_table(&num);
	gpio_configure_pads(pads, num);
}

static void finalize_mainboard(struct device *dev)
{
	/* The SoC writes the offset in romstage, before the profile sets it. */
	configure_tcc_thermal_target();
}

static void enable_mainboard(struct device *dev)
{
	dev->ops->acpi_fill_ssdt = merlin_fill_ssdt;

	if (CONFIG(BOARD_STARLABS_LITE_GLK))
		dev->ops->final = finalize_mainboard;
}

struct chip_operations mainboard_ops = {
	.enable_dev = enable_mainboard,
	.init = init_mainboard,
};
