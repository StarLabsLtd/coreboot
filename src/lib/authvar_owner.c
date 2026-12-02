/* SPDX-License-Identifier: GPL-2.0-only */
#include <commonlib/helpers.h>
#include <boot/authvar_owner.h>
#include <boot/payload_mm_authvar_candidate.h>
#include <boot/payload_mm_authvar_service.h>
#include <boot/payload_mm_authvar_writer.h>
#include <drivers/efi/efivars.h>
#include "payload_mm_authvar_coordinator.h"
#include "payload_mm_authvar_set_preflight.h"
#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_ranges.h"
#include <string.h>

#define OS_VARIABLE_RESERVE (32U * 1024U)

static bool status_error(uint64_t status)
{
	return (status & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT) != 0;
}

enum local_buffer {
	LOCAL_NV_FIRST,
	LOCAL_NV_SECOND,
	LOCAL_VOLATILE_FIRST,
	LOCAL_VOLATILE_SECOND,
	LOCAL_RECORD,
	LOCAL_BUFFER_COUNT,
};

_Static_assert(LOCAL_BUFFER_COUNT == AUTHVAR_OWNER_BUFFER_COUNT, "Variable buffer count");

size_t authvar_owner_workspace_size(size_t store_size)
{
	if (store_size > AUTHVAR_OWNER_MAX_STORE_SIZE ||
	    store_size < PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE +
		PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE + 4U)
		return 0;
	return AUTHVAR_OWNER_WORKSPACE_SIZE(store_size, AUTHVAR_OWNER_RECORDS(store_size));
}

static uint8_t *local_buffer(struct authvar_owner *local, enum local_buffer buffer)
{
	return local->storage +
		(size_t)buffer * local->limits.maximum_store_size;
}

static struct payload_mm_authvar_store_entry *local_entries(struct authvar_owner *local,
	enum local_buffer bank)
{
	return local->entries + (size_t)bank * local->limits.maximum_records;
}

static struct payload_mm_authvar_store_index bank_index(struct authvar_owner *local,
	enum local_buffer bank)
{
	return (struct payload_mm_authvar_store_index) {
		.entries = local_entries(local, bank),
		.entry_capacity = local->limits.maximum_records,
	};
}

static enum cb_err scan_bank(struct authvar_owner *local, enum local_buffer bank,
	struct payload_mm_authvar_store_index *index)
{
	*index = bank_index(local, bank);
	return payload_mm_authvar_store_scan(index, local_buffer(local, bank),
		local->limits.maximum_store_size, &local->limits);
}

static const uint8_t empty_certdb[] = { 4, 0, 0, 0 };

static uint64_t recover_certdb(struct authvar_owner *local, bool validate_only);
static uint64_t publish_candidate(struct authvar_owner *local, enum local_buffer buffer,
	const struct payload_mm_authvar_write_plan *append);

static enum local_buffer inactive_bank(const struct authvar_owner *local, bool ram)
{
	return ram ? LOCAL_VOLATILE_FIRST + (local->volatile_active ^ 1U) :
		LOCAL_NV_FIRST + (local->active ^ 1U);
}

static bool is_certdbv(const void *guid, const void *name, size_t size)
{
	return size == sizeof(authvar_certdbv_name) &&
		!memcmp(guid, authvar_certdb_guid, sizeof(authvar_certdb_guid)) &&
		!memcmp(name, authvar_certdbv_name, sizeof(authvar_certdbv_name));
}

static bool append_record(uint8_t *store, size_t capacity, size_t *offset,
	const uint8_t guid[16], const void *name, size_t name_size, uint32_t attributes,
	const void *data, size_t data_size)
{
	struct authvar_change change = {
		.record = { .name = name, .name_size = name_size, .attributes = attributes },
		.spans = { { data, data_size } },
		.span_count = 1,
	};

	memcpy(change.record.vendor_guid, guid, sizeof(change.record.vendor_guid));
	return authvar_emit_record(store, capacity, offset, &change);
}

