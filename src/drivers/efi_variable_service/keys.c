/* SPDX-License-Identifier: GPL-2.0-only */

/* Updates of the Secure Boot keys: everything but the signature. */

#include <string.h>

#include "ass_signature.h"

uint32_t ass_key_check(enum ass_known key, uint32_t attributes, const void *data, size_t size,
		       struct ass_signed *update)
{
	if ((attributes & ~EFI_VARIABLE_APPEND_WRITE) != ASS_KEY_ATTRIBUTES)
		return ASS_STATUS_INVALID_PARAMETER;
	if (!ass_signed_parse(update, data, size) ||
	    (key == ASS_PK && (attributes & EFI_VARIABLE_APPEND_WRITE)))
		return ASS_STATUS_SECURITY_VIOLATION;
	if (update->payload.size && !ass_signature_lists_valid(update->payload.data,
							       update->payload.size,
							       key == ASS_PK))
		return ASS_STATUS_INVALID_PARAMETER;
	return ASS_STATUS_SUCCESS;
}

uint32_t ass_key_result(const struct ass_var *old, enum ass_known key, uint32_t attributes,
			const struct ass_signed *update, uint8_t *value, struct ass_var *result)
{
	const struct ass_known_name *name = &ass_known_names[key];
	const uint8_t *timestamp = update->timestamp;
	size_t size = update->payload.size;

	if (old && (attributes & EFI_VARIABLE_APPEND_WRITE)) {
		if (old->data_size > ASS_MAX_DATA_SIZE)
			return ASS_STATUS_OUT_OF_RESOURCES;
		size = old->data_size;
		memcpy(value, old->data, size);
		if (!ass_signature_lists_append(value, ASS_MAX_DATA_SIZE, &size,
						&update->payload))
			return ASS_STATUS_OUT_OF_RESOURCES;
		/* An append may carry an older time, so keep the newer one */
		if (ass_timestamp_compare(timestamp, old->timestamp) < 0)
			timestamp = old->timestamp;
	} else {
		if (!old && !size)
			return ASS_STATUS_NOT_FOUND;
		if (size > ASS_MAX_DATA_SIZE)
			return ASS_STATUS_OUT_OF_RESOURCES;
		memcpy(value, update->payload.data, size);
	}

	*result = (struct ass_var) {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = value, .data_size = size,
		.timestamp = timestamp, .attributes = ASS_KEY_ATTRIBUTES,
	};
	return ASS_STATUS_SUCCESS;
}
