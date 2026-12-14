/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Check a SetVariable request against the stored variable, then build the
 * store that results from it.
 */

#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/helpers.h>
#include <console/console.h>
#include <drivers/efi/efivars.h>
#include <string.h>

#include "ass_owner.h"
#include "ass_store.h"
#include "ass_verify.h"

#define NV EFI_VARIABLE_NON_VOLATILE
#define BS EFI_VARIABLE_BOOTSERVICE_ACCESS
#define RT EFI_VARIABLE_RUNTIME_ACCESS
#define AUTH EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS
#define TIME_AUTH EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS

/* Monotonic count, UEFI GUID certificate header, and RSA2048/SHA256 block. */
#define COUNTER_AUTH_SIZE 560U

/* Check the name and attributes of a request, before its data is looked at. */
static uint32_t check_name_and_attributes(const struct ass_set *set)
{
	const struct ass_policy_request *request = set->request;
	const uint32_t attr = request->attributes;
	const bool timed = attr & TIME_AUTH;
	const size_t name_size = request->name_size;
	const void *name = request->name;

	if ((set->volatile_store && !ass_store_index_valid(set->index)) ||
	    name_size < 4 || name_size > ASS_STORE_DEFAULT_MAX_NAME_SIZE ||
	    !ass_name_valid(name, name_size) ||
	    !ass_range_valid(request->data, request->data_size) ||
	    attr & ~(ASS_ATTR_SUPPORTED | AUTH) ||
	    (set->volatile_store && (attr & NV)))
		return ASS_STATUS_INVALID_PARAMETER;
	if ((attr & (BS | RT)) == RT || (attr & ASS_ATTR_SUPPORTED) == NV)
		return attr & AUTH ? ASS_STATUS_UNSUPPORTED :
			ASS_STATUS_INVALID_PARAMETER;
	if ((attr & AUTH) && timed)
		return ASS_STATUS_UNSUPPORTED;
	if (attr & EFI_VARIABLE_HARDWARE_ERROR_RECORD)
		return ASS_STATUS_INVALID_PARAMETER;
	/* Signed variables are kept only in the non-volatile store. */
	if (timed && set->volatile_store)
		return ASS_STATUS_UNSUPPORTED;
	/* Refuse what this build cannot check. */
	if (timed && (!CONFIG(ASS_UEFI_VERIFIER) || (!CONFIG(ASS_CHECK_SB_OBJECTS) &&
	    ass_route_key_target(request->vendor_guid, name, name_size) !=
	    ASS_TARGET_PRIVATE))) {
		printk(BIOS_WARNING, "ASS: signed write refused: no verifier in this build\n");
		return ASS_STATUS_WRITE_PROTECTED;
	}
	return ASS_STATUS_SUCCESS;
}

/* A write may not change the attributes or the protection of the stored variable. */
static uint32_t check_against_existing(const struct ass_set *set)
{
	const struct ass_store_entry *existing = set->existing;
	const uint32_t attr = set->request->attributes;

	if (!existing)
		return ASS_STATUS_SUCCESS;
	if (set->at_runtime && !set->firmware_option && !(existing->attributes & RT))
		return ASS_STATUS_WRITE_PROTECTED;
	if (attr && (attr & ~EFI_VARIABLE_APPEND_WRITE) != existing->attributes)
		return ASS_STATUS_INVALID_PARAMETER;
	if (!(attr & (AUTH | TIME_AUTH)) && (existing->attributes & (AUTH | TIME_AUTH)))
		return ASS_STATUS_WRITE_PROTECTED;
	return ASS_STATUS_SUCCESS;
}

