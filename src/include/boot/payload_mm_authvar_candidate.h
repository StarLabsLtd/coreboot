/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_CANDIDATE_H
#define BOOT_PAYLOAD_MM_AUTHVAR_CANDIDATE_H

#include <boot/payload_mm_authvar_authority.h>
#include <boot/payload_mm_authvar_writer.h>

/* The source index and changes remain immutable while packing an inactive bank. */
size_t authvar_pack_bank(const struct payload_mm_authvar_store_index *source,
	const struct authvar_change *changes, size_t count, uint8_t *candidate);
bool authvar_emit_record(uint8_t *candidate, size_t capacity, size_t *used,
	const struct authvar_change *change);
bool payload_mm_authvar_rescan(const struct payload_mm_authvar_store_index *source,
	const struct payload_mm_authvar_store_limits *limits,
	struct payload_mm_authvar_store_index *scan);
uint64_t payload_mm_authvar_build_candidate(const struct payload_mm_authvar_store_index *source,
	const struct authvar_update *update, bool volatile_store, uint8_t *candidate,
	const struct payload_mm_authvar_store_limits *limits, uint32_t maximum_data_size,
	struct payload_mm_authvar_store_index *next);

/* Build into a bank disjoint from the preflighted set and source index.
 * If record is supplied, a clean tail append also produces its erased-state media record.
 */
struct authvar_set;
uint64_t authvar_write_candidate(const struct authvar_set *set, uint32_t maximum_data_size,
	uint8_t *candidate, uint8_t *record, size_t maximum_store_size,
	struct payload_mm_authvar_write_plan *plan);

#endif
