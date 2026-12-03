/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/acpi.h>
#include <amdblocks/amd_pci_util.h>
#include <amdblocks/acpimmio.h>
#include <amdblocks/pci_clk_req.h>
#include <common/touchpad.h>
#include <commonlib/helpers.h>
#include <device/device.h>
#include <static.h>
#include <variants.h>
#include <ec/starlabs/merlin/ec.h>

/*
 * Program the FCH interrupt routing table via I/O ports 0xc00 and 0xc01.
 * IRQs 0, 1, 2, 8 and 9 are taken by the timer, keyboard, cascade,
 * RTC and SCI respectively.
 */
static const struct fch_irq_routing fch_irq_map[] = {
	{ PIRQ_A,	12,		PIRQ_NC },
	{ PIRQ_B,	14,		PIRQ_NC },
	{ PIRQ_C,	15,		PIRQ_NC },
	{ PIRQ_D,	12,		PIRQ_NC },
	{ PIRQ_E,	14,		PIRQ_NC },
	{ PIRQ_F,	15,		PIRQ_NC },
	{ PIRQ_G,	12,		PIRQ_NC },
	{ PIRQ_H,	14,		PIRQ_NC },

	{ PIRQ_SCI,	ACPI_SCI_IRQ,	ACPI_SCI_IRQ },
	{ PIRQ_SDIO,	PIRQ_NC,	PIRQ_NC },
	{ PIRQ_GPIO,	11,		11 },
	{ PIRQ_I2C0,	10,		10 },
	{ PIRQ_I2C1,	 7,		 7 },
	{ PIRQ_I2C2,	 6,		 6 },
	{ PIRQ_I2C3,	 5,		 5 },
	{ PIRQ_UART0,	 4,		 4 },
	{ PIRQ_UART1,	 3,		 3 },

	/* The MISC registers are not interrupt numbers */
	{ PIRQ_MISC,	0xfa,		0x00 },
	{ PIRQ_MISC0,	0x91,		0x00 },
	{ PIRQ_HPET_L,	0x00,		0x00 },
	{ PIRQ_HPET_H,	0x00,		0x00 },
};

const struct fch_irq_routing *mb_get_fch_irq_mapping(size_t *length)
{
	*length = ARRAY_SIZE(fch_irq_map);
	return fch_irq_map;
}

static void mainboard_configure_gpios(void)
{
	const struct soc_amd_gpio *pads;
	size_t num;

	pads = variant_gpio_table(&num);
	gpio_configure_pads(pads, num);
}

static void mainboard_init(void *chip_info)
{
	struct device *wlan = DEV_PTR(gpp_bridge_2_2);
	uint32_t clocks;

	mainboard_configure_gpios();

	/* The WLAN controller stops responding with PCI-PM L1.1 enabled. */
	wlan->pcie_link_l1ss_off = 1;

	/* Let WLAN's CLKREQ6# gate GPP_CLK6 when using openSIL. */
	clocks = misc_read32(GPP_CLK_CNTRL);
	clocks &= ~GPP_CLK_REQ_MASK(GPP_CLK6_REQ_SHIFT);
	clocks |= GPP_CLK_REQ_EXT(GPP_CLK6_REQ_SHIFT);
	misc_write32(GPP_CLK_CNTRL, clocks);
}

static void mainboard_fill_ssdt(const struct device *dev)
{
	merlin_fill_ssdt(dev);

	if (CONFIG(DRIVERS_OPTION_CFR_RUNTIME) && CONFIG(STARLABS_TOUCHPAD))
		starlabs_touchpad_fill_ssdt();
}

static void enable_mainboard(struct device *dev)
{
	dev->ops->acpi_fill_ssdt = mainboard_fill_ssdt;
}

struct chip_operations mainboard_ops = {
	.enable_dev = enable_mainboard,
	.init = mainboard_init,
};