static size_t name_bytes(const uint16_t *name, size_t capacity)
{
	if (!name || capacity < sizeof(*name))
		return 0;
	for (size_t i = 0; i < capacity / sizeof(*name); i++)
		if (!name[i])
			return (i + 1U) * sizeof(*name);
	return 0;
}

uint64_t authvar_owner_view(struct authvar_owner *local,
	struct payload_mm_authvar_view *view)
{
	if (!local || local->failed)
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	return payload_mm_authvar_view_init(view, &local->index, local->modes,
		local->runtime) == CB_SUCCESS ? PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS :
		PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
}

static uint64_t init_mode_preference(struct authvar_owner *local,
	enum payload_mm_authvar_mode_key key, uint8_t value)
{
	struct payload_mm_authvar_policy_request request;

	if (!payload_mm_authvar_mode_request(key, &request))
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	return authvar_owner_set(local, request.name, request.vendor_guid,
		PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE | PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS,
		sizeof(value), &value, true);
}

static uint64_t import_legacy_metadata(struct authvar_owner *local,
	bool add_vendor_keys, bool add_certdb)
{
	struct payload_mm_authvar_policy_request request;
	/* A legacy store carries no proof that its keys match the factory defaults. */
	const uint8_t vendor_keys_modified = 0;
	uint8_t *candidate = local_buffer(local, LOCAL_NV_SECOND);

	size_t offset = authvar_pack_bank(&local->index, NULL, 0, candidate);

	if (!offset)
		return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;
	if (add_vendor_keys) {
		if (!payload_mm_authvar_mode_request(PAYLOAD_MM_AUTHVAR_MODE_KEY_VENDOR_KEYS_NV,
			&request))
			return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		if (!append_record(candidate, local->index.store_size, &offset, request.vendor_guid,
			request.name, request.name_size,
			AUTHVAR_CERTDB_ATTRIBUTES & ~PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS,
			&vendor_keys_modified, sizeof(vendor_keys_modified)))
			return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
	}
	/* Never infer a signer binding from a retained variable. */
	if (add_certdb && !append_record(candidate, local->index.store_size, &offset, authvar_certdb_guid,
		authvar_certdb_name, sizeof(authvar_certdb_name), AUTHVAR_CERTDB_ATTRIBUTES,
		empty_certdb, sizeof(empty_certdb)))
		return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
	return publish_candidate(local, LOCAL_NV_SECOND, NULL);
}

