/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Decide whether a signed write is allowed, and work out what it changes:
 * the variable itself, the Secure Boot modes and the certificate database.
 */

#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <console/console.h>
#include <string.h>

#include "ass_owner.h"
#include "ass_verify.h"
#include "ass_store.h"
#include "ass_crypto.h"

static uint32_t verify_status(struct ass_owner *owner, enum ass_verify_status status)
{
	if (status != ASS_VERIFY_OK)
		printk(BIOS_WARNING, "ASS: signed write refused: verifier status %d\n", status);
	switch (status) {
	case ASS_VERIFY_OK:
		return ASS_STATUS_SUCCESS;
	case ASS_VERIFY_INVALID:
		return ASS_STATUS_INVALID_PARAMETER;
	case ASS_VERIFY_BUSY:
		return ASS_STATUS_DEVICE_ERROR;
	case ASS_VERIFY_NO_MEMORY:
		return ASS_STATUS_OUT_OF_RESOURCES;
	case ASS_VERIFY_MALFORMED:
	case ASS_VERIFY_REJECTED:
		return ASS_STATUS_SECURITY_VIOLATION;
	case ASS_VERIFY_UNSUPPORTED:
		return ASS_STATUS_UNSUPPORTED;
	default:
		owner->failed = true;
		return ASS_STATUS_DEVICE_ERROR;
	}
}

static enum ass_verify_status verify_signer(struct ass_owner *owner,
	const struct ass_store_index *index,
	const struct ass_policy_request *request,
	const struct ass_auth2_view *auth2,
	enum ass_target target,
	const struct ass_store_entry *existing,
	const struct ass_store_entry *certdb,
	struct ass_private_binding *binding)
{
	uint8_t attributes[4];
	struct ass_cms_verified_signer signer = { 0 };
	const struct ass_span cms = { auth2->pkcs7.data, auth2->pkcs7.size };
	const struct ass_span content[] = {
		{ request->name, request->name_size - sizeof(uint16_t) },
		{ request->vendor_guid, sizeof(request->vendor_guid) },
		{ attributes, sizeof(attributes) },
		{ auth2->timestamp, sizeof(auth2->timestamp) },
		{ auth2->payload.data, auth2->payload.size },
	};
	const bool private_target = target == ASS_TARGET_PRIVATE;

	write_le32(attributes, request->attributes);
	enum ass_verify_status status = ass_cms_verify_detached_untrusted(
		&owner->crypto, &cms, content, ARRAY_SIZE(content), &signer);

	if (status == ASS_VERIFY_OK)
		status = private_target ?
			ass_private_trust_verify(&owner->crypto, &signer,
				request, index, certdb, existing != NULL,
				auth2->payload.size != 0, binding) :
			ass_trust_store_verify(&owner->crypto, &signer,
				index, target);
	/* Preserve the persistent private authority's verification status profile. */
	if (private_target && index == &owner->index &&
	    (status == ASS_VERIFY_UNSUPPORTED || status == ASS_VERIFY_NO_MEMORY))
		return ASS_VERIFY_REJECTED;
	return status;
}

static int timestamp_compare(const uint8_t left[16], const uint8_t right[16])
{
	const int year = (int)read_le16(left) - (int)read_le16(right);

	return year ? year : memcmp(left + 2, right + 2, 5);
}

static uint32_t private_changes(struct ass_owner *owner,
	const struct ass_store_index *index,
	const struct ass_policy_request *request,
	const struct ass_store_entry *entry,
	const struct ass_private_binding *binding,
	bool deleting, bool replacing, void *scratch, struct ass_update *update)
{
	const void *data = ass_store_data(index, entry);
	size_t size = entry ? entry->data_size : 0;

	/* A replacement leaves certdb in its original position. */
	if (replacing && !deleting)
		return 0;
	if (!data) {
		owner->failed = true;
		return ASS_STATUS_DEVICE_ERROR;
	}
	if (!replacing || deleting) {
		const enum ass_certdb_result result =
			ass_certdb_compose(data, size, deleting ?
			ASS_CERTDB_REMOVE : ASS_CERTDB_ADD,
			request->vendor_guid, request->name,
			request->name_size - sizeof(uint16_t),
			deleting ? NULL : binding->digest, deleting ? 0 : binding->size,
			scratch, index->maximum_data_size, &size);

		if (result != ASS_CERTDB_OK) {
			if (result == ASS_CERTDB_INVALID)
				owner->failed = true;
			if (owner->failed)
				return ASS_STATUS_DEVICE_ERROR;
			/* As in EDK2, a full certdb is not a failed signature. */
			return result == ASS_CERTDB_NO_SPACE ? ASS_STATUS_OUT_OF_RESOURCES :
				ASS_STATUS_SECURITY_VIOLATION;
		}
		data = scratch;
	}
	struct ass_change *change = &update->changes[update->count];

	update->count++;

	*change = (struct ass_change) {
		.existing = entry,
		.record = { .name = index->store + entry->name_offset,
			.name_size = entry->name_size, .attributes = entry->attributes },
		.spans = { { data, size } }, .span_count = 1,
	};
	memcpy(change->record.vendor_guid, entry->vendor_guid, 16);
	return 0;
}

