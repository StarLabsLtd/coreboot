/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Load the AMD IA32 PEI GOP. Check section and relocation bounds against
 * the space reserved for the image.
 */

#include <commonlib/endian.h>
#include <stdbool.h>
#include <string.h>
#include <Base.h>
#include <IndustryStandard/PeImage.h>

#include "amd_pei_gop.h"

#define RELOCATION_TYPE(entry)		((entry) >> 12)
#define RELOCATION_OFFSET(entry)	((entry) & 0xfff)

static bool fits(size_t offset, size_t size, size_t total)
{
	return offset <= total && size <= total - offset;
}

static bool relocate(uint8_t *image, size_t size, const EFI_IMAGE_DATA_DIRECTORY *directory,
		     uint32_t delta)
{
	size_t offset = read_le32(&directory->VirtualAddress);
	size_t end;

	if (!fits(offset, read_le32(&directory->Size), size))
		return false;

	end = offset + read_le32(&directory->Size);
	while (offset < end) {
		const EFI_IMAGE_BASE_RELOCATION *block = (const void *)(image + offset);
		size_t page;
		size_t length;

		if (!fits(offset, sizeof(*block), end))
			return false;

		page = read_le32(&block->VirtualAddress);
		length = read_le32(&block->SizeOfBlock);
		if (length < sizeof(*block) || length % sizeof(uint16_t) ||
		    !fits(offset, length, end))
			return false;

		for (size_t i = sizeof(*block); i < length; i += sizeof(uint16_t)) {
			const uint16_t entry = read_le16(image + offset + i);
			const size_t target = page + RELOCATION_OFFSET(entry);

			if (RELOCATION_TYPE(entry) == EFI_IMAGE_REL_BASED_ABSOLUTE)
				continue;
			if (RELOCATION_TYPE(entry) != EFI_IMAGE_REL_BASED_HIGHLOW ||
			    !fits(target, sizeof(uint32_t), size))
				return false;

			write_le32(image + target, read_le32(image + target) + delta);
		}
		offset += length;
	}

	return true;
}

uintptr_t load_pe32(const uint8_t *file, size_t length, void *destination, size_t capacity)
{
	const EFI_IMAGE_DOS_HEADER *dos = (const void *)file;
	const EFI_IMAGE_NT_HEADERS32 *nt;
	const EFI_IMAGE_OPTIONAL_HEADER32 *optional;
	const EFI_IMAGE_SECTION_HEADER *section;
	uint8_t *image = destination;
	size_t pe;
	size_t optional_offset;
	size_t optional_size;
	size_t section_offset;
	size_t sections;
	size_t headers;
	size_t size;
	size_t entry;

	if (length < sizeof(*dos))
		return 0;

	pe = read_le32(&dos->e_lfanew);
	if (!fits(pe, OFFSET_OF(EFI_IMAGE_NT_HEADERS32, OptionalHeader), length))
		return 0;

	nt = (const void *)(file + pe);
	optional = &nt->OptionalHeader;
	optional_offset = pe + OFFSET_OF(EFI_IMAGE_NT_HEADERS32, OptionalHeader);
	optional_size = read_le16(&nt->FileHeader.SizeOfOptionalHeader);
	if (read_le16(&nt->FileHeader.Machine) != IMAGE_FILE_MACHINE_I386 ||
	    optional_size < OFFSET_OF(EFI_IMAGE_OPTIONAL_HEADER32,
				      DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC + 1]) ||
	    !fits(optional_offset, optional_size, length) ||
	    read_le16(&optional->Magic) != EFI_IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
	    read_le32(&optional->NumberOfRvaAndSizes) <= EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC)
		return 0;

	size = read_le32(&optional->SizeOfImage);
	headers = read_le32(&optional->SizeOfHeaders);
	entry = read_le32(&optional->AddressOfEntryPoint);
	sections = read_le16(&nt->FileHeader.NumberOfSections);
	section_offset = optional_offset + optional_size;
	if (size > capacity || headers > size || headers > length || entry >= size ||
	    !fits(section_offset, sections * EFI_IMAGE_SIZEOF_SECTION_HEADER, length))
		return 0;

	memset(image, 0, size);
	memcpy(image, file, headers);

	section = (const void *)(file + section_offset);
	for (size_t i = 0; i < sections; i++) {
		const size_t source = read_le32(&section[i].PointerToRawData);
		const size_t target = read_le32(&section[i].VirtualAddress);
		const size_t raw = read_le32(&section[i].SizeOfRawData);

		if (!fits(source, raw, length) || !fits(target, raw, size))
			return 0;

		memcpy(image + target, file + source, raw);
	}

	if (!relocate(image, size,
		      &optional->DataDirectory[EFI_IMAGE_DIRECTORY_ENTRY_BASERELOC],
		      (uintptr_t)destination - read_le32(&optional->ImageBase)))
		return 0;

	return (uintptr_t)destination + entry;
}
