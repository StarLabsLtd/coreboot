/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <rmodule.h>
#include <string.h>

#include "amd_pei_gop.h"

/*
 * rmodule_load() applies fixups of the caller's pointer size. The host is an
 * IA32 module and ramstage is 64-bit, so apply the 32-bit fixups here.
 */
uintptr_t amd_pei_gop_load_rmodule(void *blob, void *destination, size_t capacity)
{
	struct rmodule host;
	const uint8_t *relocations;
	uint8_t *image = destination;
	uint32_t link;
	uint32_t delta;
	size_t count;

	if (rmodule_parse(blob, &host) || rmodule_memory_size(&host) > capacity)
		return 0;

	memset(image, 0, rmodule_memory_size(&host));
	memcpy(image, host.payload, host.payload_size);

	link = host.header->module_link_start_address;
	delta = (uintptr_t)destination - link;
	relocations = host.relocations;
	count = (host.header->relocations_end_offset -
		 host.header->relocations_begin_offset) / sizeof(uint32_t);

	for (size_t i = 0; i < count; i++) {
		uint8_t *slot = image + read_le32(relocations + i * sizeof(uint32_t)) - link;

		write_le32(slot, read_le32(slot) + delta);
	}

	return (uintptr_t)destination + rmodule_entry_offset(&host);
}
