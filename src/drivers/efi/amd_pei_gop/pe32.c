/* SPDX-License-Identifier: GPL-2.0-only */
/* Bounded IA32 PE loader for the AMD PEI GOP host. */
#define EFIAPI __attribute__((cdecl, regparm(0)))
#include <commonlib/endian.h>
#include <Base.h>
#include "pe32.h"

static BOOLEAN fits(UINTN off, UINTN size, UINTN total)
{
	return off <= total && size <= total - off;
}

UINTN load_pe32(const UINT8 *file, UINTN length, void *destination, UINTN capacity)
{
	UINT8 *image = destination;
	if (length < 64 || read_le16(file) != 0x5a4d)
		return 0;
	UINTN pe = read_le32(file + 60);
	if (!fits(pe, 24, length) || read_le32(file + pe) != 0x4550 || read_le16(file + pe + 4) != 0x14c)
		return 0;
	UINTN optional = pe + 24, optional_size = read_le16(file + pe + 20);
	if (optional_size < 96 + 6 * 8 || !fits(optional, optional_size, length) ||
	    read_le16(file + optional) != 0x10b || read_le32(file + optional + 92) <= 5)
		return 0;
	UINTN size = read_le32(file + optional + 56), headers = read_le32(file + optional + 60);
	UINTN entry = read_le32(file + optional + 16), sections = read_le16(file + pe + 6);
	UINTN section_table = optional + optional_size;
	if (!size || size > capacity || size > ~0U - (UINTN)destination || headers > size ||
	    headers > length || entry >= size || sections > (length - section_table) / 40)
		return 0;
	BOOLEAN executable_entry = FALSE;
	for (UINTN i = 0; i < sections; i++) {
		const UINT8 *s = file + section_table + i * 40;
		UINTN raw = read_le32(s + 16), virt = read_le32(s + 8), target = read_le32(s + 12);
		UINTN extent = raw > virt ? raw : virt;
		if (!fits(read_le32(s + 20), raw, length) || !fits(target, extent, size) ||
		    (extent && target < headers))
			return 0;
		for (UINTN j = 0; j < i; j++) {
			const UINT8 *other = file + section_table + j * 40;
			UINTN a = read_le32(other + 8), b = read_le32(other + 16);
			UINTN n = a > b ? a : b, begin = read_le32(other + 12);
			if (extent && n && target < begin + n && begin < target + extent)
				return 0;
		}
		if ((read_le32(s + 36) & 0x20000000) && entry >= target && entry - target < extent)
			executable_entry = TRUE;
	}
	if (!executable_entry)
		return 0;
	for (UINTN i = 0; i < size; i++)
		image[i] = 0;
	for (UINTN i = 0; i < headers; i++)
		image[i] = file[i];
	for (UINTN i = 0; i < sections; i++) {
		const UINT8 *s = file + section_table + i * 40;
		for (UINTN j = 0; j < read_le32(s + 16); j++)
			image[read_le32(s + 12) + j] = file[read_le32(s + 20) + j];
	}
	UINT32 delta = (UINTN)destination - read_le32(file + optional + 28);
	UINTN offset = read_le32(file + optional + 96 + 5 * 8);
	UINTN reloc_size = read_le32(file + optional + 96 + 5 * 8 + 4);
	if (!fits(offset, reloc_size, size) || (!reloc_size && delta))
		return 0;
	UINTN end = offset + reloc_size;
	while (offset < end) {
		if (!fits(offset, 8, end))
			return 0;
		UINTN page = read_le32(image + offset), block = read_le32(image + offset + 4);
		if (block < 8 || block % 2 || !fits(offset, block, end))
			return 0;
		for (UINTN i = 8; i < block; i += 2) {
			UINT16 relocation = read_le16(image + offset + i);
			UINTN type = relocation >> 12, low = relocation & 4095;
			if (!type)
				continue;
			if (type != 3 || page > ~0U - low || !fits(page + low, 4, size))
				return 0;
			write_le32(image + page + low, read_le32(image + page + low) + delta);
		}
		offset += block;
	}
	return (UINTN)destination + entry;
}
