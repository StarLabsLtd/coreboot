/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_NATIVE_VARIABLES_H
#define EFI_VARIABLE_SERVICE_NATIVE_VARIABLES_H

#include <boot/authvar_policy.h>
#include <commonlib/bsd/cb_err.h>
#include <types.h>

struct authvar_owner;
struct ass_capsule_platform;
struct ass_capsule_source;
struct ass_capsule_transaction;
struct mm_communication_header32;

struct ass_mm_capsule {
	struct ass_capsule_transaction *transaction;
	struct ass_capsule_source *source;
	const struct ass_capsule_platform *platform;
	uint8_t *image;
};

enum ass_mm_phase {
	ASS_MM_WAIT_END_OF_DXE,
	ASS_MM_WAIT_READY_TO_LOCK,
	ASS_MM_WAIT_READY_TO_BOOT,
	ASS_MM_WAIT_EXIT_BOOT_SERVICES,
	ASS_MM_RUNTIME,
};

struct ass_variable_rules {
	struct authvar_policy policy;
	size_t varcheck_size;
	_Alignas(uint32_t) uint8_t varcheck[16 * 1024];
};

enum cb_err ass_native_option(struct authvar_owner *owner,
	const struct ass_variable_rules *rules,
	const char *name, uint32_t *value, bool write);

/* Dispatch an aligned private snapshot with a validated header and payload capacity. */
uint32_t ass_native_mm_dispatch(struct authvar_owner *owner, struct ass_variable_rules *rules,
	enum ass_mm_phase *phase, const struct ass_mm_capsule *capsule,
	struct mm_communication_header32 *wire, size_t capacity);

#endif
