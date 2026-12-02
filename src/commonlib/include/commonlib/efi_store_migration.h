/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef COMMONLIB_EFI_STORE_MIGRATION_H
#define COMMONLIB_EFI_STORE_MIGRATION_H

#include <commonlib/endian.h>
#include <commonlib/payload_mm_authvar_fv.h>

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
	const size_t fv_size = PAYLOAD_MM_AUTHVAR_FV_HEADER_SIZE;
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
