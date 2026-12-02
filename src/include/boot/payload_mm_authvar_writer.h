/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_WRITER_H
#define BOOT_PAYLOAD_MM_AUTHVAR_WRITER_H

#include <stdint.h>

#define PAYLOAD_MM_AUTHVAR_WRITE_MAX_STEPS 6U

enum payload_mm_authvar_write_action {
	PAYLOAD_MM_AUTHVAR_WRITE_NOOP,
	PAYLOAD_MM_AUTHVAR_WRITE_DELETE,
	PAYLOAD_MM_AUTHVAR_WRITE_TAIL_APPEND,
	PAYLOAD_MM_AUTHVAR_WRITE_RECLAIM,
};

enum payload_mm_authvar_write_step_kind {
	PAYLOAD_MM_AUTHVAR_WRITE_STATE,
	PAYLOAD_MM_AUTHVAR_WRITE_RECORD,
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

#endif