uint64_t authvar_owner_init(struct authvar_owner *local,
	const void *store, size_t size, size_t maximum_data_size,
	authvar_owner_commit_fn *commit, authvar_owner_reload_fn *reload, void *context,
	void *storage, size_t storage_size)
{
	const size_t required = authvar_owner_workspace_size(size);

	if (!local || !store || !commit || !reload || !required || !maximum_data_size ||
	    !storage || storage_size < required ||
	    (uintptr_t)storage % _Alignof(struct payload_mm_authvar_store_entry) ||
	    (uintptr_t)local > UINTPTR_MAX - sizeof(*local) ||
	    (uintptr_t)storage < (uintptr_t)local + sizeof(*local) ||
	    (uintptr_t)storage > UINTPTR_MAX - storage_size)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	memset(local, 0, sizeof(*local));
	local->storage = storage;
	const size_t entries_offset = AUTHVAR_OWNER_ENTRIES_OFFSET(size);

	local->entries = (void *)(local->storage + entries_offset);
	memset(local->entries, 0, required - entries_offset);
	local->failed = true;
	const size_t store_data_size = size - PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE -
		PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE;
	local->limits = (struct payload_mm_authvar_store_limits) {
		.maximum_store_size = (uint32_t)size,
		.maximum_name_size = PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_NAME_SIZE,
		.maximum_data_size = store_data_size,
		.maximum_records = AUTHVAR_OWNER_RECORDS(size),
	};
	local->maximum_data_size = MIN(maximum_data_size, store_data_size);
	memcpy(local_buffer(local, LOCAL_NV_FIRST), store, size);
	if (scan_bank(local, LOCAL_NV_FIRST, &local->index) != CB_SUCCESS)
		return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;
	for (size_t i = 0; i < local->index.entry_count; i++)
		if (!(local->index.entries[i].attributes & PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE))
			return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;

	const struct payload_mm_authvar_store_entry *pk = payload_mm_authvar_mode_find(
		&local->index, PAYLOAD_MM_AUTHVAR_MODE_KEY_PK);
	const bool has_vendor_keys = payload_mm_authvar_mode_find(&local->index,
		PAYLOAD_MM_AUTHVAR_MODE_KEY_VENDOR_KEYS_NV) != NULL;
	const int enable = payload_mm_authvar_mode_byte(&local->index,
		PAYLOAD_MM_AUTHVAR_MODE_KEY_SECURE_BOOT_ENABLE);
	const bool has_enable = enable != AUTHVAR_MODE_ABSENT;

	if ((!has_vendor_keys && (pk || has_enable)) ||
	    (pk && (!pk->data_size || pk->attributes != AUTHVAR_CERTDB_ATTRIBUTES)) ||
	    enable == AUTHVAR_MODE_INVALID || (CONFIG(SECURITY_FAIL_CLOSED) && enable > 1))
		return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;

	if (!has_vendor_keys)
		local->modes = PAYLOAD_MM_AUTHVAR_MODE_SETUP;
	else if (!payload_mm_authvar_modes_read(&local->index, false, &local->modes))
		return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;

	local->commit = commit;
	local->reload = reload;
	local->commit_context = context;
	const bool has_certdb = payload_mm_authvar_store_find(&local->index, authvar_certdb_guid,
		authvar_certdb_name, sizeof(authvar_certdb_name)) != NULL;
	if (has_certdb && (!has_vendor_keys || local->index.dirty_tail_offset)) {
		uint64_t status = recover_certdb(local, true);

		if (status_error(status))
			return status;
	}
	const bool restore_enable = pk && !has_enable;
	const uint32_t interrupted = local->index.dirty_tail_offset;
	uint64_t status = 0;

	if (!has_vendor_keys || !has_certdb) {
		status = import_legacy_metadata(local, !has_vendor_keys, !has_certdb);
	} else if (interrupted) {
		/* Clear an interrupted append before runtime disables reclamation. */
		uint8_t *active = local_buffer(local, LOCAL_NV_FIRST);

		memset(active + interrupted, 0xff, size - interrupted);
		if (scan_bank(local, LOCAL_NV_FIRST, &local->index) != CB_SUCCESS)
			return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;
		status = commit(context, active, size, NULL, NULL);
	}
	if (status_error(status))
		return status;

	memset(local_buffer(local, LOCAL_VOLATILE_FIRST), 0xff, size);
	memcpy(local_buffer(local, LOCAL_VOLATILE_FIRST), store, PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE);
	size_t offset = PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE;
	if (!append_record(local_buffer(local, LOCAL_VOLATILE_FIRST), size, &offset, authvar_certdb_guid,
		authvar_certdbv_name, sizeof(authvar_certdbv_name), AUTHVAR_CERTDB_ATTRIBUTES & ~PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE,
		empty_certdb, sizeof(empty_certdb)))
		return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
	if (scan_bank(local, LOCAL_VOLATILE_FIRST, &local->volatile_index) != CB_SUCCESS)
		return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;
	local->failed = false;
	status = recover_certdb(local, false);

	if (!status_error(status) && restore_enable)
		status = init_mode_preference(local, PAYLOAD_MM_AUTHVAR_MODE_KEY_SECURE_BOOT_ENABLE, 1);
	if (!status_error(status))
		status = init_mode_preference(local, PAYLOAD_MM_AUTHVAR_MODE_KEY_CUSTOM_MODE, 0);
	if (status_error(status))
		local->failed = true;
	return status;
}

static uint64_t owner_read_view(struct authvar_owner *local, struct payload_mm_authvar_view *view)
{
	uint64_t status = authvar_owner_view(local, view);

	if (!status)
		view->ram = &local->volatile_index;
	return status;
}

