/* SPDX-License-Identifier: GPL-2.0-only */
#include <commonlib/helpers.h>
#include <drivers/efi/efivars.h>
#include <string.h>

#include "ass_media.h"
#include "ass_owner.h"
#include "ass_store.h"
#include "ass_verify.h"
#include "ass_service.h"

#define OS_VARIABLE_RESERVE (32U * 1024U)

enum local_buffer {
	LOCAL_NV_FIRST,
	LOCAL_NV_SECOND,
	LOCAL_VOLATILE_FIRST,
	LOCAL_VOLATILE_SECOND,
	LOCAL_RECORD,
	LOCAL_BUFFER_COUNT,
};

_Static_assert(LOCAL_BUFFER_COUNT == ASS_OWNER_BUFFER_COUNT, "Variable buffer count");

static size_t ass_owner_workspace_size(size_t store_size)
{
	if (store_size > ASS_OWNER_MAX_STORE_SIZE ||
	    store_size < ASS_STORE_HEADER_SIZE +
		ASS_RECORD_HEADER_SIZE + 4U)
		return 0;
	return ASS_OWNER_WORKSPACE_SIZE(store_size, ASS_OWNER_RECORDS(store_size));
}

static uint8_t *local_buffer(struct ass_owner *local, enum local_buffer buffer)
{
	return local->storage +
		(size_t)buffer * local->limits.maximum_store_size;
}

static struct ass_store_entry *local_entries(struct ass_owner *local,
	enum local_buffer bank)
{
	return local->entries + (size_t)bank * local->limits.maximum_records;
}

static struct ass_store_index bank_index(struct ass_owner *local,
	enum local_buffer bank)
{
	return (struct ass_store_index) {
		.entries = local_entries(local, bank),
		.entry_capacity = local->limits.maximum_records,
	};
}

static enum cb_err scan_bank(struct ass_owner *local, enum local_buffer bank,
	struct ass_store_index *index)
{
	*index = bank_index(local, bank);
	return ass_store_scan(index, local_buffer(local, bank),
		local->limits.maximum_store_size, &local->limits);
}

static const uint8_t empty_certdb[] = { 4, 0, 0, 0 };

static uint64_t recover_certdb(struct ass_owner *local, bool validate_only);
static uint64_t publish_candidate(struct ass_owner *local, enum local_buffer buffer,
	const struct ass_write_plan *append);

static enum local_buffer inactive_bank(const struct ass_owner *local, bool ram)
{
	return ram ? LOCAL_VOLATILE_FIRST + (local->volatile_active ^ 1U) :
		LOCAL_NV_FIRST + (local->active ^ 1U);
}

