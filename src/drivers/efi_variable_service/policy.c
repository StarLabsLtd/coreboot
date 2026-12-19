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