uint64_t authvar_owner_get(struct authvar_owner *local,
	const uint16_t *name, const void *guid, uint32_t *attributes,
	size_t *data_size, void *data)
{
	struct payload_mm_authvar_view view;
	struct payload_mm_authvar_view_value value;
	const size_t size = name_bytes(name, PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_NAME_SIZE);

	if (!guid || !data_size || !size || !*name || (*data_size && !data))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	uint64_t status = owner_read_view(local, &view);

	if (status)
		return status;
	if (!payload_mm_authvar_view_get(&view, guid, name, size, &value))
		return PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
	const bool fits = value.data_size <= *data_size;

	*data_size = value.data_size;
	if (attributes)
		*attributes = value.attributes;
	if (!fits)
		return PAYLOAD_MM_AUTHVAR_STATUS_BUFFER_TOO_SMALL;
	memcpy(data, value.data, value.data_size);
	return 0;
}

uint64_t authvar_owner_next(struct authvar_owner *local,
	size_t *name_size, uint16_t *name, void *guid)
{
	struct payload_mm_authvar_view view;
	struct payload_mm_authvar_view_value value;

	if (!name_size || !name || !guid)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	const size_t size = name_bytes(name, *name_size);

	if (!size)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	uint64_t status = owner_read_view(local, &view);

	if (status)
		return status;
	if (size > UINT32_MAX)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	status = payload_mm_authvar_view_get_next(&view, guid, name, *name ? size : 0, &value);
	if (status)
		return status;
	const bool fits = value.name_size <= *name_size;

	*name_size = value.name_size;
	if (!fits)
		return PAYLOAD_MM_AUTHVAR_STATUS_BUFFER_TOO_SMALL;
	memcpy(name, value.name, value.name_size);
	memcpy(guid, value.vendor_guid, 16);
	return 0;
}

/* Plan the two ordinary language writes against successive private snapshots.
 * Publish both in a single FTW transaction, including when space is tight.
 */
uint64_t authvar_owner_set_languages(struct authvar_owner *local, const void *guid,
	bool iso, const void *data, size_t size, uint32_t attributes,
	const char *peer, size_t peer_length)
{
	const uint16_t *names[] = { u"Lang", u"PlatformLang" };
	const size_t lengths[] = { sizeof(u"Lang"), sizeof(u"PlatformLang") };
	struct payload_mm_authvar_view view;
	uint64_t status = authvar_owner_view(local, &view);

	if (status)
		return status;
	if (peer_length >= local->maximum_data_size)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	/* A language-code update may still need its previous volatile bank.
	 * Use the record buffer for the intermediate image and the inactive
	 * NV bank's entries to index it until the final image is ready.
	 */
	const enum local_buffer banks[] = { LOCAL_RECORD, inactive_bank(local, false) };
	uint8_t *candidate = local_buffer(local, banks[1]);
	struct payload_mm_authvar_store_index staged = local->index;
	/* The peer may be a non-terminated slice of a supported language list. */
	memcpy(candidate, peer, peer_length);
	candidate[peer_length] = 0;
	for (size_t step = 0; step < ARRAY_SIZE(banks); step++) {
		const unsigned int which = step ? !iso : iso;
		struct payload_mm_authvar_policy_request request = {
			.name = names[which], .name_size = lengths[which],
			.data = step ? data : candidate, .data_size = step ? size : peer_length + 1,
			.attributes = step ? attributes : 7,
		};
		struct authvar_set set = {
			.request = &request, .index = &staged, .at_runtime = local->runtime,
			.existing = payload_mm_authvar_store_find(&staged, guid, request.name,
				request.name_size),
		};
		struct payload_mm_authvar_write_plan write;

		memcpy(request.vendor_guid, guid, sizeof(request.vendor_guid));
		if (payload_mm_authvar_store_find(&local->volatile_index, guid,
		    request.name, request.name_size))
			return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
		status = payload_mm_authvar_set_preflight(&set);
		if (status)
			return status;
		if (set.kind != PAYLOAD_MM_AUTHVAR_SET_ORDINARY_WRITE)
			return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
		status = authvar_write_candidate(&set, local->maximum_data_size,
			local_buffer(local, banks[step]), NULL, local->limits.maximum_store_size, &write);
		if (status)
			return status;
		if (write.action != PAYLOAD_MM_AUTHVAR_WRITE_NOOP) {
			if (step)
				return publish_candidate(local, banks[1], NULL);
			staged = bank_index(local, banks[1]);
			if (payload_mm_authvar_store_scan(&staged, local_buffer(local, banks[0]),
			    local->limits.maximum_store_size, &local->limits) != CB_SUCCESS)
				return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		}
	}
	if (staged.store == local->index.store)
		return 0;
	memcpy(candidate, staged.store, staged.store_size);
	return publish_candidate(local, banks[1], NULL);
}

