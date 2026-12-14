/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _EDK2_OPTION_H_
#define _EDK2_OPTION_H_

#include <types.h>
#include <commonlib/endian.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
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

#define EFI_FTW_WORK_HEADER_SIZE 32U
#define EFI_FTW_WORK_STATE_OFFSET 20U
#define EFI_FTW_WORK_VALID 0xfeU

extern const uint8_t efi_ftw_working_block_guid[16];

/* Encode an uncommitted header. The caller clears the valid bit after readback. */
void efi_ftw_workspace_header(uint8_t header[EFI_FTW_WORK_HEADER_SIZE],
	size_t workspace_size);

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

#define EFI_FV_MIN_BLOCKS 3U
#define EFI_FV_HEADER_SIZE 72U
#define EFI_FV_PREFIX_SIZE 100U

/* Half the blocks are the FTW spare and one is the working area. */
#define EFI_FV_VARIABLE_SIZE(region_size, block_size) \
	(((region_size) / (block_size) - (region_size) / (block_size) / 2 - 1) * \
	 (block_size))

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

struct region_device;

enum efi_record_profile {
	EFI_RECORD_LEGACY_PLAIN,
	EFI_RECORD_LEGACY_AUTH,
	EFI_RECORD_ASS,
};

/* A cursor reads a bounded region or an immutable RAM image. */
struct efi_record_cursor {
	const struct region_device *region;
	const uint8_t *image;
	size_t size;
	size_t offset;
	enum efi_record_profile profile;
};

enum efi_record_status {
	EFI_RECORD_OK,
	EFI_RECORD_NO_HEADER,
	EFI_RECORD_BAD_BOUNDS,
	/* The state is not one a writer programs. The cursor is past the record. */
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

struct efi_fv_geometry {
	uint32_t block_size;
	uint32_t block_count;
	uint32_t variable_offset;
	uint32_t variable_size;
	uint32_t working_offset;
	uint32_t working_size;
	uint32_t spare_offset;
	uint32_t spare_size;
};

bool efi_fv_geometry(struct efi_fv_geometry *geometry,
	size_t region_size, size_t block_size);
bool efi_auth_store_valid(const void *header);

/* Encode only the FV and variable-store headers for the complete geometry. */
bool efi_fv_format_header(void *header, size_t capacity,
	size_t region_size, size_t block_size);

/* The old and new layouts share the same half-store FTW spare. */
#define EFI_STORE_OLD_BLOCK 0x10000
#define EFI_STORE_NEW_BLOCK 0x1000
#define EFI_MIGRATION_COMMITTED 0xfe
#define EFI_MIGRATION_COMPLETE 0xfc

struct efi_store_migration {
	uint8_t magic[8];
	uint32_t store_size;
	uint32_t data_crc;
	uint32_t header_crc;
	uint8_t state;
	uint8_t reserved[3];
};

_Static_assert(sizeof(struct efi_store_migration) == 24, "Migration record layout changed");

#define EFI_MIGRATION_MAGIC "EFIMIG4K"

static inline bool efi_store_erased_subset(const void *expected, const void *observed,
	size_t size)
{
	const uint8_t *a = expected;
	const uint8_t *b = observed;

	for (size_t i = 0; i < size; i++)
		if ((b[i] & a[i]) != a[i])
			return false;
	return true;
}

/* Only the single-block-map FV layout is convertible. Preserve its original
 * header bytes and authentication metadata while changing four wire fields.
 */
static inline void efi_store_migration_resize_header(uint8_t *header, uint32_t size)
{
	const size_t fv_size = EFI_FV_HEADER_SIZE;
	uint16_t checksum = 0;

	write_le32(header + 56, size / EFI_STORE_NEW_BLOCK); /* BlockMap[0].NumBlocks */
	write_le32(header + 60, EFI_STORE_NEW_BLOCK);       /* BlockMap[0].Length */
	write_le16(header + 50, 0);
	for (size_t i = 0; i < fv_size; i += sizeof(uint16_t))
		checksum += read_le16(header + i);
	write_le16(header + 50, -checksum);
	write_le32(header + fv_size + 16, size / 2 - EFI_STORE_NEW_BLOCK - fv_size);
}

#endif
