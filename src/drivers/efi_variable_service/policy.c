/* SPDX-License-Identifier: GPL-2.0-only */

/* Variables that firmware has made read-only until the next boot. */

#include <commonlib/bsd/ass_mailbox.h>
#include <string.h>

#include "ass_owner.h"
#include "ass_store.h"

uint32_t ass_policy_add(struct ass_policy_list *list, const void *request, size_t size)
{
	const struct ass_params_policy *params = request;
	struct ass_policy *entry;

	if (size < sizeof(*params) || params->name_size != size - sizeof(*params) ||
	    params->name_size > ASS_POLICY_NAME_SIZE || params->unused ||
	    params->lock != ASS_POLICY_LOCK_NOW ||
	    (params->name_size && !ass_name_valid(params + 1, params->name_size)))
		return ASS_STATUS_INVALID_PARAMETER;

	for (size_t i = 0; i < list->count; i++) {
		entry = &list->entries[i];
		if (entry->name_size == params->name_size &&
		    !memcmp(entry->guid, params->guid, sizeof(entry->guid)) &&
		    !memcmp(entry->name, params + 1, entry->name_size))
			return ASS_STATUS_ALREADY_STARTED;
	}
	if (list->count == ARRAY_SIZE(list->entries))
		return ASS_STATUS_OUT_OF_RESOURCES;

	entry = &list->entries[list->count++];
	memcpy(entry->guid, params->guid, sizeof(entry->guid));
	memcpy(entry->name, params + 1, params->name_size);
	entry->name_size = params->name_size;
	return ASS_STATUS_SUCCESS;
}

/* One ADD_POLICY request after another, after a word that is never zero */
#define PACKED_LIST 1U

size_t ass_policy_pack(const struct ass_policy_list *list, uint8_t *buffer, size_t size)
{
	const uint32_t version = PACKED_LIST;
	size_t used = sizeof(version);

	if (size < used)
		return 0;
	memcpy(buffer, &version, sizeof(version));
	for (size_t i = 0; i < list->count; i++) {
		const struct ass_policy *entry = &list->entries[i];
		struct ass_params_policy params = {
			.name_size = entry->name_size, .lock = ASS_POLICY_LOCK_NOW,
		};

		if (sizeof(params) + entry->name_size > size - used)
			return 0;
		memcpy(params.guid, entry->guid, sizeof(params.guid));
		memcpy(buffer + used, &params, sizeof(params));
		memcpy(buffer + used + sizeof(params), entry->name, entry->name_size);
		used += sizeof(params) + entry->name_size;
	}
	return used;
}

bool ass_policy_load(struct ass_policy_list *list, const struct ass_store *store)
{
	const uint32_t version = PACKED_LIST;
	struct ass_params_policy params;
	struct ass_var var;
	size_t used = sizeof(version);

	list->count = 0;
	if (!ass_store_find_known(store, ASS_LOCKED_NAMES, &var) ||
	    var.data_size < sizeof(version) || memcmp(var.data, &version, sizeof(version)))
		return false;
	while (used < var.data_size) {
		const uint8_t *entry = (const uint8_t *)var.data + used;

		if (sizeof(params) > var.data_size - used)
			return false;
		memcpy(&params, entry, sizeof(params));
		used += sizeof(params);
		if (params.name_size > var.data_size - used ||
		    ass_policy_add(list, entry, sizeof(params) + params.name_size))
			return false;
		used += params.name_size;
	}
	return true;
}

bool ass_policy_locks(const struct ass_policy_list *list, const void *guid, const uint16_t *name)
{
	for (size_t i = 0; i < list->count; i++) {
		const struct ass_policy *entry = &list->entries[i];

		if (!memcmp(entry->guid, guid, sizeof(entry->guid)) &&
		    (!entry->name_size || ass_name_matches(entry->name, name, true)))
			return true;
	}
	return false;
}
