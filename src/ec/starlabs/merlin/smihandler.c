/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <console/console.h>
#include <ec/acpi/ec.h>
#include <option.h>
#include <types.h>

#include "ec.h"
#include "ecdefs.h"

static void save_option(const char *name, uint8_t value, const uint8_t *valid, size_t count)
{
	/* A failed read returns 0xff, which no option uses. */
	for (size_t i = 0; i < count; i++) {
		if (valid[i] != value)
			continue;
		if (set_uint_option(name, value) != CB_SUCCESS)
			printk(BIOS_ERR, "EC: cannot save %s\n", name);
		return;
	}
}

/*
 * Hotkeys change these settings in the EC, which forgets them without power.
 * merlin_restore_options() or merlin_init() writes them back on the next boot
 * or S3 resume.
 */
void merlin_smi_sleep(uint8_t slp_typ)
{
	const uint8_t fn_lock_state[] = {UNLOCKED, LOCKED};
	const uint8_t trackpad_state[] = {TRACKPAD_ENABLED, TRACKPAD_DISABLED};
	const uint8_t kbl_brightness[] = {KBL_ON, KBL_OFF, KBL_LOW, KBL_HIGH};
	const uint8_t kbl_state[] = {KBL_DISABLED, KBL_ENABLED};
	uint8_t trackpad;

	if (!merlin_saves_hotkey_settings() || slp_typ < ACPI_S3)
		return;

	/* The OS may have been stopped before it collected a reply. */
	ec_clear_out_queue();

	trackpad = ec_read(ECRAM_TRACKPAD_STATE);
	if (trackpad == TRACKPAD_REENABLED)
		trackpad = TRACKPAD_ENABLED;

	save_option("trackpad_state", trackpad, trackpad_state, ARRAY_SIZE(trackpad_state));
	save_option("fn_lock_state", ec_read(ECRAM_FN_LOCK_STATE), fn_lock_state,
		    ARRAY_SIZE(fn_lock_state));
	save_option("kbl_brightness", ec_read(ECRAM_KBL_BRIGHTNESS), kbl_brightness,
		    ARRAY_SIZE(kbl_brightness));
	save_option("kbl_state", ec_read(ECRAM_KBL_STATE), kbl_state, ARRAY_SIZE(kbl_state));
}

/* The OS runs _PTS before a reboot too, which has no sleep SMI. */
void merlin_smi_apmc(uint8_t cmd)
{
	if (cmd == MERLIN_APMC_SAVE_HOTKEYS)
		merlin_smi_sleep(ACPI_S5);
}
