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
#include "ass_service.h"

static size_t name_size(const uint16_t *name, size_t maximum)
{
	for (size_t i = 0; i < maximum / sizeof(*name); i++)
		if (!name[i])
			return i ? (i + 1U) * sizeof(*name) : 0;
	return 0;
}

static const struct ass_policy_entry *best_policy(
	const struct ass_policy *store, const uint16_t *name, size_t bytes,
	const void *guid, bool literal)
{
	const struct ass_policy_entry *best = NULL;
	size_t best_priority = UINT8_MAX;
	for (size_t i = 0; i < store->count; i++) {
		const struct ass_policy_entry *entry = (const void *)store->entries[i];
		const uint16_t *pattern =
			(const void *)(store->entries[i] + entry->offset_to_name);
		size_t priority = UINT8_MAX;
		if (memcmp(guid, entry->name_space, sizeof(entry->name_space)))
			continue;
		if (entry->offset_to_name != entry->size) {
			if ((size_t)(entry->size - entry->offset_to_name) != bytes)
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

const struct ass_policy_entry *ass_policy_find(const struct ass_policy *policy,
	const uint16_t *name, size_t name_size, const void *guid)
{
	return best_policy(policy, name, name_size, guid, false);
}

uint64_t ass_policy_register(struct ass_policy *store,
	const struct ass_policy_entry *entry)
{
	size_t minimum = sizeof(*entry);
	if (store->locked)
		return ASS_STATUS_WRITE_PROTECTED;
	if (entry->version != ASS_POLICY_REVISION || entry->size < minimum ||
	    entry->size > ASS_POLICY_BYTES || (entry->size & 1U) ||
	    (entry->offset_to_name & 1U) || entry->offset_to_name < minimum ||
	    entry->offset_to_name > entry->size || !entry->max_size ||
	    entry->min_size > entry->max_size ||
	    entry->lock_policy_type > ASS_POLICY_LOCK_ON_VAR_STATE)
		return ASS_STATUS_INVALID_PARAMETER;
	if (entry->lock_policy_type == ASS_POLICY_LOCK_ON_VAR_STATE) {
		minimum += sizeof(struct ass_policy_lock_state);
		if (entry->offset_to_name <= minimum ||
		    name_size((const void *)((const uint8_t *)entry + minimum),
			entry->offset_to_name - minimum) != entry->offset_to_name - minimum)
			return ASS_STATUS_INVALID_PARAMETER;
	} else if (entry->offset_to_name != minimum) {
		return ASS_STATUS_INVALID_PARAMETER;
	}
	const uint16_t *name = (const void *)((const uint8_t *)entry + entry->offset_to_name);
	size_t bytes = entry->size - entry->offset_to_name;
	if (bytes) {
		if (name_size(name, bytes) != bytes)
			return ASS_STATUS_INVALID_PARAMETER;
		size_t wildcards = 0;
		for (size_t i = 0; i + 1U < bytes / sizeof(*name); i++)
			wildcards += name[i] == '#';
		if (wildcards > UINT8_MAX)
			return ASS_STATUS_INVALID_PARAMETER;
	}
	const struct ass_policy_entry *existing =
		best_policy(store, name, bytes, entry->name_space, true);
	if (existing && (size_t)(existing->size - existing->offset_to_name) == bytes)
		return ASS_STATUS_ALREADY_STARTED;
	if (store->count == ASS_POLICY_SLOTS)
		return ASS_STATUS_OUT_OF_RESOURCES;
	memcpy(store->entries[store->count++], entry, entry->size);
	return ASS_STATUS_SUCCESS;
}

uint64_t ass_policy_check(const struct ass_policy *store, struct ass_owner *owner,
	const uint16_t *name, const void *guid, uint32_t attributes, size_t size)
{
	size_t bytes = name_size(name, ASS_STORE_DEFAULT_MAX_NAME_SIZE);
	if (!bytes)
		return ASS_STATUS_INVALID_PARAMETER;
	const struct ass_policy_entry *entry = best_policy(store, name, bytes, guid, false);
	if (!entry)
		return ASS_STATUS_SUCCESS;
	bool locked = entry->lock_policy_type == ASS_POLICY_LOCK_NOW;
	if (entry->lock_policy_type == ASS_POLICY_LOCK_ON_CREATE) {
		size_t existing_size = 0;
		uint64_t status = ass_owner_get_firmware(owner, name, guid, NULL,
			&existing_size, NULL);
		if (ass_status_error(status) && status != ASS_STATUS_NOT_FOUND &&
		    status != ASS_STATUS_BUFFER_TOO_SMALL)
			return status;
		locked = status == ASS_STATUS_SUCCESS ||
			status == ASS_STATUS_BUFFER_TOO_SMALL;
	} else if (entry->lock_policy_type == ASS_POLICY_LOCK_ON_VAR_STATE) {
		const struct ass_policy_lock_state *state =
			(const void *)((const uint8_t *)entry + sizeof(*entry));
		uint8_t value;
		size_t value_size = sizeof(value);
		uint64_t status = ass_owner_get_firmware(owner, (const void *)(state + 1),
			state->name_space, NULL, &value_size, &value);
		if (ass_status_error(status) && status != ASS_STATUS_NOT_FOUND &&
		    status != ASS_STATUS_BUFFER_TOO_SMALL)
			return status;
		locked = status == ASS_STATUS_SUCCESS &&
			value_size == sizeof(value) && value == state->value;
	}
	if (locked)
		return ASS_STATUS_WRITE_PROTECTED;
	if ((size || attributes & ASS_ATTR_APPEND_WRITE) &&
	    (size < entry->min_size || size > entry->max_size ||
	     (attributes & entry->attributes_must_have) != entry->attributes_must_have ||
	     attributes & entry->attributes_cant_have))
		return ASS_STATUS_INVALID_PARAMETER;
	return ASS_STATUS_SUCCESS;
}
