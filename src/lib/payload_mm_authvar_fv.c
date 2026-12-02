/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/payload_mm_authvar_fv.h>
#include <string.h>

#include "payload_mm_authvar_ranges.h"

bool payload_mm_authvar_fv_geometry(struct payload_mm_authvar_fv_geometry *geometry,
	size_t region_size, size_t block_size)
{
	if (!authvar_range_valid(geometry, sizeof(*geometry)) ||
	    (uintptr_t)geometry % _Alignof(*geometry))
		return false;
	memset(geometry, 0, sizeof(*geometry));
	if (!block_size || region_size > UINT32_MAX || region_size % block_size)
		return false;
	const size_t blocks = region_size / block_size;

	if (blocks < PAYLOAD_MM_AUTHVAR_FV_MIN_BLOCKS)
		return false;

	/* Reserve half the blocks for spare and one for the working area. */
	const size_t spare_size = (blocks / 2) * block_size;
	const size_t spare_offset = region_size - spare_size;
	const size_t variable_size = spare_offset - block_size;

	*geometry = (struct payload_mm_authvar_fv_geometry) {
		.block_size = block_size,
		.block_count = blocks,
		.variable_size = variable_size,
		.working_offset = variable_size,
		.working_size = block_size,
		.spare_offset = spare_offset,
		.spare_size = spare_size,
	};
	return true;
}