static void mode_change(struct ass_update *update,
	const struct ass_store_index *index,
	enum ass_mode_key key,
	const uint8_t *value)
{
	const struct ass_store_entry *entry =
		ass_key_find(index, key);
	struct ass_policy_request identity;

	if (!entry && !value)
		return;
	struct ass_change *change = &update->changes[update->count++];

	ass_mode_request(key, &identity);
	*change = (struct ass_change) {
		.existing = entry,
		.record = { .name = identity.name, .name_size = identity.name_size,
			.attributes = ass_mode_attributes(key) },
		.spans = { { value, value ? 1 : 0 } }, .span_count = value != NULL,
	};
	memcpy(change->record.vendor_guid, identity.vendor_guid, 16);
}

static void secure_boot_changes(struct ass_owner *owner,
	const struct ass_store_index *index,
	enum ass_target target,
	bool deleting, bool bypass, struct ass_update *update)
{
	static const uint8_t enable[] = { 0, 1 };
	const bool setup = owner->modes & ASS_MODE_SETUP;

	if (target == ASS_TARGET_PK && setup != deleting) {
		update->modes ^= ASS_MODE_SETUP;
		if (!owner->runtime) {
			if (deleting)
				update->modes &= ~ASS_MODE_SECURE_BOOT;
			else
				update->modes |= ASS_MODE_SECURE_BOOT;
			mode_change(update, index,
				ASS_MODE_KEY_SECURE_BOOT_ENABLE,
				deleting ? NULL : &enable[1]);
		}
	}
	if (bypass && !setup && (owner->modes & ASS_MODE_VENDOR_KEYS)) {
		update->modes &= ~ASS_MODE_VENDOR_KEYS;
		mode_change(update, index, ASS_MODE_KEY_VENDOR_KEYS_NV,
			&enable[0]);
	}
}

/* The signed time must be a real time, and newer than the stored one unless appending. */
static bool timestamp_acceptable(const uint8_t *timestamp, const uint8_t *old_time,
	bool append, bool bypass, bool deleting)
{
	/* EDK2 uses mMaxTimestamp for authenticated Secure Boot key deletion. */
	static const uint8_t delete_time[16] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	const bool valid_time = ass_timestamp_valid(timestamp) &&
		(append || !ass_bytes_are(timestamp, 16, 0));

	if (!valid_time && !(bypass && deleting &&
	    !memcmp(timestamp, delete_time, sizeof(delete_time))))
		return false;
	return append || bypass || !old_time || timestamp_compare(timestamp, old_time) > 0;
}

/*
 * Describe the record to write. An append keeps the stored data and adds the
 * new data after it, less the signatures a key database already holds.
 */
static uint32_t describe_record(struct ass_owner *owner, const struct ass_store_index *index,
	const struct ass_policy_request *request, const struct ass_auth2_view *auth2,
	const struct ass_store_entry *existing, bool key, const uint8_t *timestamp,
	void *scratch, struct ass_change *change)
{
	const bool append = request->attributes & EFI_VARIABLE_APPEND_WRITE;
	const void *data = auth2->payload.data;
	size_t size = auth2->payload.size;

	change->record.name = request->name;
	change->record.name_size = request->name_size;
	change->record.attributes = request->attributes & ~EFI_VARIABLE_APPEND_WRITE;
	memcpy(change->record.vendor_guid, request->vendor_guid, 16);
	memcpy(change->record.timestamp, timestamp, sizeof(change->record.timestamp));
	if (append && existing) {
		const void *old_data = ass_store_data(index, existing);
		const size_t remaining = index->store_size - existing->data_size;

		if (key && size) {
			const uint32_t status = verify_status(owner,
				ass_signature_db_filter_append(&owner->crypto, old_data,
					existing->data_size, data, size, scratch, remaining,
					&size));

			if (status)
				return status;
			data = scratch;
		} else if (size > remaining) {
			return ASS_STATUS_OUT_OF_RESOURCES;
		}
		change->spans[change->span_count++] =
			(struct ass_span) { old_data, existing->data_size };
	}
	if (size)
		change->spans[change->span_count++] = (struct ass_span) { data, size };
	return ASS_STATUS_SUCCESS;
}

