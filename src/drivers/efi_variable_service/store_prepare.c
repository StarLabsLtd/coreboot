/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Prepare the variable store in ramstage, while the flash is not locked and nothing but
 * coreboot has run: finish interrupted writes, and make a store if there is none.
 */

#include <acpi/acpi.h>
#include <boot_device.h>
#include <bootstate.h>
#include <cbmem.h>
#include <console/console.h>
#include <cpu/x86/cache.h>
#include <efi_variable_service.h>
#include <fmap.h>
#include <reset.h>
#include <smmstore.h>

#include "ass_replay.h"
#include "ass_store_prepare.h"

_Static_assert(FMAP_SECTION_SMMSTORE_SIZE % (2 * SMM_BLOCK_SIZE) == 0,
	       "SMMSTORE must hold two banks of whole blocks");

static bool store_recovered;

bool ass_store_recovered(void)
{
	return store_recovered;
}

static enum cb_err update_store(struct ass_workspace *ws)
{
	struct ass_var var;
	size_t offset = 0;
	enum cb_err ret;

	ret = ass_store_load(&ws->store, &ws->bank.rdev);
	if (ret != CB_SUCCESS)
		return ret;
	if (ws->store.clean)
		return CB_SUCCESS;
	while (ass_store_next(&ws->store, &offset, &var))
		ass_store_add(&ws->next, &var);
	return ass_bank_write(ws->region, !ws->bank.index, ws->bank.counter + 1,
			      ws->next.bytes, &ws->bank);
}

static enum cb_err create_store(struct ass_workspace *ws)
{
	enum cb_err ret;

	if (CONFIG(ASS_CONVERT_EDK2_VS)) {
		ret = ass_convert(ws);
		/* The EDK2 store lies in bank 0 and stays valid until bank 1 is. */
		if (ret == CB_SUCCESS)
			return ass_bank_write(ws->region, 1, 1, ws->next.bytes, &ws->bank);
		if (ret != CB_EFI_FVH_INVALID)
			return ret;
	}
	ret = ass_bank_format_blank(ws->region, &ws->bank);
	if (ret != CB_EFI_FVH_INVALID || CONFIG(SECURITY_FAIL_CLOSED))
		return ret;
	printk(BIOS_WARNING, "ASS: no valid store, starting an empty one\n");
	return ass_bank_write(ws->region, 0, 1, ws->next.bytes, &ws->bank);
}

enum cb_err ass_open(const struct region_device *region, struct ass_workspace *ws)
{
	enum cb_err ret;

	if (region_device_sz(region) != 2 * ASS_BANK_SIZE)
		return CB_ERR_ARG;
	ws->region = region;
	ass_store_init(&ws->store, ws->banks[0], ASS_BANK_SIZE);
	ass_store_init(&ws->next, ws->banks[1], ASS_BANK_SIZE);

	ret = ass_bank_open(region, &ws->bank);
	if (ret == CB_SUCCESS)
		return update_store(ws);
	return ret == CB_EFI_FVH_INVALID ? create_store(ws) : ret;
}

/* Apply what the last boot could not write. Return true if coreboot must start again. */
static bool replay_windows(const struct region_device *store)
{
#if CONFIG(ASS_FLASH_RANGES)
	const struct region_device *flash = boot_device_rw();
	enum ass_replay_result result = ASS_REPLAY_NOTHING;
	struct region_device windows[ASS_WINDOWS];
	struct ass_replay_workspace *ws = cbmem_add(CBMEM_ID_ASS_WORKSPACE, sizeof(*ws));

	if (!ws) {
		printk(BIOS_ERR, "ASS: no memory to replay changes\n");
		return false;
	}
	if (!flash || rdev_chain(&windows[ASS_BOOT_WINDOW], flash, ASS_BOOT_WINDOW_START,
				 ASS_BOOT_WINDOW_SIZE) ||
	    rdev_chain(&windows[ASS_RUNTIME_WINDOW], flash, ASS_RUNTIME_WINDOW_START,
		       ASS_RUNTIME_WINDOW_SIZE) ||
	    rdev_chain(&windows[ASS_OPTION_WINDOW], flash, ASS_OPTION_WINDOW_START,
		       ASS_OPTION_WINDOW_SIZE))
		printk(BIOS_ERR, "ASS: cannot reach the windows\n");
	else {
		result = ass_replay(store, windows, ws);
		store_recovered = ws->recovered;
	}
	cbmem_entry_remove(cbmem_entry_find(CBMEM_ID_ASS_WORKSPACE));
	return result == ASS_REPLAY_OPTIONS;
#else
	return false;
#endif
}

static void prepare_store(void *unused)
{
	struct region_device region;
	struct ass_workspace *ws;

	if (acpi_is_wakeup_s3())
		return;
	if (CONFIG(ASS_FLASH_RANGES) && !ass_soc_clear_chip_protection())
		printk(BIOS_ERR, "ASS: the flash chip may refuse writes\n");
	/* Writes bypass the cached flash mapping, so don't read through it */
	if (fmap_locate_area_as_rdev_rw("SMMSTORE", &region)) {
		printk(BIOS_ERR, "ASS: no SMMSTORE region\n");
		return;
	}
	ws = cbmem_add(CBMEM_ID_ASS_WORKSPACE, sizeof(*ws));
	if (!ws) {
		printk(BIOS_ERR, "ASS: no memory to open the store\n");
		return;
	}
	const enum cb_err ret = ass_open(&region, ws);

	if (ret != CB_SUCCESS)
		printk(BIOS_ERR, "ASS: could not prepare the store\n");
	/* The newest CBMEM entry, so its memory can be given back */
	cbmem_entry_remove(cbmem_entry_find(CBMEM_ID_ASS_WORKSPACE));
	if (ret == CB_SUCCESS && replay_windows(&region)) {
		/* This boot has read some options already. */
		printk(BIOS_INFO, "ASS: restarting with the changed options\n");
		board_reset();
	}
	/* Options are read through the mapping. */
	wbinvd();
}

#if CONFIG(ASS_FLASH_RANGES)
/* FSP silicon initialization can save an option and can load SMM. */
BOOT_STATE_INIT_ENTRY(BS_PRE_DEVICE, BS_ON_EXIT, prepare_store, NULL);
#else
BOOT_STATE_INIT_ENTRY(BS_DEV_RESOURCES, BS_ON_ENTRY, prepare_store, NULL);
#endif
