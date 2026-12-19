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

/* EFI variable records have no internal padding and end on a four-byte boundary. */
static inline bool efi_variable_record_bounds(size_t header, size_t name, size_t data,
	size_t *length)
{
	size_t end;

	if (__builtin_add_overflow(header, name, &end) ||
	    __builtin_add_overflow(end, data, &end) ||
	    __builtin_add_overflow(end, 3, &end))
		return false;
	*length = end & ~(size_t)3;
	return true;
}

/* A cursor walks the records of a region or of a read-only RAM image */
struct efi_record_cursor {
	const struct region_device *region;
	const uint8_t *image;
	size_t size;
	size_t offset;
	bool authenticated;
};

enum efi_record_status {
	EFI_RECORD_OK,
	EFI_RECORD_NO_HEADER,
	EFI_RECORD_BAD_BOUNDS,
	/* No writer leaves this state, and the cursor has moved past the record */
	EFI_RECORD_CORRUPT,
	EFI_RECORD_IO_ERROR,
};

struct efi_record {
	size_t header_size;
	size_t size;
	uint32_t name_size;
	uint32_t data_size;
	uint32_t attributes;
	uint8_t guid[16];
	uint8_t state;
};

enum efi_record_status efi_record_read(struct efi_record_cursor *cursor,
	struct efi_record *record);
void efi_record_format_header(void *header, bool authenticated, uint32_t attributes,
	uint32_t name_size, uint32_t data_size, const void *guid, const uint8_t *timestamp);

/* One variable to write. The name is UTF-16 and name_size counts the terminator */
struct efi_new_record {
	const void *guid;
	const void *name;
	const void *data;
	const void *timestamp;
	uint32_t name_size;
	uint32_t data_size;
	uint32_t attributes;
};

#define EFI_NO_RECORD SIZE_MAX
#define EFI_MAX_OPTION_NAME 128

/* Append new at end, which must be blank, and delete old; either may be NULL/EFI_NO_RECORD */
enum cb_err efi_record_replace(const struct region_device *rdev, bool auth_format,
			       size_t old, size_t end, const struct efi_new_record *new);

#endif /* _EDK2_OPTION_H_ */