/* Serve what flash holds after a failed commit, as EDK2 does. The write may
 * have become durable, so publish the modes of the recovered records. Once
 * the owner is open, only a change of Setup Mode moves the SecureBoot bit.
 */
static bool reload_store(struct authvar_owner *local)
{
	uint8_t *active = local_buffer(local, LOCAL_NV_FIRST + local->active);
	uint8_t modes;
	const void *flash = local->reload(local->commit_context);

	if (!flash)
		return false;
	memcpy(active, flash, local->limits.maximum_store_size);
	if (scan_bank(local, LOCAL_NV_FIRST + local->active, &local->index) != CB_SUCCESS ||
	    !payload_mm_authvar_modes_read(&local->index, false, &modes))
		return false;
	if (local->runtime || !((modes ^ local->modes) & PAYLOAD_MM_AUTHVAR_MODE_SETUP))
		modes = (modes & ~PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT) |
			(local->modes & PAYLOAD_MM_AUTHVAR_MODE_SECURE_BOOT);
	local->modes = modes;
	return true;
}

static uint64_t commit_candidate(struct authvar_owner *local, enum local_buffer buffer,
	uint8_t modes, const struct payload_mm_authvar_store_index *next,
	const struct payload_mm_authvar_write_plan *append)
{
	if (buffer >= LOCAL_VOLATILE_FIRST) {
		local->volatile_active = buffer - LOCAL_VOLATILE_FIRST;
		local->volatile_index = *next;
		return 0;
	}

	uint64_t status = local->commit(local->commit_context, next->store, next->store_size,
		append, append ? local_buffer(local, LOCAL_RECORD) : NULL);

	if (status_error(status)) {
		if (CONFIG(SECURITY_FAIL_CLOSED) || !reload_store(local))
			local->failed = true;
		return status;
	}
	local->active = buffer - LOCAL_NV_FIRST;
	local->index = *next;
	local->modes = modes;
	return 0;
}

