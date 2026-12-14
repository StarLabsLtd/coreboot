/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <efi_variable_service.h>
#include <option.h>
#include <smmstore.h>

#include <Uefi/UefiBaseType.h>

#include "efivars.h"
#include "option.h"

enum cb_err efi_option_initialize_store(void)
{
	struct region_device rdev;

	if (smmstore_lookup_region(&rdev))
		return CB_CMOS_OTABLE_DISABLED;

	return efi_fv_initialize(&rdev, SMM_BLOCK_SIZE);
}

static enum cb_err read_uint_option(const char *name, uint32_t *value, bool confirm_absence)
{
	struct region_device rdev;
	enum cb_err ret;
	uint32_t size;

	if (!name || !value)
		return CB_ERR_ARG;

	if (ENV_SMM && CONFIG(ASS)) {
		ret = ass_get_uint(name, value);
		if (ret != CB_ERR_NOT_IMPLEMENTED)
			return ret;
	}

	if (smmstore_lookup_region(&rdev))
		return CB_CMOS_OTABLE_DISABLED;

	size = sizeof(*value);
	ret = efi_fv_get_option(&rdev, &efi_coreboot_nv_data_guid, name, value, &size);
	/* A pending replay can hold an option absent from the current primary. */
	if (confirm_absence && !ENV_SMM && CONFIG(ASS) && ret == CB_EFI_OPTION_NOT_FOUND &&
	    !ass_store_settled(&rdev))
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
		return ass_set_uint(name, value);

	if (smmstore_lookup_region(&rdev))
		return CB_CMOS_OTABLE_DISABLED;

	/* Recovery can replace the primary on cold boot. S3 keeps the owner view. */
	if (CONFIG(ASS) && (acpi_is_wakeup_s3() || !ass_store_settled(&rdev)))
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