uint32_t ass_set_preflight(struct ass_set *set)
{
	const struct ass_policy_request *request = set->request;
	const uint32_t attr = request->attributes;
	const bool timed = attr & TIME_AUTH;
	const bool append = attr & EFI_VARIABLE_APPEND_WRITE;
	const size_t name_size = request->name_size;
	const void *name = request->name;
	size_t payload_size = request->data_size;

	uint32_t status = check_name_and_attributes(set);

	if (status)
		return status;
	if (attr & AUTH) {
		if (payload_size != COUNTER_AUTH_SIZE)
			return ASS_STATUS_UNSUPPORTED;
		payload_size = 0;
	} else if (timed) {
		if (ass_auth2_parse(request->data, payload_size, &set->auth2) !=
		    ASS_FORMAT_OK)
			return ASS_STATUS_SECURITY_VIOLATION;
		payload_size = set->auth2.payload.size;
	}
	const bool enable = ass_mode_key_matches(request->vendor_guid, name,
		name_size, ASS_MODE_KEY_SECURE_BOOT_ENABLE);
	const bool controlled = enable || ass_mode_key_matches(
		request->vendor_guid, name, name_size, ASS_MODE_KEY_CUSTOM_MODE);

	/* VarCheck exempts deletions from the fixed mode preference shape. */
	if (controlled && attr && (payload_size || append) &&
	    (attr != (NV | BS) || payload_size != 1))
		return ASS_STATUS_INVALID_PARAMETER;
	/* The strict reader rejects a stored preference above one. */
	if (CONFIG(SECURITY_FAIL_CLOSED) && enable && attr && payload_size &&
	    *(const uint8_t *)request->data > 1)
		return ASS_STATUS_INVALID_PARAMETER;

	const struct ass_store_entry *existing = set->existing;

	status = check_against_existing(set);
	if (status)
		return status;
	if (controlled && !set->trusted_physical_presence)
		return ASS_STATUS_SECURITY_VIOLATION;
	if (attr & AUTH)
		return ASS_STATUS_UNSUPPORTED;
	if (timed && !ass_auth2_metadata_valid(&set->auth2))
		return ASS_STATUS_SECURITY_VIOLATION;

	const bool permit_defaults = !timed && set->allow_factory_defaults &&
		set->volatile_store && !set->at_runtime && (!attr || attr == (BS | RT));

	if (!controlled && ass_bundle_key_reserved(request->vendor_guid,
	    name, name_size, permit_defaults))
		return ASS_STATUS_WRITE_PROTECTED;

	const bool has_access = attr & (BS | RT);

	if (timed) {
		/* Authenticated requests must verify before reporting absence. */
		set->kind = ASS_SET_AUTH2;
	} else {
		if (ass_route_key_target(request->vendor_guid, name,
							name_size) !=
		    ASS_TARGET_PRIVATE)
			return ASS_STATUS_INVALID_PARAMETER;
		if (append && !payload_size) {
			set->kind = ASS_SET_NOOP;
			return 0;
		}
		if (!has_access || !payload_size) {
			set->kind = ASS_SET_ORDINARY_DELETE;
			return existing ? 0 : ASS_STATUS_NOT_FOUND;
		}
		set->kind = ASS_SET_ORDINARY_WRITE;
	}

	status = 0;
	if (!has_access)
		status = ASS_STATUS_NOT_FOUND;
	else if (set->at_runtime && !set->firmware_option && (attr & (NV | RT)) != (NV | RT))
		status = ASS_STATUS_INVALID_PARAMETER;
	else if (!set->volatile_store && !(attr & NV))
		status = ASS_STATUS_UNSUPPORTED;
	if (timed) {
		set->post_auth_status = status;
		return 0;
	}
	return status;
}

static uint32_t ass_record_size(size_t name_size, size_t data_size)
{
	size_t length;

	return efi_variable_record_bounds(ASS_RECORD_HEADER_SIZE,
		name_size, data_size, &length) && length <= UINT32_MAX ? length : 0;
}

/* Append one record in its added state. Only time-authenticated records carry time. */
bool ass_emit_record(uint8_t *candidate, size_t capacity, size_t *used,
	const struct ass_change *change)
{
	const struct ass_record_descriptor *desc = &change->record;
	uint8_t *bytes = candidate + *used;
	size_t data_size = 0;

	if (!change->span_count || change->span_count > ARRAY_SIZE(change->spans) ||
	    desc->name_size < 4 || !ass_name_valid(desc->name, desc->name_size) ||
	    desc->attributes & (~ASS_ATTR_SUPPORTED | EFI_VARIABLE_APPEND_WRITE) ||
	    !(desc->attributes & EFI_VARIABLE_BOOTSERVICE_ACCESS) ||
	    (!(desc->attributes & EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS) &&
	     !ass_bytes_are(desc->timestamp, 16, 0)))
		return false;
	for (size_t i = 0; i < change->span_count; i++)
		if (!change->spans[i].size ||
		    __builtin_add_overflow(data_size, change->spans[i].size, &data_size))
			return false;
	const uint32_t size = ass_record_size(desc->name_size, data_size);

	if (!size || size > capacity - *used)
		return false;
	efi_record_format_header(bytes, true, desc->attributes, desc->name_size,
		data_size, desc->vendor_guid, desc->timestamp);
	memcpy(bytes + ASS_RECORD_HEADER_SIZE, desc->name, desc->name_size);
	size_t at = ASS_RECORD_HEADER_SIZE + desc->name_size;

	for (size_t i = 0; i < change->span_count; i++) {
		memcpy(bytes + at, change->spans[i].data, change->spans[i].size);
		at += change->spans[i].size;
	}
	memset(bytes + at, 0xff, size - at);
	bytes[2] = VAR_ADDED;
	*used += size;
	return true;
}

