/* SPDX-License-Identifier: GPL-2.0-only */

#include <bootstate.h>
#include <chip.h>
#include <cpu/intel/turbo.h>
#include <device/device.h>
#include <devtree_update.h>
#include <gpio.h>
#include <option.h>
#include <static.h>
#include <types.h>
#include <variants.h>
#include <common/powercap.h>

void mb_devtree_update(void)
{
	config_t *cfg = config_of_soc();
	update_power_limits(cfg);

	/* Enable/Disable Bluetooth based on CMOS settings */
	if (get_uint_option_checked("bluetooth", 1, OPTION_BOOL) == 0)
		cfg->usb2_ports[9].enable = 0;

	/* Enable/Disable Webcam based on CMOS settings */
	cfg->usb2_ports[CONFIG_CCD_PORT].enable =
		get_uint_option_checked("webcam", 1, OPTION_BOOL);

	/* Enable/Disable Card Reader based on CMOS Settings */
	if (get_uint_option_checked("card_reader", 1, OPTION_BOOL) == 0)
		cfg->usb2_ports[3].enable = 0;
}

/*
 * Disabling the CNVi Wi-Fi device turns off CNVi as a whole, Bluetooth
 * included, and FSP has no control for the Wi-Fi core alone. Turn off
 * the Wi-Fi radio with W_DISABLE1# instead. This runs on exit, after the
 * GPIO table has been programmed.
 */
static void disable_wifi_radio(void *unused)
{
	if (get_uint_option_checked("wifi", 1, OPTION_BOOL) == 0)
		gpio_set(GPP_C2, 0);
}

BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_EXIT, disable_wifi_radio, NULL);
