/* SPDX-License-Identifier: GPL-2.0-only */

#include <drivers/efi/efivars.h>
#include <string.h>
#include <tests/test.h>

#define STORE_SIZE 0x80000
#define OLD_VARIABLE_SIZE 0x30000
#define HEADER_SIZE 0x60

static uint8_t flash[STORE_SIZE];
static struct region_device root, device;
static size_t operations;
static bool failed;
static const EFI_GUID guid = { 0x11223344, 0x5566, 0x7788, { 1, 2, 3, 4, 5, 6, 7, 8 } };

static void *map_flash(const struct region_device *rdev, size_t offset, size_t size)
{
	return failed ? NULL : flash + offset;
}

static ssize_t read_flash(const struct region_device *rdev, void *data, size_t offset,
	size_t size)
{
	if (failed)
		return -1;
	memcpy(data, flash + offset, size);
	return size;
}

static ssize_t write_flash(const struct region_device *rdev, const void *data,
			   size_t offset, size_t size)
{
	if (failed)
		return -1;
	operations++;
	for (size_t i = 0; i < size; i++)
		flash[offset + i] &= ((const uint8_t *)data)[i];
	return size;
}

static ssize_t erase_flash(const struct region_device *rdev, size_t offset, size_t size)
{
	if (failed)
		return -1;
	operations++;
	memset(flash + offset, 0xff, size);
	return size;
}

static const struct region_device_ops ops = {
	.mmap = map_flash,
	.readat = read_flash,
	.writeat = write_flash,
	.eraseat = erase_flash,
};

static int setup(void **unused)
{
	region_device_init(&root, &ops, 0, sizeof(flash));
	assert_int_equal(rdev_chain(&device, &root, 0, sizeof(flash)), 0);
	failed = false;
	memset(flash, 0xff, sizeof(flash));
	assert_int_equal(efi_fv_initialize(&device, 0x10000), CB_SUCCESS);
	assert_int_equal(efi_fv_set_option(&device, &guid, "option", "retained",
					 sizeof("retained")), CB_SUCCESS);
	operations = 0;
	return 0;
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
		cmocka_unit_test_setup(reinitialize_unrecoverable_store, setup),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
