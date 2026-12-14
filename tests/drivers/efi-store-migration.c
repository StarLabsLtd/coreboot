/* SPDX-License-Identifier: GPL-2.0-only */

#include "ass_media.h"
#include <crc_byte.h>
#include <drivers/efi/efivars.h>
#include <drivers/efi/option.h>
#include <efi_variable_service.h>
#include <romstage_handoff.h>
#include <smmstore.h>
#include <string.h>
#include <tests/test.h>

#define STORE_SIZE 0x80000
#define OLD_VARIABLE_SIZE 0x30000
#define NEW_VARIABLE_SIZE 0x3f000
#define HEADER_SIZE 0x60

static uint8_t flash[STORE_SIZE], original[STORE_SIZE], expected[STORE_SIZE];
static uint8_t committed[STORE_SIZE];
static uint8_t scratch[0x1000];
static struct region_device root, device;
static size_t operations, fail_at, partial;
static bool failed;
static const EFI_GUID guid = { 0x11223344, 0x5566, 0x7788, { 1, 2, 3, 4, 5, 6, 7, 8 } };

bool romstage_handoff_is_resume(void)
{
	return false;
}

int smmstore_lookup_region(struct region_device *rdev)
{
	return rdev_chain_full(rdev, &device);
}

static void *map_flash(const struct region_device *rdev, size_t offset, size_t size)
{
	return failed ? NULL : flash + offset;
}

bool efi_variable_service_flash_allowed(void)
{
	return true;
}

bool efi_variable_service_spi_begin(struct efi_variable_service_spi_window *window)
{
	return true;
}

bool efi_variable_service_spi_end(const struct efi_variable_service_spi_window *window)
{
	return true;
}

static ssize_t read_flash(const struct region_device *rdev, void *data, size_t offset,
	size_t size)
{
	assert_true(offset <= sizeof(flash));
	assert_true(size <= sizeof(flash) - offset);
	if (failed)
		return -1;
	memcpy(data, flash + offset, size);
	return size;
}

static ssize_t write_flash(const struct region_device *rdev, const void *data,
			   size_t offset, size_t size)
{
	assert_true(offset <= sizeof(flash));
	assert_true(size <= sizeof(flash) - offset);
	if (failed)
		return -1;
	operations++;
	size_t done = operations == fail_at ? MIN(size, partial) : size;
	for (size_t i = 0; i < done; i++) {
		assert_int_equal(flash[offset + i] & ((const uint8_t *)data)[i],
				 ((const uint8_t *)data)[i]);
		uint8_t value = ((const uint8_t *)data)[i];
		if (operations == fail_at && partial > 0x1000)
			value |= partial & 0xff;
		flash[offset + i] &= value;
	}
	if (operations == fail_at) {
		failed = true;
		return -1;
	}
	return size;
}

static ssize_t erase_flash(const struct region_device *rdev, size_t offset, size_t size)
{
	assert_true(offset <= sizeof(flash));
	assert_true(size <= sizeof(flash) - offset);
	assert_true(size == 0x1000 || size == STORE_SIZE);
	assert_int_equal(offset % 0x1000, 0);
	if (failed)
		return -1;
	operations++;
	if (operations == fail_at && partial > 0x1000) {
		for (size_t i = 0; i < size; i++)
			flash[offset + i] |= partial & 0xff;
	} else {
		memset(flash + offset, 0xff, operations == fail_at ? MIN(size, partial) : size);
	}
	if (operations == fail_at) {
		failed = true;
		return -1;
	}
	return size;
}

static const struct region_device_ops ops = {
	.mmap = map_flash,
	.readat = read_flash,
	.writeat = write_flash,
	.eraseat = erase_flash,
};

static void reset_fault(void)
{
	operations = 0;
	fail_at = 0;
	failed = false;
}

static enum efi_fv_migration recover(void)
{
	return efi_fv_migration_recover(&device, scratch, sizeof(scratch));
}

static enum efi_fv_migration convert(void)
{
	return efi_fv_migrate_4k(&device, scratch, sizeof(scratch));
}

static int setup(void **unused)
{
	region_device_init(&root, &ops, 0, sizeof(flash));
	assert_int_equal(rdev_chain(&device, &root, 0, sizeof(flash)), 0);
	reset_fault();
	memset(flash, 0xff, sizeof(flash));
	assert_int_equal(efi_fv_initialize(&device, 0x10000), CB_SUCCESS);
	assert_int_equal(efi_fv_set_option(&device, &guid, "migration", "retained",
					 sizeof("retained")), CB_SUCCESS);
	/* Preserve all bytes, including old variable authentication metadata. */
	memcpy(original, flash, sizeof(flash));
	reset_fault();
	return 0;
}