size_t ass_pack_bank(const struct ass_store_index *source,
	const struct ass_change *changes, size_t count, uint8_t *candidate)
{
	size_t used = ASS_STORE_HEADER_SIZE;
	const uint8_t states[] = {
		VAR_ADDED,
		ASS_STATE_ADDED_IN_DELETED_TRANSITION,
	};

	memcpy(candidate, source->store, used);
	/* Keep physical order within each pass and promote surviving transitions last.
	 * Every record in a RAM bank is already in the added state.
	 */
	for (size_t pass = 0; pass < ARRAY_SIZE(states); pass++) {
		for (size_t i = 0; i < source->entry_count; i++) {
			const struct ass_store_entry *entry =
				&source->entries[i];
			bool replaced = false;

			for (size_t j = 0; j < count; j++)
				replaced |= changes[j].existing == entry;
			if (replaced || source->store[entry->record_offset + 2] != states[pass])
				continue;
			const size_t size = ass_entry_record_size(entry);

			memcpy(candidate + used, source->store + entry->record_offset, size);
			candidate[used + 2] = VAR_ADDED;
			used += size;
		}
	}
	for (size_t i = 0; i < count; i++)
		if (changes[i].span_count &&
		    !ass_emit_record(candidate, source->store_size, &used, &changes[i]))
			return 0;
	memset(candidate + used, 0xff, source->store_size - used);
	return used;
}

uint32_t ass_build_candidate(const struct ass_store_index *source,
	const struct ass_update *update, uint8_t *candidate,
	const struct ass_store_limits *limits, uint32_t maximum_data_size,
	struct ass_store_index *next)
{
	size_t count = source->entry_count;

	for (size_t i = 0; i < update->count; i++) {
		const struct ass_change *change = &update->changes[i];
		const struct ass_store_entry *old = change->existing;
		size_t data_size = 0;

		if (old)
			count--;
		if (!change->span_count)
			continue;
		for (size_t j = 0; j < change->span_count; j++)
			if (__builtin_add_overflow(data_size, change->spans[j].size,
			    &data_size))
				return ASS_STATUS_OUT_OF_RESOURCES;
		if (data_size > maximum_data_size && (!old || data_size > old->data_size))
			return ASS_STATUS_OUT_OF_RESOURCES;
		const uint32_t length = ass_record_size(change->record.name_size, data_size);

		if (!data_size || (old && old->attributes != change->record.attributes))
			return ASS_STATUS_DEVICE_ERROR;
		/* A signed request can name a record that does not fit in the store. */
		if (change->record.name_size > limits->maximum_name_size || !length ||
		    length > limits->maximum_store_size - ASS_STORE_HEADER_SIZE)
			return ASS_STATUS_OUT_OF_RESOURCES;
		/* An empty or duplicate append can refresh a retained value's timestamp. */
		const bool retains_data = old && change->span_count == 1 &&
			change->spans[0].data == ass_store_data(source, old) &&
			data_size == old->data_size;

		if (!retains_data && (change->record.name_size > ASS_MAX_VARIABLE ||
		    data_size > ASS_MAX_VARIABLE - change->record.name_size))
			return ASS_STATUS_INVALID_PARAMETER;
		count++;
	}

	if (count > limits->maximum_records)
		return ASS_STATUS_OUT_OF_RESOURCES;
	const size_t used =
		ass_pack_bank(source, update->changes, update->count, candidate);

	if (!used)
		return ASS_STATUS_OUT_OF_RESOURCES;
	if (ass_store_scan(next, candidate, source->store_size,
					  limits) != CB_SUCCESS ||
	    next->dirty_tail_offset || next->used_size != used ||
	    next->entry_count != count || next->record_count != count)
		return ASS_STATUS_DEVICE_ERROR;
	return 0;
}

static void add_state(struct ass_write_plan *plan, uint32_t offset,
	uint8_t from, uint8_t to)
{
	plan->steps[plan->step_count++] = (struct ass_write_step) {
		.kind = ASS_WRITE_STATE,
		.offset = offset + 2,
		.size = 1,
		.expected_state = from,
		.new_state = to,
	};
}

static void append_steps(struct ass_write_plan *plan,
	uint32_t replaced, uint8_t old_state)
{
	_Static_assert(ASS_WRITE_MAX_STEPS >= 5, "Insufficient write steps");
	const uint32_t at = plan->record_offset;
	const uint8_t transition = ASS_STATE_ADDED_IN_DELETED_TRANSITION;

	if (replaced && old_state == VAR_ADDED)
		add_state(plan, replaced, old_state, transition);
	plan->steps[plan->step_count++] = (struct ass_write_step) {
		.kind = ASS_WRITE_RECORD,
		.offset = at,
		.size = plan->record_size,
		.expected_state = ASS_STATE_ERASED,
		.new_state = ASS_STATE_ERASED,
	};
	add_state(plan, at, ASS_STATE_ERASED,
		VAR_HEADER_VALID_ONLY);
	add_state(plan, at, VAR_HEADER_VALID_ONLY,
		VAR_ADDED);
	if (replaced)
		add_state(plan, replaced, old_state == VAR_ADDED ?
			transition : old_state,
			old_state & VAR_IN_DELETED_TRANSITION &
			VAR_DELETED);
}

