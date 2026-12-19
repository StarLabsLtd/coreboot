/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_OWNER_H
#define ASS_OWNER_H

#include <types.h>

#define ASS_POLICY_COUNT 128
#define ASS_POLICY_NAME_SIZE 512

/* A variable, or a whole vendor GUID, that stays read-only until the next boot. */
struct ass_policy {
	uint8_t guid[16];
	uint32_t name_size;		/* 0 covers every name */
	uint16_t name[ASS_POLICY_NAME_SIZE / sizeof(uint16_t)];
};

struct ass_policy_list {
	size_t count;
	struct ass_policy entries[ASS_POLICY_COUNT];
};

/* Add the policy that an ADD_POLICY request of this size describes. */
uint32_t ass_policy_add(struct ass_policy_list *list, const void *request, size_t size);
bool ass_policy_locks(const struct ass_policy_list *list, const void *guid, const uint16_t *name);

#endif