static void check_migrated(void)
{
	static uint8_t image[STORE_SIZE], candidate[STORE_SIZE];
	static uint8_t verify[EFI_STORE_NEW_BLOCK], workspace[EFI_STORE_NEW_BLOCK];
	struct ass_flash store = {
		.media = {
			.image = image, .candidate = candidate,
			.verify = verify, .workspace = workspace,
			.image_size = sizeof(image), .candidate_size = sizeof(candidate),
			.block_size = EFI_STORE_NEW_BLOCK, .tolerate_faults = false,
		},
		.scratch = scratch,
	};
	bool authenticated;
	char value[16];
	uint32_t size = sizeof(value);

	assert_int_equal(efi_fv_validate_store(&device, 0x1000, &authenticated), CB_SUCCESS);
	assert_true(authenticated);
	assert_int_equal(efi_fv_get_option(&device, &guid, "migration", value, &size),
		CB_SUCCESS);
	assert_string_equal(value, "retained");
	assert_memory_equal(flash + HEADER_SIZE, original + HEADER_SIZE,
			    OLD_VARIABLE_SIZE - HEADER_SIZE);
	reset_fault();
	assert_int_equal(recover(), EFI_FV_MIGRATION_NONE);
	assert_int_equal(ass_flash_open(&store, &device), 0);
	assert_int_equal(operations, 0);
}

static void recover_every_interruption(void **unused)
{
	uint8_t *working = flash + OLD_VARIABLE_SIZE;
	uint64_t queue_size = 0x10000 - 32;
	uint32_t checksum = 0x005295f5;

	memcpy(working, ass_ftw_working_block_guid, 16);
	memcpy(working + 16, &checksum, sizeof(checksum));
	working[20] = 0xfe;
	memcpy(working + 24, &queue_size, sizeof(queue_size));
	memcpy(original, flash, sizeof(original));
	assert_int_equal(convert(), EFI_FV_MIGRATION_DONE);
	const size_t total = operations;
	memcpy(expected, flash, sizeof(flash));
	/* An interrupted efi_fv_migrate_4k() can leave the whole staged image
	 * without a journal. An unrelated programmed bit cannot belong to that copy.
	 */
	memcpy(flash, original, sizeof(flash));
	uint8_t *spare = flash + sizeof(flash) / 2;
	memcpy(spare, expected, NEW_VARIABLE_SIZE);
	struct ass_ftw_plan precommit;
	assert_int_equal(ass_ftw_plan(flash, sizeof(flash), 0x10000,
		&precommit), CB_SUCCESS);
	assert_int_equal(precommit.action, ASS_FTW_CLEANUP_SPARE);
	spare[OLD_VARIABLE_SIZE - 1] = 0;
	assert_int_equal(ass_ftw_plan(flash, sizeof(flash), 0x10000,
		&precommit), CB_ERR);
	const size_t cuts[] = { 0, 1, 13, 23, 0x800, 0x1000, 0x2001, 0x2055, 0x20aa, 0x2080 };

	for (size_t point = 1; point <= total; point++) {
		for (size_t c = 0; c < ARRAY_SIZE(cuts); c++) {
			memcpy(flash, original, sizeof(flash));
			reset_fault();
			fail_at = point;
			partial = cuts[c];
			assert_int_equal(convert(), EFI_FV_MIGRATION_FAILED);
			reset_fault();
			enum efi_fv_migration recovered = recover();
			assert_true(recovered != EFI_FV_MIGRATION_FAILED);
			bool authenticated;
			if (recovered == EFI_FV_MIGRATION_NONE &&
			    efi_fv_validate_store(&device, 0x1000,
						  &authenticated) != CB_SUCCESS) {
				/* Before commit the complete old primary must survive. */
				assert_true(!memcmp(flash, original, OLD_VARIABLE_SIZE));
				struct ass_ftw_plan plan;
				assert_int_equal(ass_ftw_plan(flash,
					sizeof(flash), 0x10000, &plan), CB_SUCCESS);
				assert_true(plan.action == ASS_FTW_CLEAN ||
					plan.action == ASS_FTW_CLEANUP_SPARE);
				assert_int_equal(convert(), EFI_FV_MIGRATION_DONE);
			}
			/* A cut after the last erase may already leave the final image. */
			assert_true(!memcmp(flash, expected, sizeof(flash)));
		}
	}
}

static uint32_t snapshot_crc(const void *data, size_t size)
{
	const uint8_t *bytes = data;
	uint32_t crc = 0;

	for (size_t i = 0; i < size; i++)
		crc = crc32_byte(crc, bytes[i]);
	return crc;
}

static void stage_committed_copy(void)
{
	struct {
		uint8_t magic[8];
		uint32_t store_size;
		uint32_t data_crc;
		uint32_t header_crc;
		uint8_t state;
		uint8_t reserved[3];
	} record = {
		.magic = "EFIMIG4K",
		.store_size = STORE_SIZE,
		.state = 0xfe,
		.reserved = { 0xff, 0xff, 0xff },
	};

	memset(flash, 0xff, sizeof(flash));
	assert_int_equal(efi_fv_initialize(&device, 0x1000), CB_SUCCESS);
	/* The converted store keeps the live variables and metadata of the old one. */
	memcpy(flash + HEADER_SIZE, original + HEADER_SIZE, OLD_VARIABLE_SIZE - HEADER_SIZE);
	memcpy(expected, flash, sizeof(flash));

	record.data_crc = snapshot_crc(expected, NEW_VARIABLE_SIZE);
	record.header_crc = snapshot_crc(&record, offsetof(typeof(record), header_crc));
	memcpy(flash, original, sizeof(flash));
	memcpy(flash + STORE_SIZE / 2, expected, NEW_VARIABLE_SIZE);
	memcpy(flash + STORE_SIZE - 0x1000, &record, sizeof(record));
	memcpy(committed, flash, sizeof(flash));
	reset_fault();
}