uint32_t ass_authorize(struct ass_owner *owner,
	const struct ass_store_index *index,
	const struct ass_policy_request *request,
	const struct ass_auth2_view *auth2,
	const struct ass_store_entry *existing,
	bool trusted_presence, uint32_t post_auth_status, void *scratch,
	struct ass_update *update)
{
	const enum ass_target target = ass_route_key_target(
		request->vendor_guid, request->name, request->name_size);
	const bool key = target != ASS_TARGET_PRIVATE;
	const bool setup = owner->modes & ASS_MODE_SETUP;
	const bool append = request->attributes & EFI_VARIABLE_APPEND_WRITE;
	const uint8_t *old_time = existing ? ass_store_timestamp(index, existing) : NULL;
	const struct ass_store_entry *certdb = NULL;
	struct ass_private_binding binding = { 0 };
	const bool deleting = !append && !auth2->payload.size;
	const int custom = ass_mode_byte(index, ASS_MODE_KEY_CUSTOM_MODE);
	bool bypass;
	uint32_t status;

	*update = (struct ass_update) { .modes = owner->modes };
	if ((!owner->runtime && setup && (owner->modes & ASS_MODE_SECURE_BOOT)) ||
	    (owner->runtime && !owner->ready) ||
	    custom == ASS_MODE_INVALID) {
		owner->failed = true;
		return ASS_STATUS_DEVICE_ERROR;
	}
	/* As in EDK2, Setup Mode, or Custom Mode with a present user, needs no signer. */
	bypass = key && (setup || (custom == 1 && trusted_presence));
	if (request->data_size > ASS_STORE_DEFAULT_MAX_DATA_SIZE)
		return ASS_STATUS_INVALID_PARAMETER;
	if (append && target == ASS_TARGET_PK)
		return ASS_STATUS_SECURITY_VIOLATION;

	if (!timestamp_acceptable(auth2->timestamp, old_time, append, bypass, deleting))
		return ASS_STATUS_SECURITY_VIOLATION;
	/* An append signed before the stored value keeps the stored timestamp. */
	const bool retain_timestamp = append && old_time &&
		timestamp_compare(auth2->timestamp, old_time) < 0;

	if (!key) {
		certdb = ass_store_find(index, ass_certdb_guid, ass_certdb_name,
			sizeof(ass_certdb_name));
	}
	if (!bypass) {
		status = verify_status(owner, verify_signer(owner, index, request, auth2,
			target, existing, certdb, &binding));
		if (status)
			return status;
	}
	/* The append filter checks both lists before comparing their entries. */
	if (key && auth2->payload.size && (!append || !existing)) {
		status = verify_status(owner, ass_signature_db_validate(
			&owner->crypto, auth2->payload.data, auth2->payload.size,
			target == ASS_TARGET_PK ?
			ASS_PLATFORM_KEY : ASS_SIGNATURE_DB));
		if (status)
			return status;
	}
	struct ass_change *change = &update->changes[0];

	change->existing = existing;
	if (!deleting) {
		status = describe_record(owner, index, request, auth2, existing, key,
			retain_timestamp ? old_time : auth2->timestamp, scratch, change);
		if (status)
			return status;
	}

	if (post_auth_status)
		return post_auth_status;
	if (!existing && !auth2->payload.size)
		return append ? 0 : ASS_STATUS_NOT_FOUND;
	update->count = 1;
	if (key) {
		/* Enrolling a PK enables Secure Boot immediately, as in EDK2. */
		secure_boot_changes(owner, index, target, deleting, bypass, update);
		return 0;
	}
	return private_changes(owner, index, request, certdb, &binding, deleting,
		existing != NULL, scratch, update);
}