uint32_t ass_write_candidate(const struct ass_set *set, uint32_t maximum_data_size,
	uint8_t *candidate, uint8_t *record, size_t maximum_store_size,
	struct ass_write_plan *plan)
{
	const struct ass_store_index *index = set->index;
	const struct ass_policy_request *request = set->request;
	const struct ass_store_entry *old = set->existing;
	const bool ram = set->volatile_store;
	const bool deleting = set->kind == ASS_SET_ORDINARY_DELETE;
	const bool append = request->attributes & EFI_VARIABLE_APPEND_WRITE;
	const uint32_t stale = ram ? 0 : ass_find_stale(index, old, NULL);
	struct ass_change change = { .existing = old };

	*plan = (struct ass_write_plan) { 0 };
	if (stale == UINT32_MAX)
		return ASS_STATUS_INVALID_PARAMETER;
	if (deleting && !ram && (old->attributes & EFI_VARIABLE_HARDWARE_ERROR_RECORD))
		return ASS_STATUS_UNSUPPORTED;

	if (!deleting) {
		const void *previous = ass_store_data(index, old);
		const size_t prefix = append && old ? old->data_size : 0;
		const uint32_t invalid_size = ram ? ASS_STATUS_OUT_OF_RESOURCES :
			ASS_STATUS_INVALID_PARAMETER;

		if (request->data_size > maximum_data_size ||
		    prefix > maximum_data_size - request->data_size)
			return invalid_size;
		const size_t total = prefix + request->data_size;
		const uint32_t length = ass_record_size(request->name_size, total);

		if (!length ||
		    length > maximum_store_size - ASS_STORE_HEADER_SIZE)
			return invalid_size;
		if (!ram && old && !append && old->data_size == total &&
		    !memcmp(previous, request->data, total))
			return 0;
		if (request->name_size > ASS_MAX_VARIABLE ||
		    total > ASS_MAX_VARIABLE - request->name_size)
			return ASS_STATUS_INVALID_PARAMETER;
		if (!old && index->entry_count == index->entry_capacity)
			return ASS_STATUS_OUT_OF_RESOURCES;
		change.record = (struct ass_record_descriptor) {
			.name = request->name, .name_size = request->name_size,
			.attributes =
				request->attributes & ~EFI_VARIABLE_APPEND_WRITE,
		};
		memcpy(change.record.vendor_guid, request->vendor_guid, 16);
		if (prefix)
			change.spans[change.span_count++] =
				(struct ass_span) { previous, prefix };
		change.spans[change.span_count++] = (struct ass_span) {
			request->data, request->data_size,
		};
		plan->record_size = length;
	}

	if (ram || (!deleting && (plan->record_size > index->store_size - index->used_size ||
	    index->record_count >= index->maximum_records))) {
		if ((!ram && set->at_runtime) ||
		    !ass_pack_bank(index, &change, 1, candidate))
			return ASS_STATUS_OUT_OF_RESOURCES;
		plan->action = ASS_WRITE_RECLAIM;
		return 0;
	}

	const uint32_t offset = old ? old->record_offset : 0;
	const uint8_t old_state = old ? index->store[offset + 2] : 0;
	/* Only clean updates can program the log directly. */
	const bool fast = !stale && (!old || old_state == VAR_ADDED);

	memcpy(candidate, index->store, index->store_size);
	if (stale)
		ass_find_stale(index, old, candidate);
	if (deleting) {
		plan->action = ASS_WRITE_DELETE;
		candidate[offset + 2] = old_state & VAR_DELETED;
		if (fast)
			add_state(plan, offset, old_state,
				ASS_STATE_ADDED_DELETED);
		return 0;
	}

	size_t used = index->used_size;

	if (!ass_emit_record(candidate, index->store_size, &used, &change))
		return ASS_STATUS_INVALID_PARAMETER;
	if (old)
		candidate[offset + 2] = ASS_STATE_TRANSITION_DELETED;
	plan->action = ASS_WRITE_TAIL_APPEND;
	plan->record_offset = index->used_size;
	if (fast && record) {
		memcpy(record, candidate + plan->record_offset, plan->record_size);
		record[2] = ASS_STATE_ERASED;
		append_steps(plan, offset, old_state);
	}
	return 0;
}