static uint64_t publish_candidate(struct authvar_owner *local, enum local_buffer buffer,
	const struct payload_mm_authvar_write_plan *append)
{
	struct payload_mm_authvar_store_index next;
	const bool ram = buffer >= LOCAL_VOLATILE_FIRST;
	uint8_t modes = local->modes;

	if (scan_bank(local, buffer, &next) != CB_SUCCESS ||
	    (ram ? next.dirty_tail_offset || next.entry_count != next.record_count :
		!payload_mm_authvar_modes_read(&next, local->ready || local->runtime, &modes))) {
		local->failed |= !ram;
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
	return commit_candidate(local, buffer, modes, &next, append);
}

static uint64_t authenticated_set(struct authvar_owner *local,
	const struct authvar_set *set, uint32_t confirmed)
{
	const bool volatile_store = set->volatile_store;
	const struct payload_mm_authvar_store_index *index = set->index;
	const struct payload_mm_authvar_policy_request *request = set->request;
	const enum local_buffer bank = inactive_bank(local, volatile_store);
	uint8_t *scratch = local_buffer(local, LOCAL_RECORD);
	struct payload_mm_authvar_store_index scan = bank_index(local, bank);
	struct authvar_update update;
	uint64_t status;

	/* Only the owner selects writable buffers. Never consume a borrowed input
	 * from any bank or scratch range this operation writes.
	 */
	const struct {
		const void *data;
		size_t size;
	} inputs[] = {
		{ request->name, request->name_size }, { request->data, request->data_size },
	};
	const struct {
		const void *data;
		size_t size;
	} owned[] = {
		{ local, sizeof(*local) },
		{ scratch, index->store_size },
		{ local_buffer(local, bank), index->store_size },
		{ scan.entries, scan.entry_capacity * sizeof(*scan.entries) },
		{ index->store, index->store_size },
		{ index->entries, index->entry_count * sizeof(*index->entries) },
	};
	for (size_t i = 0; i < ARRAY_SIZE(inputs); i++)
		for (size_t j = 0; j < ARRAY_SIZE(owned); j++)
			if (authvar_ranges_overlap(inputs[i].data, inputs[i].size,
			    owned[j].data, owned[j].size))
				return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (authvar_ranges_overlap(request->name, request->name_size, request->data,
	    request->data_size))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;

	if (!payload_mm_authvar_rescan(index, &local->limits, &scan) ||
	    (!volatile_store && !payload_mm_authvar_modes_read(index, true, &local->modes))) {
		local->failed = true;
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
	status = payload_mm_authvar_authorize(local, index, request,
		set->kind == PAYLOAD_MM_AUTHVAR_SET_AUTH2 ? &set->auth2 : NULL, set->existing,
		set->trusted_physical_presence, confirmed, set->post_auth_status,
		scratch, &update);
	if (status || !update.count)
		return status;
	status = payload_mm_authvar_build_candidate(index, &update, volatile_store,
		local_buffer(local, bank), &local->limits, local->maximum_data_size, &scan);
	if (!status && !volatile_store && !payload_mm_authvar_modes_valid(index, &scan,
	    local->modes, update.modes, local->runtime))
		status = PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	if (status) {
		local->failed |= !volatile_store && status == PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		return status;
	}
	return commit_candidate(local, bank, update.modes, &scan, NULL);
}

/* Replace a private diagnostic byte through FTW even if the NV log is full.
 * Only the firmware adapter supplies the identity. A retained authenticated
 * or differently shaped record must still pass normal variable authorization.
 */
uint64_t authvar_owner_update_flag(struct authvar_owner *local, const uint16_t *name,
	const void *guid, uint8_t value)
{
	struct payload_mm_authvar_view view;
	uint64_t status = authvar_owner_view(local, &view);

	if (status)
		return status;
	const struct payload_mm_authvar_store_entry *entry = payload_mm_authvar_store_find(
		&local->index, guid, name, name_bytes(name, local->limits.maximum_name_size));
	if (!entry || entry->attributes != 7 || entry->data_size != 1)
		return authvar_owner_set(local, name, guid, 7, 1, &value, false);
	if (local->index.store[entry->data_offset] == value)
		return 0;
	const enum local_buffer bank = inactive_bank(local, false);
	uint8_t *candidate = local_buffer(local, bank);

	memcpy(candidate, local->index.store, local->index.store_size);
	candidate[entry->data_offset] = value;
	return publish_candidate(local, bank, NULL);
}

static uint64_t recover_certdb(struct authvar_owner *local, bool validate_only)
{
	const struct payload_mm_authvar_store_index *index = &local->index;
	const struct payload_mm_authvar_store_entry *entry =
		payload_mm_authvar_store_find(index, authvar_certdb_guid, authvar_certdb_name, sizeof(authvar_certdb_name));
	uint8_t *filtered = local_buffer(local, LOCAL_RECORD);
	const enum local_buffer bank = inactive_bank(local, false);
	uint8_t *candidate = local_buffer(local, bank);
	size_t size;

	if (!entry)
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	if (entry->attributes != AUTHVAR_CERTDB_ATTRIBUTES ||
	    !authvar_bytes_are(index->store + entry->record_offset + 16, 16, 0) ||
	    payload_mm_authvar_certdb_prune(index, payload_mm_authvar_store_data(index, entry),
		entry->data_size, filtered, index->store_size, &size) !=
	    PAYLOAD_MM_AUTHVAR_CERTDB_OK)
		return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;
	if (validate_only || size == entry->data_size)
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	const struct authvar_change replace = { .existing = entry };
	size_t offset = authvar_pack_bank(index, &replace, 1, candidate);

	if (!offset || !append_record(candidate, index->store_size, &offset,
	    authvar_certdb_guid, authvar_certdb_name, sizeof(authvar_certdb_name), entry->attributes,
	    filtered, size))
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	return publish_candidate(local, bank, NULL);
}

static uint64_t write_owner_variable(struct authvar_owner *local,
	const uint16_t *name, const void *guid, uint32_t attributes,
	size_t data_size, const void *data, bool trusted_presence, bool firmware_option)
{
	struct payload_mm_authvar_policy_request request = {
		.attributes = attributes,
		.name = name, .name_size = name_bytes(name, PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_NAME_SIZE),
		.data = data, .data_size = data_size,
	};
	struct payload_mm_authvar_view view;
	uint64_t status;

	if (!local || !guid || request.name_size < 4 || (data_size && !data))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (trusted_presence && (local->ready || local->runtime))
		return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
	status = authvar_owner_view(local, &view);
	if (status)
		return status;
	memcpy(request.vendor_guid, guid, sizeof(request.vendor_guid));

	const struct payload_mm_authvar_store_entry *nv = payload_mm_authvar_store_find(
		&local->index, request.vendor_guid, name, request.name_size);
	const struct payload_mm_authvar_store_entry *ram = payload_mm_authvar_store_find(
		&local->volatile_index, request.vendor_guid, name, request.name_size);
	const bool volatile_store = !(attributes & PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE) &&
		(attributes || !nv);

	if (volatile_store && is_certdbv(request.vendor_guid, name, request.name_size))
		return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
	if (volatile_store && nv)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (!volatile_store && ram)
		return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
	if (volatile_store && local->runtime && !(attributes & PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED))
		return ram ? PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED :
			PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;

	struct authvar_set set = {
		.request = &request, .index = volatile_store ? &local->volatile_index : &local->index,
		.existing = volatile_store ? ram : nv,
		.at_runtime = local->runtime, .volatile_store = volatile_store,
		.firmware_option = firmware_option,
		.trusted_physical_presence = !volatile_store && trusted_presence,
		.allow_factory_defaults = volatile_store && !local->end_of_dxe && !local->ready,
	};
	status = payload_mm_authvar_set_preflight(&set);
	if (status || set.kind == PAYLOAD_MM_AUTHVAR_SET_NOOP)
		return status;
	if (set.kind == PAYLOAD_MM_AUTHVAR_SET_AUTH2)
		return authenticated_set(local, &set, 0);
	const enum local_buffer bank = inactive_bank(local, volatile_store);
	struct payload_mm_authvar_write_plan write;

	status = authvar_write_candidate(&set, local->maximum_data_size,
		local_buffer(local, bank), local_buffer(local, LOCAL_RECORD),
		local->limits.maximum_store_size, &write);
	if (status || write.action == PAYLOAD_MM_AUTHVAR_WRITE_NOOP)
		return status;
	return publish_candidate(local, bank, write.step_count ? &write : NULL);
}

uint64_t authvar_owner_set(struct authvar_owner *local,
	const uint16_t *name, const void *guid, uint32_t attributes,
	size_t data_size, const void *data, bool trusted_presence)
{
	return write_owner_variable(local, name, guid, attributes, data_size, data,
		trusted_presence, false);
}

uint64_t authvar_owner_set_option(struct authvar_owner *local, const uint16_t *name,
	uint32_t attributes, uint32_t value)
{
	const uint32_t boot = PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE |
		PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS;

	if (attributes != boot && attributes != (boot | PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	return write_owner_variable(local, name, &efi_coreboot_nv_data_guid, attributes,
		sizeof(value), &value, false, true);
}

uint64_t authvar_owner_delete_pk(struct authvar_owner *local)
{
	struct payload_mm_authvar_view view;
	struct payload_mm_authvar_policy_request request = {
		.attributes = AUTHVAR_CERTDB_ATTRIBUTES,
	};
	uint64_t status = authvar_owner_view(local, &view);

	if (status)
		return status;
	if (local->ready || local->runtime)
		return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
	payload_mm_authvar_mode_request(PAYLOAD_MM_AUTHVAR_MODE_KEY_PK, &request);
	struct authvar_set set = {
		.request = &request, .index = &local->index,
		.existing = payload_mm_authvar_mode_find(&local->index, PAYLOAD_MM_AUTHVAR_MODE_KEY_PK),
	};
	return authenticated_set(local, &set, 0);
}

uint64_t authvar_owner_confirmed_key(struct authvar_owner *local,
	uint32_t key, uint32_t mutation, const void *data, size_t size)
{
	struct payload_mm_authvar_view view;
	struct payload_mm_authvar_policy_request request;
	uint64_t status = authvar_owner_view(local, &view);
	static const uint8_t delete_auth2[] = {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0, 0, 0, 0, 0, 0,
		24, 0, 0, 0, 0, 2, 0xf1, 0x0e, 0x9d, 0xd2, 0xaf, 0x4a, 0xdf, 0x68, 0xee, 0x49,
		0x8a, 0xa9, 0x34, 0x7d, 0x37, 0x56, 0x65, 0xa7,
	};
	const bool deleting = mutation == PAYLOAD_MM_AUTHVAR_CONFIRMED_DELETE;

	if (status)
		return status;
	if (local->ready || local->runtime)
		return PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED;
	if (!payload_mm_authvar_confirmed_key_request(key, mutation, data, size, &request))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	struct authvar_set set = {
		.request = &request, .index = &local->index, .trusted_physical_presence = true,
		.existing = payload_mm_authvar_key_find(&local->index, key),
	};

	if (deleting) {
		if (!authvar_range_valid(data, size) || memcmp(data, delete_auth2, sizeof(delete_auth2)))
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		return authenticated_set(local, &set, mutation);
	}
	status = payload_mm_authvar_set_preflight(&set);
	return status ? status : authenticated_set(local, &set, mutation);
}

uint64_t authvar_owner_query(struct authvar_owner *local,
	uint32_t attributes, uint64_t *maximum_storage, uint64_t *remaining_storage,
	uint64_t *maximum_variable)
{
	struct payload_mm_authvar_view view;
	struct payload_mm_authvar_query_result result;

	if (!maximum_storage || !remaining_storage || !maximum_variable)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	uint64_t status = owner_read_view(local, &view);

	if (status)
		return status;
	status = payload_mm_authvar_view_query(&view, attributes, &result);
	if (!status) {
		*maximum_storage = result.maximum_storage;
		*remaining_storage = result.remaining_storage;
		*maximum_variable = MIN(result.maximum_variable, local->maximum_data_size);
	}
	return status;
}

uint64_t authvar_owner_ready(struct authvar_owner *local)
{
	struct payload_mm_authvar_view view;
	uint64_t status;

	status = authvar_owner_view(local, &view);
	if (status_error(status)) {
		if (local) {
			local->failed = true;
			/* Presence must end even if the store is unusable. */
			if (!CONFIG(SECURITY_FAIL_CLOSED))
				local->ready = true;
		}
		return status;
	}
	if (local->ready || local->runtime) {
		local->ready = true;
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	}
	local->ready = true;
	/* Match EDK2's 32 KiB runtime headroom trigger, not a new variable-size cap.
	 * Runtime writes cannot reclaim obsolete records once the OS takes over.
	 */
	if (local->index.store_size - local->index.used_size >= OS_VARIABLE_RESERVE)
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	const enum local_buffer bank = inactive_bank(local, false);
	size_t used = authvar_pack_bank(&local->index, NULL, 0, local_buffer(local, bank));

	if (!used || used > local->index.used_size) {
		if (CONFIG(SECURITY_FAIL_CLOSED))
			local->failed = true;
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
	return used == local->index.used_size ? 0 : publish_candidate(local, bank, NULL);
}

void authvar_owner_enter_runtime(struct authvar_owner *local)
{
	local->ready = true;
	local->runtime = true;
}