static void recover_interrupted_recovery(void **unused)
{
	stage_committed_copy();
	assert_int_equal(recover(), EFI_FV_MIGRATION_DONE);
	const size_t total = operations;
	assert_memory_equal(flash, expected, NEW_VARIABLE_SIZE);
	assert_memory_equal(flash + STORE_SIZE / 2, expected + STORE_SIZE / 2, STORE_SIZE / 2);
	memcpy(expected, flash, sizeof(flash));
	check_migrated();

	const size_t cuts[] = { 0, 13, 0x1000, 0x2001, 0x2055, 0x20aa, 0x2080 };

	for (size_t point = 1; point <= total; point++) {
		for (size_t c = 0; c < ARRAY_SIZE(cuts); c++) {
			memcpy(flash, committed, sizeof(flash));
			reset_fault();
			fail_at = point;
			partial = cuts[c];
			assert_int_equal(recover(), EFI_FV_MIGRATION_FAILED);
			reset_fault();
			assert_true(recover() !=
				    EFI_FV_MIGRATION_FAILED);
			assert_true(!memcmp(flash, expected, sizeof(flash)));
		}
	}
}

static void reject_corrupt_snapshot(void **unused)
{
	stage_committed_copy();
	/* A CRC mismatch must be refused before any destination write or erase. */
	flash[STORE_SIZE / 2 + 0x100] ^= 1;
	assert_int_equal(recover(), EFI_FV_MIGRATION_FAILED);
	assert_int_equal(operations, 0);
	assert_true(!memcmp(flash, original, OLD_VARIABLE_SIZE));
	memcpy(flash, committed, sizeof(flash));
	/* The record CRC follows the magic, store size and data CRC. */
	flash[STORE_SIZE - 0x1000 + 16] ^= 1;
	assert_int_equal(recover(), EFI_FV_MIGRATION_FAILED);
	assert_int_equal(operations, 0);
	assert_true(!memcmp(flash, original, OLD_VARIABLE_SIZE));
}

static void defer_option_write_until_migration_finishes(void **unused)
{
	uint32_t value;

	stage_committed_copy();
	assert_int_equal(recover(), EFI_FV_MIGRATION_DONE);
	const size_t journal_erase = operations;

	memcpy(flash, committed, sizeof(flash));
	reset_fault();
	fail_at = journal_erase;
	partial = 13;
	assert_int_equal(recover(), EFI_FV_MIGRATION_FAILED);
	reset_fault();

	assert_int_equal(efi_option_set_uint("Option", 1), CB_EFI_ACCESS_ERROR);
	assert_int_equal(operations, 0);
	assert_int_equal(recover(), EFI_FV_MIGRATION_DONE);
	check_migrated();
	assert_int_equal(efi_option_set_uint("Option", 1), CB_SUCCESS);
	assert_int_equal(efi_option_get_uint("Option", &value), CB_SUCCESS);
	assert_int_equal(value, 1);
}

static void reinitialize_unrecoverable_store(void **unused)
{
	bool authenticated;

	/* The original 64 KiB primary and its FTW spare can each recover the store. */
	assert_int_equal(efi_fv_reinitialize(&device, 0x1000), CB_EFI_FVH_INVALID);
	memcpy(flash + STORE_SIZE / 2, flash, HEADER_SIZE);
	memset(flash, 0, HEADER_SIZE);
	assert_int_equal(efi_fv_reinitialize(&device, 0x1000), CB_EFI_FVH_INVALID);
	memset(flash + STORE_SIZE / 2, 0xff, HEADER_SIZE);

	flash[OLD_VARIABLE_SIZE] = 0;
	assert_int_equal(efi_fv_reinitialize(&device, 0x1000), CB_EFI_FVH_INVALID);
	flash[OLD_VARIABLE_SIZE] = 0xff;
	failed = true;
	assert_int_equal(efi_fv_reinitialize(&device, 0x1000), CB_EFI_ACCESS_ERROR);
	assert_int_equal(operations, 0);
	failed = false;

	assert_int_equal(efi_fv_reinitialize(&device, 0x1000), CB_SUCCESS);
	assert_int_equal(efi_fv_validate_store(&device, 0x1000, &authenticated), CB_SUCCESS);
	assert_true(authenticated);
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test_setup(recover_every_interruption, setup),
		cmocka_unit_test_setup(recover_interrupted_recovery, setup),
		cmocka_unit_test_setup(defer_option_write_until_migration_finishes, setup),
		cmocka_unit_test_setup(reject_corrupt_snapshot, setup),
		cmocka_unit_test_setup(reinitialize_unrecoverable_store, setup),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
