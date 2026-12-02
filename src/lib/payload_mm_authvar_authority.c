/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/authvar_owner.h>
#include <boot/payload_mm_authvar_authority.h>
#include <boot/payload_mm_authvar_private_trust.h>
#include <boot/payload_mm_authvar_signature_db.h>
#include <boot/payload_mm_authvar_trust_store.h>
#include <commonlib/authvar_service.h>
#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <string.h>

#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_coordinator.h"
#include "payload_mm_authvar_private_binding.h"
#include "payload_mm_authvar_ranges.h"
#include "payload_mm_crypto/crypto.h"

static uint64_t verify_status(struct authvar_owner *owner, enum payload_mm_verify_status status)
{
	switch (status) {
	case PAYLOAD_MM_VERIFY_OK:
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	case PAYLOAD_MM_VERIFY_INVALID:
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	case PAYLOAD_MM_VERIFY_BUSY:
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	case PAYLOAD_MM_VERIFY_NO_MEMORY:
		return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
	case PAYLOAD_MM_VERIFY_MALFORMED:
	case PAYLOAD_MM_VERIFY_REJECTED:
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	case PAYLOAD_MM_VERIFY_UNSUPPORTED:
		return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
	default:
		owner->failed = true;
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
}

static enum payload_mm_verify_status verify_signer(struct authvar_owner *owner,
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_policy_request *request,
	const struct payload_mm_authvar_auth2_view *auth2,
	enum payload_mm_authvar_target target, const struct payload_mm_authvar_store_entry *existing,
	const struct payload_mm_authvar_store_entry *certdb,
	struct payload_mm_authvar_private_binding *binding)
{
	uint8_t attributes[4];
	struct payload_mm_cms_verified_signer signer = { 0 };
	const struct payload_mm_crypto_span cms = { auth2->pkcs7.data, auth2->pkcs7.size };
	const struct payload_mm_crypto_span content[] = {
		{ request->name, request->name_size - sizeof(uint16_t) },
		{ request->vendor_guid, sizeof(request->vendor_guid) },
		{ attributes, sizeof(attributes) },
		{ auth2->timestamp, sizeof(auth2->timestamp) },
		{ auth2->payload.data, auth2->payload.size },
	};
	const bool private_target = target == PAYLOAD_MM_AUTHVAR_TARGET_PRIVATE;

	write_le32(attributes, request->attributes);
	enum payload_mm_verify_status status = payload_mm_cms_verify_detached_untrusted(
		&owner->crypto, &cms, content, ARRAY_SIZE(content), &signer);

	if (status == PAYLOAD_MM_VERIFY_OK)
		status = private_target ? payload_mm_authvar_private_trust_verify(&owner->crypto, &signer,
			request, index, certdb, existing != NULL, auth2->payload.size != 0, binding) :
			payload_mm_authvar_trust_store_verify(&owner->crypto, &cms, &signer, index, target);
	if ((private_target || status == PAYLOAD_MM_VERIFY_OK) &&
	    (!payload_mm_crypto_idle() || !payload_mm_crypto_owner_is_clean(&owner->crypto))) {
		payload_mm_crypto_abort(&owner->crypto);
		if (status != PAYLOAD_MM_VERIFY_CHANGED)
			return PAYLOAD_MM_VERIFY_INTERNAL;
	}
	/* Preserve the persistent private authority's verification status profile. */
	if (private_target && index == &owner->index &&
	    (status == PAYLOAD_MM_VERIFY_UNSUPPORTED || status == PAYLOAD_MM_VERIFY_NO_MEMORY))
		return PAYLOAD_MM_VERIFY_REJECTED;
	return status;
}

static int timestamp_compare(const uint8_t left[16], const uint8_t right[16])
{
	const int year = (int)read_le16(left) - (int)read_le16(right);

	return year ? year : memcmp(left + 2, right + 2, 5);
}

static uint64_t private_changes(struct authvar_owner *owner,
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_policy_request *request,
	const struct payload_mm_authvar_store_entry *entry,
	const struct payload_mm_authvar_private_binding *binding,
	bool deleting, bool replacing, void *scratch, struct authvar_update *update)
{
	const bool volatile_store = index == &owner->volatile_index;
	const void *data = payload_mm_authvar_store_data(index, entry);
	size_t size = entry ? entry->data_size : 0;

	/* NV replacements leave certdb in its original position. The RAM bank
	 * serializes certdbv immediately before the target, even on replacement.
	 */
	if (replacing && !deleting && !volatile_store)
		return 0;
	if (!data) {
		if (!volatile_store)
			owner->failed = true;
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
	if (!replacing || deleting) {
		const enum payload_mm_authvar_certdb_result result = payload_mm_authvar_certdb_compose(
			data, size, deleting ? PAYLOAD_MM_AUTHVAR_CERTDB_REMOVE :
			PAYLOAD_MM_AUTHVAR_CERTDB_ADD, request->vendor_guid, request->name,
			request->name_size - sizeof(uint16_t), deleting ? NULL : binding->digest,
			deleting ? 0 : binding->size, scratch,
			volatile_store ? index->store_size : index->maximum_data_size, &size);

		if (result != PAYLOAD_MM_AUTHVAR_CERTDB_OK) {
			if (!volatile_store && result == PAYLOAD_MM_AUTHVAR_CERTDB_INVALID)
				owner->failed = true;
			if (volatile_store)
				return result == PAYLOAD_MM_AUTHVAR_CERTDB_NO_SPACE ?
					PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES :
					PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
			return owner->failed ? PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR :
				PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		}
		data = scratch;
	}
	struct authvar_change *change = &update->changes[volatile_store ? 0 : update->count];

	update->count++;

	*change = (struct authvar_change) {
		.existing = entry,
		.record = { .name = index->store + entry->name_offset, .name_size = entry->name_size,
			.attributes = entry->attributes },
		.spans = { { data, size } }, .span_count = 1,
	};
	memcpy(change->record.vendor_guid, entry->vendor_guid, 16);
	return 0;
}

static void mode_change(struct authvar_update *update,
	const struct payload_mm_authvar_store_index *index, enum payload_mm_authvar_mode_key key,
	const uint8_t *value)
{
	const struct payload_mm_authvar_store_entry *entry = payload_mm_authvar_mode_find(index, key);
	struct payload_mm_authvar_policy_request identity;

	if (!entry && !value)
		return;
	struct authvar_change *change = &update->changes[update->count++];

	payload_mm_authvar_mode_request(key, &identity);
	*change = (struct authvar_change) {
		.existing = entry,
		.record = { .name = identity.name, .name_size = identity.name_size,
			.attributes = payload_mm_authvar_mode_attributes(key) },
		.spans = { { value, value ? 1 : 0 } }, .span_count = value != NULL,
	};
	memcpy(change->record.vendor_guid, identity.vendor_guid, 16);
}

static void secure_boot_changes(struct authvar_owner *owner,
	const struct payload_mm_authvar_store_index *index, enum payload_mm_authvar_target target,
	bool deleting, bool bypass, bool defer_secure_boot, struct authvar_update *update)
{
	static const uint8_t enable[] = { 0, 1 };
	const bool setup = owner->modes & PAYLOAD_MM_AUTHVAR_MODE_SETUP;

	if (target == PAYLOAD_MM_AUTHVAR_TARGET_PK && setup != deleting) {
		update->modes ^= PAYLOAD_MM_AUTHVAR_MODE_SETUP;
		if (!owner->runtime) {
			const bool enforce = !defer_secure_boot;

			if (deleting)
				update->modes &= ~PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT;
			else if (enforce)
				update->modes |= PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT;
			mode_change(update, index, PAYLOAD_MM_AUTHVAR_MODE_KEY_SECURE_BOOT_ENABLE,
				deleting ? NULL : &enable[enforce]);
		}
	}
	if (bypass && !setup && (owner->modes & PAYLOAD_MM_AUTHVAR_MODE_VENDOR_KEYS)) {
		update->modes &= ~PAYLOAD_MM_AUTHVAR_MODE_VENDOR_KEYS;
		mode_change(update, index, PAYLOAD_MM_AUTHVAR_MODE_KEY_VENDOR_KEYS_NV, &enable[0]);
	}
}

uint64_t payload_mm_authvar_authorize(struct authvar_owner *owner,
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_policy_request *request,
	const struct payload_mm_authvar_auth2_view *auth2,
	const struct payload_mm_authvar_store_entry *existing,
	bool trusted_presence, uint32_t confirmed, uint64_t post_auth_status,
	void *scratch, struct authvar_update *update)
{
	const bool volatile_store = index == &owner->volatile_index;
	const enum payload_mm_authvar_target target = payload_mm_authvar_route_key_target(
		request->vendor_guid, request->name, request->name_size);
	const bool key = target != PAYLOAD_MM_AUTHVAR_TARGET_PRIVATE;
	const bool setup = !volatile_store && (owner->modes & PAYLOAD_MM_AUTHVAR_MODE_SETUP);
	const uint32_t attributes = request->attributes & ~PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE;
	const bool append = request->attributes & PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE;
	const uint8_t *old_time = existing ? index->store + existing->record_offset + 16 : NULL;
	const struct payload_mm_authvar_store_entry *certdb = NULL;
	struct payload_mm_authvar_private_binding binding = { 0 };
	const bool deleting = !append && (!auth2 || !auth2->payload.size);
	const int custom = !volatile_store && (auth2 || confirmed) ?
		payload_mm_authvar_mode_byte(index, PAYLOAD_MM_AUTHVAR_MODE_KEY_CUSTOM_MODE) :
		AUTHVAR_MODE_ABSENT;
	bool bypass, retain_timestamp = false;
	uint64_t status;

	*update = (struct authvar_update) { .modes = owner->modes };
	if ((!volatile_store && !owner->runtime && setup &&
	     (owner->modes & PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT)) ||
	    (!volatile_store && owner->runtime && !owner->ready) ||
	    custom == AUTHVAR_MODE_INVALID) {
		owner->failed = true;
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
	bypass = key && !volatile_store && (setup || custom == 1) && trusted_presence;
	if (confirmed && !bypass)
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;

	if (!auth2) {
		/* Only the firmware PK reset and a confirmed key deletion use this path. */
		if (volatile_store || owner->ready || owner->runtime || !key ||
		    (!confirmed && target != PAYLOAD_MM_AUTHVAR_TARGET_PK) ||
		    (confirmed && confirmed != PAYLOAD_MM_AUTHVAR_CONFIRMED_DELETE))
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		if (!confirmed && setup && payload_mm_authvar_mode_find(index,
		    PAYLOAD_MM_AUTHVAR_MODE_KEY_SECURE_BOOT_ENABLE)) {
			owner->failed = true;
			return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		}
		if (!existing)
			return 0;
		if (confirmed && existing->attributes != attributes)
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	} else {
		if (request->data_size > PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_DATA_SIZE)
			return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
		if ((key && volatile_store) || (append && target == PAYLOAD_MM_AUTHVAR_TARGET_PK))
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		const bool setup_replace = bypass && setup && auth2->payload.size;
		const int order = old_time ? timestamp_compare(auth2->timestamp, old_time) : 1;

		retain_timestamp = order < 0 && (append || setup_replace);
		if (!append && !confirmed && !setup_replace && order <= 0)
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		if (!bypass && setup && target == PAYLOAD_MM_AUTHVAR_TARGET_PK)
			return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
		if (!key) {
			certdb = payload_mm_authvar_store_find(index, authvar_certdb_guid,
				volatile_store ? authvar_certdbv_name : authvar_certdb_name,
				volatile_store ? sizeof(authvar_certdbv_name) : sizeof(authvar_certdb_name));
		}
		if (!bypass) {
			status = verify_status(owner, verify_signer(owner, index, request, auth2,
				target, existing, certdb, &binding));
			if (status)
				return status;
		}
		/* The append filter validates both lists before comparing their entries. */
		if (key && auth2->payload.size && (!append || !existing)) {
			status = verify_status(owner, payload_mm_authvar_signature_db_validate(
				&owner->crypto, auth2->payload.data, auth2->payload.size,
				target == PAYLOAD_MM_AUTHVAR_TARGET_PK ? PAYLOAD_MM_AUTHVAR_PLATFORM_KEY :
				PAYLOAD_MM_AUTHVAR_SIGNATURE_DB));
			if (status)
				return status;
		}
	}
	struct authvar_change *change = &update->changes[volatile_store ? 1 : 0];

	change->existing = existing;
	if (!deleting) {
		change->record.name = request->name;
		change->record.name_size = request->name_size;
		change->record.attributes = attributes;
		memcpy(change->record.vendor_guid, request->vendor_guid, 16);
		memcpy(change->record.timestamp, retain_timestamp ?
			old_time : auth2->timestamp, sizeof(change->record.timestamp));

		const void *data = auth2->payload.data;
		size_t size = auth2->payload.size;

		if (append && existing) {
			const void *old_data = payload_mm_authvar_store_data(index, existing);
			const size_t remaining = index->store_size - existing->data_size;

			if (key && size) {
				status = verify_status(owner, payload_mm_authvar_signature_db_filter_append(
					&owner->crypto, old_data, existing->data_size, data, size, scratch,
					remaining, &size));
				if (status)
					return status;
				data = scratch;
			} else if (size > remaining) {
				return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
			}
			change->spans[change->span_count++] =
				(struct payload_mm_authvar_record_span) { old_data, existing->data_size };
		}
		if (size)
			change->spans[change->span_count++] =
				(struct payload_mm_authvar_record_span) { data, size };
	}

	if (post_auth_status)
		return post_auth_status;
	if (!existing && auth2 && !auth2->payload.size)
		return append ? 0 : PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
	update->count = 1;
	if (key) {
		/* Confirmed factory enrollment enables Secure Boot immediately. */
		secure_boot_changes(owner, index, target, deleting, bypass && (auth2 || confirmed),
			!confirmed && owner->defer_secure_boot_on_enrollment, update);
		return 0;
	}
	if (!volatile_store && deleting &&
	    (!payload_mm_authvar_timestamp_store_valid(old_time) ||
	     authvar_bytes_are(old_time, 16, 0))) {
		owner->failed = true;
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
	return private_changes(owner, index, request, certdb, &binding, deleting,
		existing != NULL, scratch, update);
}
