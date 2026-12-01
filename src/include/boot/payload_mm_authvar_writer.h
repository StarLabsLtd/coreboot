/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_WRITER_H
#define BOOT_PAYLOAD_MM_AUTHVAR_WRITER_H

#include <boot/payload_mm_authvar_record.h>
#include <boot/payload_mm_authvar_store_semantics.h>
#include <stddef.h>
#include <stdint.h>
#include <types.h>

#define PAYLOAD_MM_AUTHVAR_WRITE_MAX_STEPS 6U

enum payload_mm_authvar_write_action {
	PAYLOAD_MM_AUTHVAR_WRITE_NOOP,
	PAYLOAD_MM_AUTHVAR_WRITE_DELETE,
	PAYLOAD_MM_AUTHVAR_WRITE_TAIL_APPEND,
	PAYLOAD_MM_AUTHVAR_WRITE_RECLAIM,
	PAYLOAD_MM_AUTHVAR_WRITE_OUT_OF_RESOURCES,
};

enum payload_mm_authvar_write_step_kind {
	PAYLOAD_MM_AUTHVAR_WRITE_STATE,
	PAYLOAD_MM_AUTHVAR_WRITE_RECORD,
};

struct payload_mm_authvar_record_source {
	uint8_t vendor_guid[16];
	const void *name;
	size_t name_size;
	const void *data;
	size_t data_size;
	uint32_t attributes;
	uint8_t timestamp[16];
};

struct payload_mm_authvar_write_policy {
	uint32_t maximum_name_size;
	uint32_t maximum_record_size;
	uint32_t maximum_data_size;
	uint32_t maximum_records;
};

struct payload_mm_authvar_write_step {
	enum payload_mm_authvar_write_step_kind kind;
	/* Authenticated-variable-store-relative, never FV/SMMSTORE-relative. */
	uint32_t offset;
	uint32_t size;
	uint8_t expected_state;
	uint8_t new_state;
};

struct payload_mm_authvar_write_plan {
	enum payload_mm_authvar_write_action action;
	/* Authenticated-variable-store-relative, never FV/SMMSTORE-relative. */
	uint32_t record_offset;
	uint32_t record_size;
	uint32_t step_count;
	struct payload_mm_authvar_write_step steps[PAYLOAD_MM_AUTHVAR_WRITE_MAX_STEPS];
};

/*
 * Build a plan from a trusted, immutable store snapshot. The caller must
 * keep the inputs and outputs disjoint, check the return, and execute the
 * plan in the same media session. SMM callers keep the inputs and outputs
 * in SMRAM. A NULL source requests deletion.
 *
 * RECORD writes start from erased bytes. STATE writes compare and clear
 * bits in order. Check durable readback after each write. RECLAIM supplies
 * the canonical record and copy list for fault-tolerant replacement.
 */
uint64_t payload_mm_authvar_write_plan_build(
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_store_entry *replaced,
	const struct payload_mm_authvar_record_source *source,
	const struct payload_mm_authvar_write_policy *policy, bool at_runtime,
	void *record, size_t record_capacity,
	struct payload_mm_authvar_reclaim_plan *reclaim,
	struct payload_mm_authvar_write_plan *plan);

#endif
