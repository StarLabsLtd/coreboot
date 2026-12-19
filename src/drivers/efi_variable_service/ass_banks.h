/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_BANKS_H
#define ASS_BANKS_H

#include <commonlib/bsd/cb_err.h>
#include <commonlib/region.h>
#include <fmap_config.h>
#include <types.h>

#define ASS_BANK_SIZE (FMAP_SECTION_SMMSTORE_SIZE / 2)

/*
 * SMMSTORE holds two banks of equal size. Each is a complete variable store: the headers
 * from efi_fv_format_bank(), then records. The valid bank with the newest counter is the
 * store. The other one is free, and is where the next store is built.
 *
 * Writing a whole store takes these steps, and power may fail at any of them:
 *
 * 1. Erase the free bank.
 * 2. Write the records, then the headers with the next counter and without the mark.
 * 3. Read the bank back.
 * 4. Write the mark. The new bank is now the store.
 * 5. Zero the headers of the old bank, so that its contents cannot return.
 */

/* Where the bank in use lies. */
struct ass_bank {
	struct region_device rdev;
	uint32_t counter;
	unsigned int index;
};

/* Find the bank in use. CB_EFI_FVH_INVALID means that neither bank is valid. */
enum cb_err ass_bank_find(const struct region_device *region, struct ass_bank *bank);

/* Find the bank in use and finish what an interrupted ass_bank_write() left to do. */
enum cb_err ass_bank_open(const struct region_device *region, struct ass_bank *bank);

/*
 * Make image, a whole bank of records then 0xff, the store in bank index and fill in its
 * headers. After an error, either the old or the new store may be in use.
 */
enum cb_err ass_bank_write(const struct region_device *region, unsigned int index,
			   uint32_t counter, uint8_t *image, struct ass_bank *bank);

/* Make a blank region an empty store; CB_EFI_FVH_INVALID if it holds anything else */
enum cb_err ass_bank_format_blank(const struct region_device *region, struct ass_bank *bank);

#endif
