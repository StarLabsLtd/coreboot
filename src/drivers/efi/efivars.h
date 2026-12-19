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
 */
enum cb_err efi_fv_initialize(const struct region_device *rdev, size_t block_size);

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

#define EFI_FV_PREFIX_SIZE 100U

/* Encode a bank's headers; the counter orders the banks and only a complete one has the mark */
void efi_fv_format_bank(void *header, size_t size, size_t block_size, uint32_t counter,
			bool complete);

/* Check that the region holds the start of image, or part of it, and is blank after */
enum cb_err efi_region_can_complete(const struct region_device *rdev, const void *image,
				    size_t image_size);
bool efi_region_matches(const struct region_device *rdev, size_t start,
			const void *expected, size_t expected_size);
/* Write to the region and read it back. */
enum cb_err efi_region_write(const struct region_device *rdev, size_t offset,
			     const void *data, size_t size);

#endif /* _EDK2_OPTION_H_ */
