/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <efi_variable_service.h>
#include <smmstore.h>
#include <string.h>

#include <drivers/efi/efivars.h>
#include "ass_banks.h"

#define COUNTER_OFFSET (EFI_FV_PREFIX_SIZE - sizeof(uint32_t))
/* The mark is the one bit that the store header's state byte clears. */
#define STATE_OFFSET (EFI_FV_PREFIX_SIZE - 7)

static enum cb_err chain_bank(struct region_device *bank, const struct region_device *region,
			      unsigned int index)
{
	const size_t size = region_device_sz(region) / 2;

	return rdev_chain(bank, region, index * size, size) ? CB_EFI_ACCESS_ERROR : CB_SUCCESS;
}

static enum cb_err write_mark(const struct region_device *bank)
{
	uint8_t header[EFI_FV_PREFIX_SIZE];

	efi_fv_format_bank(header, region_device_sz(bank), SMM_BLOCK_SIZE, 0, true);
	return efi_region_write(bank, STATE_OFFSET, &header[STATE_OFFSET], 1);
}

static enum cb_err retire(const struct region_device *region, unsigned int index)
{
	const uint8_t zero[EFI_FV_PREFIX_SIZE] = { 0 };
	uint8_t header[EFI_FV_PREFIX_SIZE], blank[EFI_FV_PREFIX_SIZE];
	struct region_device bank;

	if (chain_bank(&bank, region, index) != CB_SUCCESS ||
	    rdev_readat(&bank, header, 0, sizeof(header)) != sizeof(header))
		return CB_EFI_ACCESS_ERROR;
	memset(blank, 0xff, sizeof(blank));
	if (!memcmp(header, blank, sizeof(header)) || !memcmp(header, zero, sizeof(header)))
		return CB_SUCCESS;
	return efi_region_write(&bank, 0, zero, sizeof(zero));
}

enum cb_err ass_bank_find(const struct region_device *region, struct ass_bank *bank)
{
	bool found = false;

	for (unsigned int i = 0; i < 2; i++) {
		uint8_t header[EFI_FV_PREFIX_SIZE], expected[EFI_FV_PREFIX_SIZE];
		struct ass_bank candidate = { .index = i };

		if (chain_bank(&candidate.rdev, region, i) != CB_SUCCESS ||
		    rdev_readat(&candidate.rdev, header, 0, sizeof(header)) != sizeof(header))
			return CB_EFI_ACCESS_ERROR;
		candidate.counter = read_le32(&header[COUNTER_OFFSET]);
		efi_fv_format_bank(expected, region_device_sz(&candidate.rdev), SMM_BLOCK_SIZE,
				   candidate.counter, true);
		if (memcmp(header, expected, sizeof(header)))
			continue;
		/* The counter may wrap. */
		if (!found || (int32_t)(candidate.counter - bank->counter) > 0)
			*bank = candidate;
		found = true;
	}
	return found ? CB_SUCCESS : CB_EFI_FVH_INVALID;
}

enum cb_err ass_bank_select(const struct region_device *region, struct region_device *rdev)
{
	struct ass_bank bank;
	const enum cb_err ret = ass_bank_find(region, &bank);

	if (ret == CB_SUCCESS)
		*rdev = bank.rdev;
	return ret;
}

enum cb_err ass_bank_open(const struct region_device *region, struct ass_bank *bank)
{
	enum cb_err ret = ass_bank_find(region, bank);

	if (ret != CB_SUCCESS)
		return ret;
	/* An interrupted write can leave a bit that does not always read the same. */
	ret = write_mark(&bank->rdev);
	if (ret != CB_SUCCESS)
		return ret;
	return retire(region, !bank->index);
}

enum cb_err ass_bank_write(const struct region_device *region, unsigned int index,
			   uint32_t counter, uint8_t *image, struct ass_bank *bank)
{
	struct ass_bank new = { .index = index, .counter = counter };
	size_t size, used;

	if (chain_bank(&new.rdev, region, index) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;
	size = region_device_sz(&new.rdev);
	for (used = size; used > EFI_FV_PREFIX_SIZE && image[used - 1] == 0xff; used--)
		;
	used -= EFI_FV_PREFIX_SIZE;
	efi_fv_format_bank(image, size, SMM_BLOCK_SIZE, counter, false);

	if (rdev_eraseat(&new.rdev, 0, size) != size ||
	    (used && rdev_writeat(&new.rdev, image + EFI_FV_PREFIX_SIZE, EFI_FV_PREFIX_SIZE,
				  used) != used) ||
	    rdev_writeat(&new.rdev, image, 0, EFI_FV_PREFIX_SIZE) != EFI_FV_PREFIX_SIZE ||
	    !efi_region_matches(&new.rdev, 0, image, size) ||
	    write_mark(&new.rdev) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;

	efi_fv_format_bank(image, size, SMM_BLOCK_SIZE, counter, true);
	*bank = new;
	return retire(region, !index);
}

enum cb_err ass_bank_format_blank(const struct region_device *region, struct ass_bank *bank)
{
	struct ass_bank new = { .counter = 1 };
	uint8_t header[EFI_FV_PREFIX_SIZE];
	enum cb_err ret;

	if (chain_bank(&new.rdev, region, new.index) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;
	efi_fv_format_bank(header, region_device_sz(&new.rdev), SMM_BLOCK_SIZE, new.counter,
			   true);
	ret = efi_region_can_complete(region, header, sizeof(header));
	if (ret != CB_SUCCESS)
		return ret;

	efi_fv_format_bank(header, region_device_sz(&new.rdev), SMM_BLOCK_SIZE, new.counter,
			   false);
	if (efi_region_write(&new.rdev, 0, header, sizeof(header)) != CB_SUCCESS ||
	    write_mark(&new.rdev) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;
	*bank = new;
	return CB_SUCCESS;
}
