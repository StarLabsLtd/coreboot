/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef COMMONLIB_PAYLOAD_MM_AUTHVAR_FV_H
#define COMMONLIB_PAYLOAD_MM_AUTHVAR_FV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <types.h>

#define PAYLOAD_MM_AUTHVAR_FV_MIN_BLOCKS 3U
#define PAYLOAD_MM_AUTHVAR_FV_HEADER_SIZE 72U
#define PAYLOAD_MM_AUTHVAR_FV_PREFIX_SIZE 100U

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

struct payload_mm_authvar_fv_geometry {
	uint32_t block_size;
	uint32_t block_count;
	uint32_t variable_offset;
	uint32_t variable_size;
	uint32_t working_offset;
	uint32_t working_size;
	uint32_t spare_offset;
	uint32_t spare_size;
};

bool payload_mm_authvar_fv_geometry(struct payload_mm_authvar_fv_geometry *geometry,
	size_t region_size, size_t block_size);
/* Report unsupported layouts separately from an invalid FV prefix. */
enum cb_err efi_fv_probe_auth_store(const void *image, size_t size,
	const struct payload_mm_authvar_fv_geometry *geometry, uint32_t *header_size,
	uint32_t *store_size);
bool efi_auth_store_valid(const void *header);

/* Encode only the FV and variable-store headers for the complete geometry. */
bool payload_mm_authvar_fv_format_header(void *header, size_t capacity,
	size_t region_size, size_t block_size);

#endif
