/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Copyright (c) Microsoft Corporation.
 *
 * Adapted from EDK2 MdeModulePkg/Include/Protocol/VariablePolicy.h
 * at edk2-stable202608 (2970e5699ba6267f3384ffab20f96647578aebc8).
 */

#ifndef ASS_POLICY_WIRE_H
#define ASS_POLICY_WIRE_H

#include <stddef.h>
#include <stdint.h>
#include <types.h>

#define ASS_POLICY_REVISION 0x00010000U
#define ASS_POLICY_LOCK_NOW 1U
#define ASS_POLICY_LOCK_ON_CREATE 2U
#define ASS_POLICY_LOCK_ON_VAR_STATE 3U

struct ass_policy_entry {
	uint32_t version;
	uint16_t size, offset_to_name;
	uint8_t name_space[16];
	uint32_t min_size, max_size, attributes_must_have, attributes_cant_have;
	uint8_t lock_policy_type, padding[3];
} __packed;

_Static_assert(sizeof(struct ass_policy_entry) == 44 &&
	offsetof(struct ass_policy_entry, name_space) == 8 &&
	offsetof(struct ass_policy_entry, lock_policy_type) == 40,
	"VariablePolicy entry wire layout");

struct ass_policy_lock_state {
	uint8_t name_space[16];
	uint8_t value, padding;
} __packed;

_Static_assert(sizeof(struct ass_policy_lock_state) == 18, "VariablePolicy lock-state ABI");

#endif
