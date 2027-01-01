/* SPDX-License-Identifier: GPL-2.0-only */

/* A NOR flash that can lose power in any of its program and erase cycles. */

#ifndef TESTS_ASS_FLASH_H
#define TESTS_ASS_FLASH_H

#include <cbmem.h>
#include <commonlib/region.h>
#include <fmap.h>
#include <string.h>
#include <tests/test.h>

#include "ass_store_prepare.h"
#include "ass_owner.h"
#include "ass_replay.h"

#if CONFIG(ASS_FLASH_RANGES)
#define FLASH_SIZE (FMAP_SECTION_SMMSTORE_SIZE + FMAP_SECTION_CONSOLE_SIZE)
static struct region_device windows[ASS_WINDOWS];
#else
#define FLASH_SIZE FMAP_SECTION_SMMSTORE_SIZE
#endif
#define PROGRAM_SIZE 64

static uint8_t flash[FLASH_SIZE];
static struct region_device flash_root, region;
/* The cycle that fails, counted from 1, which leaves random bits programmed */
static size_t cycles, fail_cycle;
/* Every later cycle fails too, but programs all its bits */
static bool keeps_failing;
/* If set, nothing works after the failure until power_on(), else only that call fails */
static bool loses_power = true, powered_off;
/* Fail the nth read at this address, with power still on. */
static size_t read_address, fail_read;
static bool short_read, short_write;
static uint32_t random_state = 1;

static struct ass_workspace workspace;
static struct ass_owner owner;

static inline bool ass_status_error(uint32_t status)
{
	return (status & ASS_STATUS_ERROR_BIT) != 0;
}

static uint32_t random32(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state;
}

static bool cycle_fails(void)
{
	if (++cycles != fail_cycle && !(keeps_failing && fail_cycle && cycles > fail_cycle))
		return false;
	powered_off = loses_power;
	return true;
}

static void *flash_mmap(const struct region_device *rdev, size_t offset, size_t size)
{
	return flash + offset;
}

static ssize_t flash_read(const struct region_device *rdev, void *data, size_t offset,
			  size_t size)
{
	if (powered_off)
		return -1;
	if (offset == read_address && fail_read && !--fail_read) {
		if (!short_read)
			return -1;
		size--;
	}
	memcpy(data, flash + offset, size);
	return size;
}

static ssize_t flash_write(const struct region_device *rdev, const void *data, size_t offset,
			   size_t size)
{
	const uint8_t *bytes = data;

	if (powered_off)
		return -1;
	for (size_t done = 0; done < size;) {
		const size_t end = MIN(size, done + PROGRAM_SIZE - (offset + done) % PROGRAM_SIZE);
		const bool fails = cycle_fails();

		for (; done < end; done++)
			flash[offset + done] &= bytes[done] | (fails && !keeps_failing ? random32() : 0);
		if (fails)
			return short_write ? (ssize_t)done - 1 : -1;
	}
	return size;
}

static ssize_t flash_erase(const struct region_device *rdev, size_t offset, size_t size)
{
	assert_int_equal(offset % SMM_BLOCK_SIZE, 0);
	assert_int_equal(size % SMM_BLOCK_SIZE, 0);
	if (powered_off)
		return -1;
	for (size_t done = 0; done < size; done += SMM_BLOCK_SIZE) {
		uint8_t *block = flash + offset + done;

		if (!cycle_fails()) {
			memset(block, 0xff, SMM_BLOCK_SIZE);
			continue;
		}
		/* A chip programs a block to 0 before it erases it. */
		switch (random32() % 4) {
		case 0:
			for (size_t i = 0; i < SMM_BLOCK_SIZE; i++)
				block[i] &= random32();
			break;
		case 1:
			for (size_t i = 0; i < SMM_BLOCK_SIZE; i++)
				block[i] = random32();
			break;
		case 2:
			for (size_t i = random32() % SMM_BLOCK_SIZE; i < SMM_BLOCK_SIZE; i++)
				block[i] = 0xff;
			break;
		default:
			for (size_t i = 0; i < SMM_BLOCK_SIZE; i++)
				block[i] |= random32();
		}
		return -1;
	}
	return size;
}

static const struct region_device_ops flash_ops = {
	.mmap = flash_mmap,
	.readat = flash_read,
	.writeat = flash_write,
	.eraseat = flash_erase,
};

static void power_on(size_t next_failure)
{
	cycles = 0;
	fail_cycle = next_failure;
	powered_off = false;
}

static int blank_flash(void **unused)
{
	region_device_init(&flash_root, &flash_ops, 0, sizeof(flash));
	assert_int_equal(rdev_chain(&region, &flash_root, 0, FMAP_SECTION_SMMSTORE_SIZE), 0);
#if CONFIG(ASS_FLASH_RANGES)
	assert_int_equal(rdev_chain(&windows[ASS_BOOT_WINDOW], &flash_root,
				    ASS_BOOT_WINDOW_START, ASS_BOOT_WINDOW_SIZE), 0);
	assert_int_equal(rdev_chain(&windows[ASS_RUNTIME_WINDOW], &flash_root,
				    ASS_RUNTIME_WINDOW_START, ASS_RUNTIME_WINDOW_SIZE), 0);
	assert_int_equal(rdev_chain(&windows[ASS_OPTION_WINDOW], &flash_root,
				    ASS_OPTION_WINDOW_START, ASS_OPTION_WINDOW_SIZE), 0);
#endif
	memset(flash, 0xff, sizeof(flash));
	fail_read = 0;
	short_read = short_write = keeps_failing = false;
	loses_power = true;
	power_on(0);
	return 0;
}

/* The keys that ramstage found in CBFS. */
static struct ass_span cbfs_keys[ASS_DBX + 1];

/* Start the service in SMM, on the store as it is. */
static uint32_t start_owner(void)
{
	memset(&owner, 0, sizeof(owner));
	memcpy(owner.keys, cbfs_keys, sizeof(owner.keys));
	assert_int_equal(rdev_chain_full(&owner.region, &region), 0);
#if CONFIG(ASS_FLASH_RANGES)
	for (size_t i = 0; i < ASS_WINDOWS; i++)
		owner.windows[i].region = windows[i];
#endif
	return ass_owner_open(&owner);
}

/* The other bank must not be valid, or losing power while it is erased could choose it. */
static void assert_one_bank(void)
{
	const uint8_t *other = flash + !owner.bank.index * ASS_BANK_SIZE;

	assert_true(ass_bytes_are(other, EFI_FV_PREFIX_SIZE, 0) ||
		    ass_bytes_are(other, EFI_FV_PREFIX_SIZE, 0xff));
}

/* Boot without losing power. */
static void boot(void)
{
	power_on(0);
	assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
	assert_int_equal(start_owner(), ASS_STATUS_SUCCESS);
	assert_true(owner.stored.clean);
	assert_one_bank();
}

/* Ramstage finds these itself when it is not under test. */
int fmap_locate_area_as_rdev_rw(const char *name, struct region_device *area)
{
	return -1;
}

void *cbmem_add(u32 id, u64 size)
{
	return NULL;
}

const struct cbmem_entry *cbmem_entry_find(u32 id)
{
	return NULL;
}

int cbmem_entry_remove(const struct cbmem_entry *entry)
{
	return -1;
}

#endif
