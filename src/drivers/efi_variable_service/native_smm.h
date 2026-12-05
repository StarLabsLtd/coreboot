/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_NATIVE_SMM_H
#define EFI_VARIABLE_SERVICE_NATIVE_SMM_H

#include <commonlib/bsd/cb_err.h>
#include <types.h>

#include "native_capsule.h"

struct ass_mm_capsule;
struct region_device;
struct efi_variable_service_state;

/* Prepare capsule policy from producer-owned state, flash layout and trust. */
const struct ass_capsule_platform *ass_native_smm_capsule_platform(
	const struct efi_variable_service_state *state, ass_capsule_program_fn *program);

/* The flash region and policy must remain valid in SMM for the owner lifetime. */
uint64_t ass_native_smm_start(void *arena, size_t arena_size,
	const struct region_device *region, uint32_t block_size, size_t maximum_data_size,
	bool (*write_enabled)(void), bool secure_boot, bool resume, bool *restart_required);
uint32_t ass_native_smm_communicate(void *arena, void *mailbox, size_t mailbox_size,
	const struct ass_mm_capsule *capsule);
/* Firmware-private access. */
bool ass_native_smm_boot_access(void *arena, bool *allowed);
enum cb_err ass_native_smm_option(void *arena, const char *name, uint32_t *value, bool write);
bool ass_native_smm_bind_capsule(void *arena, struct ass_mm_capsule *capsule, bool resume);

#endif
