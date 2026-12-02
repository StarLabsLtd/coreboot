/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _EDK2_OPTION_H_
#define _EDK2_OPTION_H_

#include <types.h>
#include <commonlib/region.h>

#include <Uefi/UefiBaseType.h>

extern const EFI_GUID efi_coreboot_nv_data_guid;

/**
 * Initialize an erased EFI variable store.
 *
 * The region is left untouched unless it is erased or contains only a partial
 * programming of the expected headers from an interrupted initialization.
 * CB_EFI_FVH_INVALID means initialization was declined without modification;
 * the caller may still attempt recovery of the existing store.
 */
enum cb_err efi_fv_initialize(const struct region_device *rdev, size_t block_size);

/* Reinitialize only after recovery fails and every candidate header is invalid. */
enum cb_err efi_fv_reinitialize(const struct region_device *rdev, size_t block_size);

/* Validate an existing store without changing it. */
enum cb_err efi_fv_validate_store(const struct region_device *rdev, size_t block_size,
				 bool *auth_format);

/* Select primary/FTW snapshot geometry; malformed stores keep the preferred geometry. */
enum cb_err efi_fv_store_block_size(const struct region_device *rdev, size_t preferred,
				    size_t *block_size);

enum efi_fv_migration {
	EFI_FV_MIGRATION_FAILED = -1,
	/* There was nothing to convert or recover. */
	EFI_FV_MIGRATION_NONE,
	/* The store changed geometry, so the caller must reboot to reprobe it. */
	EFI_FV_MIGRATION_DONE,
};

bool efi_fv_migration_supported(const struct region_device *rdev);
/* Stage only after recovery and validation with the original geometry. */
enum efi_fv_migration efi_fv_migrate_4k(const struct region_device *rdev, void *scratch,
					size_t scratch_size);
/* Recover a committed conversion using a private 4 KiB buffer. */
enum efi_fv_migration efi_fv_migration_recover(const struct region_device *rdev, void *scratch,
					       size_t scratch_size);

/**
 * efi_fv_get_option
 * Use the provided EFI variable store inside the region device as variable store.
 * @rdev: the readable region to operate on
 * @guid: the vendor guid to look for
 * @name: the variable name to look for. NULL terminated.
 * @dest: memory buffer to place the result into
 * @size: on input the size of buffer pointed to by dest.
 *        on output the number of bytes written.
 */

enum cb_err efi_fv_get_option(const struct region_device *rdev,
			      const EFI_GUID *guid,
			      const char *name,
			      void *dest,
			      uint32_t *size);

/* Like efi_fv_get_option(), also returning the selected variable's attributes. */
enum cb_err efi_fv_get_option_with_attributes(const struct region_device *rdev,
	const EFI_GUID *guid, const char *name, void *dest, uint32_t *size,
	uint32_t *attributes);

/**
 * efi_fv_set_option
 * Use the provided EFI variable store inside the region device as variable store.
 * If the variable exists with the same size and contents, nothing will be written
 * to the region device.
 * @rdev: the read/writable region to operate on
 * @guid: the vendor guid to write
 * @name: the variable name to write. NULL terminated.
 * @data: memory buffer where to read data from
 * @size: the size of buffer pointed to by data
 */
enum cb_err efi_fv_set_option(const struct region_device *rdev,
			      const EFI_GUID *guid,
			      const char *name,
			      void *data,
			      uint32_t size);

enum cb_err efi_fv_print_options(const struct region_device *rdev);

#endif /* _EDK2_OPTION_H_ */
