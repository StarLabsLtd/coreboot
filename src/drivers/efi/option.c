/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <efi_variable_service.h>
#include <option.h>
#include <smmstore.h>

#include <Uefi/UefiBaseType.h>

#include "../efi_variable_service/ass_media.h"
#include "efivars.h"
#include "option.h"

enum cb_err efi_option_initialize_store(void)
{
	struct region_device rdev;

	if (smmstore_lookup_region(&rdev))
		return CB_CMOS_OTABLE_DISABLED;

	return efi_fv_initialize(&rdev, SMM_BLOCK_SIZE);
}

static bool option_store_settled(const struct region_device *rdev)
{
	struct ass_ftw_plan plan;
	size_t block_size;

	if (efi_fv_store_block_size(rdev, SMM_BLOCK_SIZE, &block_size) != CB_SUCCESS)
		return false;

	const void *image = rdev_mmap_full(rdev);

	if (!image)
		return false;
	const bool clean = ass_ftw_plan(image, region_device_sz(rdev), block_size, &plan) ==
		CB_SUCCESS && plan.action == ASS_FTW_CLEAN;

	rdev_munmap(rdev, (void *)image);
	return clean;
}

static enum cb_err read_uint_option(const char *name, uint32_t *value, bool confirm_absence)
{
	struct region_device rdev;
	enum cb_err ret;
	uint32_t size;

	if (!name || !value)
		return CB_ERR_ARG;

	if (ENV_SMM && CONFIG(ASS)) {
		ret = efi_variable_service_get_uint(name, value);
		if (ret != CB_ERR_NOT_IMPLEMENTED)
			return ret;
	}

	if (smmstore_lookup_region(&rdev))
		return CB_CMOS_OTABLE_DISABLED;

	size = sizeof(*value);
	ret = efi_fv_get_option(&rdev, &efi_coreboot_nv_data_guid, name, value, &size);
	/* A pending replay can hold an option absent from the current primary. */
	if (confirm_absence && !ENV_SMM && CONFIG(ASS) && ret == CB_EFI_OPTION_NOT_FOUND &&
	    !option_store_settled(&rdev))
		return CB_EFI_ACCESS_ERROR;
	if (ret != CB_SUCCESS)
		return ret;
	if (size != sizeof(*value))
		return CB_EFI_ACCESS_ERROR;

	return CB_SUCCESS;
}

enum cb_err efi_option_get_uint(const char *name, uint32_t *value)
{
	return read_uint_option(name, value, true);
}

enum cb_err efi_option_set_uint(const char *name, uint32_t value)
{
	struct region_device rdev;
	uint32_t var = value;

	if (!name)
		return CB_ERR_ARG;

	if (ENV_SMM && CONFIG(ASS))
		return efi_variable_service_set_uint(name, value);

	if (smmstore_lookup_region(&rdev))
		return CB_CMOS_OTABLE_DISABLED;

	/* Recovery can replace the primary on cold boot. S3 keeps the owner view. */
	if (CONFIG(ASS) && (acpi_is_wakeup_s3() || !option_store_settled(&rdev)))
		return CB_EFI_ACCESS_ERROR;

	return efi_fv_set_option(&rdev, &efi_coreboot_nv_data_guid, name, &var, sizeof(var));
}

unsigned int get_uint_option(const char *name, const unsigned int fallback)
{
	uint32_t value;

	if (read_uint_option(name, &value, false) != CB_SUCCESS)
		return fallback;

	return value;
}

enum cb_err set_uint_option(const char *name, unsigned int value)
{
	return efi_option_set_uint(name, value);
}
