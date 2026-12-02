/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef PAYLOAD_MM_AUTHVAR_AUTHORITY_H
#define PAYLOAD_MM_AUTHVAR_AUTHORITY_H

#include <boot/payload_mm_authvar_record.h>

#include "payload_mm_authvar_ranges.h"

/* Check protected input and output spans before interpreting their contents. */
static inline bool authvar_spans_disjoint(const struct payload_mm_authvar_record_span *spans,
	size_t count)
{
	for (size_t i = 0; i < count; i++) {
		if (!authvar_range_valid(spans[i].data, spans[i].size))
			return false;
		for (size_t j = i + 1; j < count; j++)
			if (authvar_ranges_overlap(spans[i].data, spans[i].size,
			    spans[j].data, spans[j].size))
				return false;
	}
	return true;
}

#endif
