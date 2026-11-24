/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <rmodule.h>
#include <string.h>

#include "amd_pei_gop.h"

/*
 * rmodule_load() applies fixups of the caller's pointer size. The host is an
 * IA32 module and ramstage is 64-bit, so apply the 32-bit fixups here.
 */
uintptr_t amd_pei_gop_load_rmodule(void *blob, size_t size, void *destination, size_t capacity)
{
	const struct rmodule_header *header = blob;
	struct rmodule host;

	if (size < sizeof(*header) ||
	    header->payload_begin_offset < sizeof(*header) ||
	    header->payload_begin_offset > header->payload_end_offset ||
	    header->payload_end_offset > header->relocations_begin_offset ||
	    header->relocations_begin_offset > header->relocations_end_offset ||
	    header->relocations_end_offset > size || rmodule_parse(blob, &host))
		return 0;

	const size_t memory_size = header->module_program_size;
	const uint32_t link = header->module_link_start_address;
	const uint32_t entry = header->module_entry_point;
	const size_t reloc_size = header->relocations_end_offset - header->relocations_begin_offset;

	if (memory_size > capacity || (size_t)host.payload_size > memory_size ||
	    entry < link || entry - link >= (size_t)host.payload_size ||
	    reloc_size % sizeof(uint32_t))
		return 0;

	uint8_t *image = destination;
	const uint8_t *relocations = host.relocations;
	const uint32_t delta = (uintptr_t)destination - link;

	memset(image, 0, memory_size);
	memcpy(image, host.payload, host.payload_size);

	for (size_t i = 0; i < reloc_size; i += sizeof(uint32_t)) {
		const uint32_t address = read_le32(relocations + i);

		if (address < link || memory_size < sizeof(uint32_t) ||
		    address - link > memory_size - sizeof(uint32_t))
			return 0;
		uint8_t *slot = image + (address - link);
		write_le32(slot, read_le32(slot) + delta);
	}

	return (uintptr_t)destination + (entry - link);
}
