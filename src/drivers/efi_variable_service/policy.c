/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Copyright (c) Microsoft Corporation.
 * Copyright (C) 2025 Advanced Micro Devices, Inc. All rights reserved.
 *
 * Adapted from EDK2 MdeModulePkg/Library/VariablePolicyLib/VariablePolicyLib.c
 * at edk2-stable202608 (2970e5699ba6267f3384ffab20f96647578aebc8).
 */

#include <string.h>

#include "ass_owner.h"
#include "ass_store.h"

static size_t name_size(const uint16_t *name, size_t maximum)
{
	for (size_t i = 0; i < maximum / sizeof(*name); i++)
		if (!name[i])
			return i ? (i + 1U) * sizeof(*name) : 0;
	return 0;
}

static const struct ass_params_policy *best_policy(
	const struct ass_policy *store, const uint16_t *name, size_t bytes,
	const void *guid, bool literal)
{
	const struct ass_params_policy *best = NULL;
	size_t best_priority = UINT8_MAX;
	for (size_t i = 0; i < store->count; i++) {
		const struct ass_params_policy *entry = (const void *)store->entries[i];
		const uint16_t *pattern = (const void *)(entry + 1);
		size_t priority = UINT8_MAX;
		if (memcmp(guid, entry->guid, sizeof(entry->guid)))
			continue;
		if (entry->name_size) {
			if (entry->name_size != bytes)
				continue;
			bool matches = true;
			priority = 0;
			for (size_t j = 0; j + 1U < bytes / sizeof(*name); j++) {
				bool wildcard = !literal && pattern[j] == '#';
				bool hex = (name[j] >= '0' && name[j] <= '9') ||
					(name[j] >= 'A' && name[j] <= 'F') ||
					(name[j] >= 'a' && name[j] <= 'f');
				matches &= wildcard ? hex : pattern[j] == name[j];
				priority += wildcard;
			}
			if (!matches)
				continue;
		}
		if (!best || priority < best_priority) {
			best = entry;
			best_priority = priority;
		}
	}
	return best;
}

const struct ass_params_policy *ass_policy_find(const struct ass_policy *policy,
	const uint16_t *name, size_t name_size, const void *guid)
{
	return best_policy(policy, name, name_size, guid, false);
}

uint32_t ass_policy_register(struct ass_policy *store,
	const struct ass_params_policy *entry)
{
	const uint16_t *name = (const void *)(entry + 1);
	const size_t bytes = entry->name_size;

	/* A slot holds fewer characters than best_policy() can count wildcards. */
	_Static_assert((ASS_POLICY_BYTES - sizeof(*entry)) / sizeof(*name) < UINT8_MAX,
		"Policy names are too long");
	if (entry->lock != ASS_POLICY_LOCK_NOW || entry->unused ||
	    bytes > ASS_POLICY_BYTES - sizeof(*entry) ||
	    (bytes && name_size(name, bytes) != bytes))
		return ASS_STATUS_INVALID_PARAMETER;
	const struct ass_params_policy *existing =
		best_policy(store, name, bytes, entry->guid, true);
	if (existing && existing->name_size == bytes)
		return ASS_STATUS_ALREADY_STARTED;
	if (store->count == ASS_POLICY_SLOTS)
		return ASS_STATUS_OUT_OF_RESOURCES;
	memcpy(store->entries[store->count++], entry, sizeof(*entry) + bytes);
	return ASS_STATUS_SUCCESS;
}

uint32_t ass_policy_check(const struct ass_policy *store, const uint16_t *name,
	const void *guid)
{
	size_t bytes = name_size(name, ASS_STORE_DEFAULT_MAX_NAME_SIZE);
	if (!bytes)
		return ASS_STATUS_INVALID_PARAMETER;
	return best_policy(store, name, bytes, guid, false) ?
		ASS_STATUS_WRITE_PROTECTED : ASS_STATUS_SUCCESS;
}