static bool append_record(uint8_t *store, size_t capacity, size_t *offset,
	const uint8_t guid[16], const void *name, size_t name_size, uint32_t attributes,
	const void *data, size_t data_size)
{
	struct ass_change change = {
		.record = { .name = name, .name_size = name_size, .attributes = attributes },
		.spans = { { data, data_size } },
		.span_count = 1,
	};

	memcpy(change.record.vendor_guid, guid, sizeof(change.record.vendor_guid));
	return ass_emit_record(store, capacity, offset, &change);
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

uint64_t ass_owner_view(struct ass_owner *local,
	struct ass_view *view)
{
	if (!local || local->failed)
		return ASS_STATUS_DEVICE_ERROR;
	return ass_view_init(view, &local->index, local->modes,
		local->runtime) == CB_SUCCESS ? ASS_STATUS_SUCCESS :
		ASS_STATUS_DEVICE_ERROR;
}

static uint64_t init_mode_preference(struct ass_owner *local,
	enum ass_mode_key key, uint8_t value)
{
	struct ass_policy_request request;

	if (!ass_mode_request(key, &request))
		return ASS_STATUS_DEVICE_ERROR;
	return ass_owner_set(local, request.name, request.vendor_guid,
		ASS_ATTR_NON_VOLATILE |
		ASS_ATTR_BOOTSERVICE_ACCESS,
		sizeof(value), &value, true);
}

static bool has_secure_boot_keys(const struct ass_store_index *index)
{
	for (size_t i = 0; i < index->entry_count; i++) {
		const struct ass_store_entry *entry = &index->entries[i];

		if (ass_route_key_target(entry->vendor_guid,
		    index->store + entry->name_offset, entry->name_size) !=
		    ASS_TARGET_PRIVATE)
			return true;
	}
	return false;
}

static bool add_mode(uint8_t *store, size_t capacity, size_t *offset, uint32_t key,
	uint32_t attributes, uint8_t value)
{
	struct ass_policy_request request;

	return ass_mode_request(key, &request) &&
		append_record(store, capacity, offset, request.vendor_guid, request.name,
			request.name_size, attributes, &value, sizeof(value));
}

/*
 * Add the Secure Boot metadata that a new or legacy store lacks. A store
 * holding keys carries no proof that they are the factory defaults.
 */
static uint64_t import_metadata(struct ass_owner *local, bool add_vendor_keys,
	bool add_certdb, bool add_custom_mode)
{
	const size_t capacity = local->index.store_size;
	uint8_t *candidate = local_buffer(local, LOCAL_NV_SECOND);
	size_t offset = ass_pack_bank(&local->index, NULL, 0, candidate);

	if (!offset)
		return ASS_STATUS_VOLUME_CORRUPTED;
	if ((add_custom_mode && !add_mode(candidate, capacity, &offset,
		ASS_MODE_KEY_CUSTOM_MODE,
		ASS_ATTR_NON_VOLATILE |
		ASS_ATTR_BOOTSERVICE_ACCESS, 0)) ||
	    (add_certdb && !append_record(candidate, capacity, &offset,
		ass_certdb_guid, ass_certdb_name, sizeof(ass_certdb_name),
		ASS_CERTDB_ATTRIBUTES, empty_certdb, sizeof(empty_certdb))) ||
	    (add_vendor_keys && !add_mode(candidate, capacity, &offset,
		ASS_MODE_KEY_VENDOR_KEYS_NV,
		ASS_CERTDB_ATTRIBUTES & ~ASS_ATTR_RUNTIME_ACCESS,
		!has_secure_boot_keys(&local->index))))
		return ASS_STATUS_OUT_OF_RESOURCES;
	return publish_candidate(local, LOCAL_NV_SECOND, NULL);
}

uint64_t ass_owner_open(struct ass_owner *local, struct ass_flash *flash,
	const struct region_device *region, void *storage, size_t storage_size,
	size_t maximum_data_size, size_t preferred_block_size)
{
	uint64_t status = ass_flash_open(flash, region);

	if (status)
		return status;
	const void *store = flash->media.store;
	const size_t size = flash->media.store_size;
	const size_t required = ass_owner_workspace_size(size);

	if (!local || !store || !required || !maximum_data_size ||
	    !storage || storage_size < required ||
	    (uintptr_t)storage % _Alignof(struct ass_store_entry))
		return ASS_STATUS_INVALID_PARAMETER;
	memset(local, 0, sizeof(*local));
	local->storage = storage;
	const size_t entries_offset = ASS_OWNER_ENTRIES_OFFSET(size);

	local->entries = (void *)(local->storage + entries_offset);
	memset(local->entries, 0, required - entries_offset);
	local->failed = true;
	const size_t store_data_size = size - ASS_STORE_HEADER_SIZE -
		ASS_RECORD_HEADER_SIZE;
	local->limits = (struct ass_store_limits) {
		.maximum_store_size = (uint32_t)size,
		.maximum_name_size = ASS_STORE_DEFAULT_MAX_NAME_SIZE,
		.maximum_data_size = store_data_size,
		.maximum_records = ASS_OWNER_RECORDS(size),
	};
	local->maximum_data_size = MIN(maximum_data_size, store_data_size);
	memcpy(local_buffer(local, LOCAL_NV_FIRST), store, size);
	if (scan_bank(local, LOCAL_NV_FIRST, &local->index) != CB_SUCCESS)
		return ASS_STATUS_VOLUME_CORRUPTED;
	for (size_t i = 0; i < local->index.entry_count; i++)
		if (!(local->index.entries[i].attributes &
		      ASS_ATTR_NON_VOLATILE))
			return ASS_STATUS_VOLUME_CORRUPTED;

	const struct ass_store_entry *pk = ass_mode_find(
		&local->index, ASS_MODE_KEY_PK);
	const bool has_vendor_keys = ass_mode_find(&local->index,
		ASS_MODE_KEY_VENDOR_KEYS_NV) != NULL;
	const int enable = ass_mode_byte(&local->index,
		ASS_MODE_KEY_SECURE_BOOT_ENABLE);
	const bool has_enable = enable != ASS_MODE_ABSENT;

	if ((pk && (!pk->data_size || pk->attributes != ASS_CERTDB_ATTRIBUTES)) ||
	    enable == ASS_MODE_INVALID || (CONFIG(SECURITY_FAIL_CLOSED) && enable > 1))
		return ASS_STATUS_VOLUME_CORRUPTED;

	/* Importing VendorKeysNv below rereads the modes from the new store. */
	if (!has_vendor_keys)
		local->modes = ASS_MODE_SETUP;
	else if (!ass_modes_read(&local->index, false, &local->modes))
		return ASS_STATUS_VOLUME_CORRUPTED;

	local->flash = flash;
	const bool migrate = preferred_block_size == EFI_STORE_NEW_BLOCK &&
		flash->media.block_size == EFI_STORE_OLD_BLOCK &&
		efi_fv_migration_supported(region);
	const bool has_certdb = ass_store_find(&local->index,
		ass_certdb_guid, ass_certdb_name, sizeof(ass_certdb_name)) != NULL;
	if (has_certdb && (migrate || !has_vendor_keys || local->index.dirty_tail_offset)) {
		status = recover_certdb(local, true);

		if (ass_status_error(status))
			return status;
	}
	const struct ass_store_entry *custom = ass_mode_find(&local->index,
		ASS_MODE_KEY_CUSTOM_MODE);

	/* A full legacy store can make room for metadata only after conversion. */
	if (migrate) {
		if (custom && custom->attributes != ass_mode_attributes(ASS_MODE_KEY_CUSTOM_MODE))
			return ASS_STATUS_INVALID_PARAMETER;
		const enum efi_fv_migration result = efi_fv_migrate_4k(region, flash->scratch,
			flash->media.block_size);

		if (result == EFI_FV_MIGRATION_FAILED)
			return ASS_STATUS_DEVICE_ERROR;
		if (result == EFI_FV_MIGRATION_DONE)
			return ASS_OWNER_MIGRATED;
	}
	const bool restore_enable = pk && !has_enable;
	const uint32_t interrupted = local->index.dirty_tail_offset;

	if (!has_vendor_keys || !has_certdb || !custom) {
		status = import_metadata(local, !has_vendor_keys, !has_certdb, !custom);
	} else if (interrupted) {
		/* Clear an interrupted append before runtime disables reclamation. */
		uint8_t *active = local_buffer(local, LOCAL_NV_FIRST);

		memset(active + interrupted, 0xff, size - interrupted);
		if (scan_bank(local, LOCAL_NV_FIRST, &local->index) != CB_SUCCESS)
			return ASS_STATUS_VOLUME_CORRUPTED;
		status = ass_media_commit(flash, active, size, NULL, NULL);
	}
	if (ass_status_error(status))
		return status;

	memset(local_buffer(local, LOCAL_VOLATILE_FIRST), 0xff, size);
	memcpy(local_buffer(local, LOCAL_VOLATILE_FIRST), store,
		ASS_STORE_HEADER_SIZE);
	if (scan_bank(local, LOCAL_VOLATILE_FIRST, &local->volatile_index) != CB_SUCCESS)
		return ASS_STATUS_VOLUME_CORRUPTED;
	local->failed = false;
	status = recover_certdb(local, false);

	if (!ass_status_error(status) && restore_enable)
		status = init_mode_preference(local,
			ASS_MODE_KEY_SECURE_BOOT_ENABLE, 1);
	if (!ass_status_error(status))
		status = init_mode_preference(local,
			ASS_MODE_KEY_CUSTOM_MODE, 0);
	if (ass_status_error(status))
		local->failed = true;
	return status;
}

static uint64_t owner_read_view(struct ass_owner *local,
	struct ass_view *view)
{
	uint64_t status = ass_owner_view(local, view);

	if (!status)
		view->ram = &local->volatile_index;
	return status;
}

/* Firmware reads, such as policy checks, also see boot-service variables at runtime. */
uint64_t ass_owner_get_firmware(struct ass_owner *local, const uint16_t *name,
	const void *guid, uint32_t *attributes, size_t *data_size, void *data)
{
	const bool runtime = local->runtime;

	local->runtime = false;
	const uint64_t status = ass_owner_get(local, name, guid, attributes, data_size, data);
	local->runtime = runtime;
	return status;
}

uint64_t ass_owner_get(struct ass_owner *local,
	const uint16_t *name, const void *guid, uint32_t *attributes,
	size_t *data_size, void *data)
{
	struct ass_view view;
	struct ass_view_value value;
	const size_t size = name_bytes(name, ASS_STORE_DEFAULT_MAX_NAME_SIZE);

	if (!guid || !data_size || !size || !*name || (*data_size && !data))
		return ASS_STATUS_INVALID_PARAMETER;
	uint64_t status = owner_read_view(local, &view);

	if (status)
		return status;
	if (!ass_view_get(&view, guid, name, size, &value))
		return ASS_STATUS_NOT_FOUND;
	const bool fits = value.data_size <= *data_size;

	*data_size = value.data_size;
	if (attributes)
		*attributes = value.attributes;
	if (!fits)
		return ASS_STATUS_BUFFER_TOO_SMALL;
	memcpy(data, value.data, value.data_size);
	return 0;
}

uint64_t ass_owner_next(struct ass_owner *local,
	size_t *name_size, uint16_t *name, void *guid)
{
	struct ass_view view;
	struct ass_view_value value;

	if (!name_size || !name || !guid)
		return ASS_STATUS_INVALID_PARAMETER;
	const size_t size = name_bytes(name, *name_size);

	if (!size)
		return ASS_STATUS_INVALID_PARAMETER;
	uint64_t status = owner_read_view(local, &view);

	if (status)
		return status;
	if (size > UINT32_MAX)
		return ASS_STATUS_INVALID_PARAMETER;
	status = ass_view_get_next(&view, guid, name, *name ? size : 0, &value);
	if (status)
		return status;
	const bool fits = value.name_size <= *name_size;

	*name_size = value.name_size;
	if (!fits)
		return ASS_STATUS_BUFFER_TOO_SMALL;
	memcpy(name, value.name, value.name_size);
	memcpy(guid, value.vendor_guid, 16);
	return 0;
}

/* Plan the two ordinary language writes against successive private snapshots.
 * Publish both in a single FTW transaction, including when space is tight.
 */
uint64_t ass_owner_set_languages(struct ass_owner *local, const void *guid,
	bool iso, const void *data, size_t size, uint32_t attributes,
	const char *peer, size_t peer_length)
{
	const uint16_t *names[] = { u"Lang", u"PlatformLang" };
	const size_t lengths[] = { sizeof(u"Lang"), sizeof(u"PlatformLang") };
	struct ass_view view;
	uint64_t status = ass_owner_view(local, &view);

	if (status)
		return status;
	if (peer_length >= local->maximum_data_size)
		return ASS_STATUS_INVALID_PARAMETER;
	/* A language-code update may still need its previous volatile bank.
	 * Use the record buffer for the intermediate image and the inactive
	 * NV bank's entries to index it until the final image is ready.
	 */
	const enum local_buffer banks[] = { LOCAL_RECORD, inactive_bank(local, false) };
	uint8_t *candidate = local_buffer(local, banks[1]);
	struct ass_store_index staged = local->index;
	/* The peer may be a non-terminated slice of a supported language list. */
	memcpy(candidate, peer, peer_length);
	candidate[peer_length] = 0;
	for (size_t step = 0; step < ARRAY_SIZE(banks); step++) {
		const unsigned int which = step ? !iso : iso;
		struct ass_policy_request request = {
			.name = names[which], .name_size = lengths[which],
			.data = step ? data : candidate,
			.data_size = step ? size : peer_length + 1,
			.attributes = step ? attributes : 7,
		};
		struct ass_set set = {
			.request = &request, .index = &staged, .at_runtime = local->runtime,
			.existing = ass_store_find(&staged, guid, request.name,
				request.name_size),
		};
		struct ass_write_plan write;

		memcpy(request.vendor_guid, guid, sizeof(request.vendor_guid));
		if (ass_store_find(&local->volatile_index, guid,
		    request.name, request.name_size))
			return ASS_STATUS_WRITE_PROTECTED;
		status = ass_set_preflight(&set);
		if (status)
			return status;
		if (set.kind != ASS_SET_ORDINARY_WRITE)
			return ASS_STATUS_INVALID_PARAMETER;
		status = ass_write_candidate(&set, local->maximum_data_size,
			local_buffer(local, banks[step]), NULL,
			local->limits.maximum_store_size, &write);
		if (status)
			return status;
		if (write.action != ASS_WRITE_NOOP) {
			if (step)
				return publish_candidate(local, banks[1], NULL);
			staged = bank_index(local, banks[1]);
			if (ass_store_scan(&staged,
			    local_buffer(local, banks[0]),
			    local->limits.maximum_store_size, &local->limits) != CB_SUCCESS)
				return ASS_STATUS_DEVICE_ERROR;
		}
	}
	if (staged.store == local->index.store)
		return 0;
	memcpy(candidate, staged.store, staged.store_size);
	return publish_candidate(local, banks[1], NULL);
}

/* Publish what flash holds after a commit that may have become durable. */
static bool reload_store(struct ass_owner *local)
{
	uint8_t *active = local_buffer(local, LOCAL_NV_FIRST + local->active);
	uint8_t modes;
	if (ass_media_reload(local->flash))
		return false;
	memcpy(active, local->flash->media.store, local->limits.maximum_store_size);
	if (scan_bank(local, LOCAL_NV_FIRST + local->active, &local->index) != CB_SUCCESS ||
	    !ass_modes_read(&local->index, false, &modes))
		return false;
	/* After ReadyToBoot, only a pre-runtime PK transition changes SecureBoot. */
	if (local->runtime || (local->ready && !((modes ^ local->modes) & ASS_MODE_SETUP)))
		modes = (modes & ~ASS_MODE_SECURE_BOOT) |
			(local->modes & ASS_MODE_SECURE_BOOT);
	local->modes = modes;
	return true;
}

static uint64_t commit_candidate(struct ass_owner *local, enum local_buffer buffer,
	uint8_t modes, const struct ass_store_index *next,
	const struct ass_write_plan *append)
{
	if (buffer >= LOCAL_VOLATILE_FIRST) {
		local->volatile_active = buffer - LOCAL_VOLATILE_FIRST;
		local->volatile_index = *next;
		return 0;
	}

	uint64_t status = ass_media_commit(local->flash, next->store, next->store_size,
		append, append ? local_buffer(local, LOCAL_RECORD) : NULL);

	if (ass_status_error(status)) {
		if (CONFIG(SECURITY_FAIL_CLOSED) || !reload_store(local))
			local->failed = true;
		return status;
	}
	local->active = buffer - LOCAL_NV_FIRST;
	local->index = *next;
	local->modes = modes;
	return 0;
}

static uint64_t publish_candidate(struct ass_owner *local, enum local_buffer buffer,
	const struct ass_write_plan *append)
{
	struct ass_store_index next;
	const bool ram = buffer >= LOCAL_VOLATILE_FIRST;
	uint8_t modes = local->modes;

	if (scan_bank(local, buffer, &next) != CB_SUCCESS ||
	    (ram ? next.dirty_tail_offset || next.entry_count != next.record_count :
		!ass_modes_read(&next, local->ready || local->runtime,
			&modes))) {
		local->failed |= !ram;
		return ASS_STATUS_DEVICE_ERROR;
	}
	return commit_candidate(local, buffer, modes, &next, append);
}

static uint64_t authenticated_set(struct ass_owner *local,
	const struct ass_set *set)
{
	const struct ass_store_index *index = set->index;
	const struct ass_policy_request *request = set->request;
	const enum local_buffer bank = inactive_bank(local, false);
	uint8_t *scratch = local_buffer(local, LOCAL_RECORD);
	struct ass_store_index scan = bank_index(local, bank);
	struct ass_update update;
	uint64_t status;

	if (!ass_modes_read(index, true, &local->modes)) {
		local->failed = true;
		return ASS_STATUS_DEVICE_ERROR;
	}
	status = ass_authorize(local, index, request, &set->auth2,
		set->existing, set->trusted_physical_presence, set->post_auth_status,
		scratch, &update);
	if (status || !update.count)
		return status;
	status = ass_build_candidate(index, &update, local_buffer(local, bank),
		&local->limits, local->maximum_data_size, &scan);
	if (!status && !ass_modes_valid(index, &scan, local->modes, update.modes,
	    local->runtime))
		status = ASS_STATUS_DEVICE_ERROR;
	if (status) {
		local->failed |= status == ASS_STATUS_DEVICE_ERROR;
		return status;
	}

	/* Packing moves a replacement to the end. Keep the original bank if
	 * filtering left just the old record, including its timestamp.
	 */
	const struct ass_store_entry *old = set->existing;

	if ((request->attributes & ASS_ATTR_APPEND_WRITE) && set->auth2.payload.size && old &&
	    update.count == 1 && update.modes == local->modes && update.changes[0].span_count == 1) {
		const struct ass_store_entry *next = ass_store_find(&scan, request->vendor_guid,
			request->name, request->name_size);
		const size_t size = ass_entry_record_size(old);

		if (next && ass_entry_record_size(next) == size &&
		    !memcmp(index->store + old->record_offset, scan.store + next->record_offset,
			    size))
			return commit_candidate(local, LOCAL_NV_FIRST + local->active,
						local->modes, index, NULL);
	}
	return commit_candidate(local, bank, update.modes, &scan, NULL);
}

/* Replace a private diagnostic byte through FTW even if the NV log is full.
 * Only the firmware adapter supplies the identity. A retained authenticated
 * or differently shaped record must still pass normal variable authorization.
 */
uint64_t ass_owner_update_flag(struct ass_owner *local, const uint16_t *name,
	const void *guid, uint8_t value)
{
	struct ass_view view;
	uint64_t status = ass_owner_view(local, &view);

	if (status)
		return status;
	const struct ass_store_entry *entry = ass_store_find(
		&local->index, guid, name, name_bytes(name, local->limits.maximum_name_size));
	if (!entry || entry->attributes != ASS_ATTR_NV_BS_RT || entry->data_size != 1)
		return ass_owner_set(local, name, guid, ASS_ATTR_NV_BS_RT, 1, &value,
			false);
	if (local->index.store[entry->data_offset] == value)
		return 0;
	const enum local_buffer bank = inactive_bank(local, false);
	uint8_t *candidate = local_buffer(local, bank);

	memcpy(candidate, local->index.store, local->index.store_size);
	candidate[entry->data_offset] = value;
	return publish_candidate(local, bank, NULL);
}

static uint64_t recover_certdb(struct ass_owner *local, bool validate_only)
{
	const struct ass_store_index *index = &local->index;
	const struct ass_store_entry *entry =
		ass_store_find(index, ass_certdb_guid, ass_certdb_name,
			sizeof(ass_certdb_name));
	uint8_t *filtered = local_buffer(local, LOCAL_RECORD);
	const enum local_buffer bank = inactive_bank(local, false);
	uint8_t *candidate = local_buffer(local, bank);
	size_t size;

	if (!entry)
		return ASS_STATUS_SUCCESS;
	if (entry->attributes != ASS_CERTDB_ATTRIBUTES ||
	    !ass_bytes_are(ass_store_timestamp(index, entry), 16, 0) ||
	    ass_certdb_prune(index, ass_store_data(index, entry),
		entry->data_size, filtered, index->store_size, &size) !=
	    ASS_CERTDB_OK)
		return ASS_STATUS_VOLUME_CORRUPTED;
	if (validate_only || size == entry->data_size)
		return ASS_STATUS_SUCCESS;
	const struct ass_change replace = { .existing = entry };
	size_t offset = ass_pack_bank(index, &replace, 1, candidate);

	if (!offset || !append_record(candidate, index->store_size, &offset,
	    ass_certdb_guid, ass_certdb_name, sizeof(ass_certdb_name),
	    entry->attributes, filtered, size))
		return ASS_STATUS_DEVICE_ERROR;
	return publish_candidate(local, bank, NULL);
}

static uint64_t write_owner_variable(struct ass_owner *local,
	const uint16_t *name, const void *guid, uint32_t attributes,
	size_t data_size, const void *data, bool trusted_presence, bool firmware_option)
{
	struct ass_policy_request request = {
		.attributes = attributes,
		.name = name,
		.name_size = name_bytes(name, ASS_STORE_DEFAULT_MAX_NAME_SIZE),
		.data = data, .data_size = data_size,
	};
	struct ass_view view;
	uint64_t status;

	if (!local || !guid || request.name_size < 4 || (data_size && !data))
		return ASS_STATUS_INVALID_PARAMETER;
	if (trusted_presence && (local->ready || local->runtime))
		return ASS_STATUS_WRITE_PROTECTED;
	status = ass_owner_view(local, &view);
	if (status)
		return status;
	memcpy(request.vendor_guid, guid, sizeof(request.vendor_guid));

	const struct ass_store_entry *nv = ass_store_find(
		&local->index, request.vendor_guid, name, request.name_size);
	const struct ass_store_entry *ram = ass_store_find(
		&local->volatile_index, request.vendor_guid, name, request.name_size);
	const bool volatile_store = !(attributes & ASS_ATTR_NON_VOLATILE) &&
		(attributes || !nv);

	if (volatile_store && nv)
		return ASS_STATUS_INVALID_PARAMETER;
	if (!volatile_store && ram)
		return ASS_STATUS_WRITE_PROTECTED;
	if (volatile_store && local->runtime)
		return ram ? ASS_STATUS_WRITE_PROTECTED :
			ASS_STATUS_INVALID_PARAMETER;

	struct ass_set set = {
		.request = &request,
		.index = volatile_store ? &local->volatile_index : &local->index,
		.existing = volatile_store ? ram : nv,
		.at_runtime = local->runtime, .volatile_store = volatile_store,
		.firmware_option = firmware_option,
		.trusted_physical_presence = !volatile_store && trusted_presence,
		.allow_factory_defaults = volatile_store && !local->end_of_dxe && !local->ready,
	};
	status = ass_set_preflight(&set);
	if (status || set.kind == ASS_SET_NOOP)
		return status;
	if (set.kind == ASS_SET_AUTH2)
		return CONFIG(ASS_UEFI_VERIFIER) ? authenticated_set(local, &set) :
			ASS_STATUS_WRITE_PROTECTED;
	const enum local_buffer bank = inactive_bank(local, volatile_store);
	struct ass_write_plan write;

	status = ass_write_candidate(&set, local->maximum_data_size,
		local_buffer(local, bank), local_buffer(local, LOCAL_RECORD),
		local->limits.maximum_store_size, &write);
	if (status || write.action == ASS_WRITE_NOOP)
		return status;
	return publish_candidate(local, bank, write.step_count ? &write : NULL);
}

uint64_t ass_owner_set(struct ass_owner *local,
	const uint16_t *name, const void *guid, uint32_t attributes,
	size_t data_size, const void *data, bool trusted_presence)
{
	return write_owner_variable(local, name, guid, attributes, data_size, data,
		trusted_presence, false);
}

uint64_t ass_owner_set_option(struct ass_owner *local, const uint16_t *name,
	uint32_t attributes, uint32_t value)
{
	const uint32_t boot = ASS_ATTR_NON_VOLATILE |
		ASS_ATTR_BOOTSERVICE_ACCESS;

	if (attributes != boot && attributes != (boot | ASS_ATTR_RUNTIME_ACCESS))
		return ASS_STATUS_INVALID_PARAMETER;
	return write_owner_variable(local, name, &efi_coreboot_nv_data_guid, attributes,
		sizeof(value), &value, false, true);
}

uint64_t ass_owner_query(struct ass_owner *local,
	uint32_t attributes, uint64_t *maximum_storage, uint64_t *remaining_storage,
	uint64_t *maximum_variable)
{
	struct ass_view view;
	struct ass_query_result result;

	if (!maximum_storage || !remaining_storage || !maximum_variable)
		return ASS_STATUS_INVALID_PARAMETER;
	uint64_t status = owner_read_view(local, &view);

	if (status)
		return status;
	status = ass_view_query(&view, attributes, &result);
	if (!status) {
		*maximum_storage = result.maximum_storage;
		*remaining_storage = result.remaining_storage;
		*maximum_variable = MIN(result.maximum_variable, local->maximum_data_size);
	}
	return status;
}

uint64_t ass_owner_ready(struct ass_owner *local)
{
	struct ass_view view;
	uint64_t status;

	status = ass_owner_view(local, &view);
	if (ass_status_error(status)) {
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
		return ASS_STATUS_SUCCESS;
	}
	local->ready = true;
	/* Match EDK2's 32 KiB runtime headroom trigger, not a new variable-size cap.
	 * Runtime writes cannot reclaim obsolete records once the OS takes over.
	 */
	if (local->index.store_size - local->index.used_size >= OS_VARIABLE_RESERVE)
		return ASS_STATUS_SUCCESS;
	const enum local_buffer bank = inactive_bank(local, false);
	size_t used = ass_pack_bank(&local->index, NULL, 0, local_buffer(local, bank));

	if (!used || used > local->index.used_size) {
		if (CONFIG(SECURITY_FAIL_CLOSED))
			local->failed = true;
		return ASS_STATUS_DEVICE_ERROR;
	}
	return used == local->index.used_size ? 0 : publish_candidate(local, bank, NULL);
}

void ass_owner_enter_runtime(struct ass_owner *local)
{
	local->ready = true;
	local->runtime = true;
}
