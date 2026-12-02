/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_candidate.h>
#include <boot/payload_mm_authvar_service.h>
#include <string.h>

#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_set_preflight.h"

static void add_state(struct payload_mm_authvar_write_plan *plan, uint32_t offset,
	uint8_t from, uint8_t to)
{
	plan->steps[plan->step_count++] = (struct payload_mm_authvar_write_step) {
		.kind = PAYLOAD_MM_AUTHVAR_WRITE_STATE,
		.offset = offset + 2,
		.size = 1,
		.expected_state = from,
		.new_state = to,
	};
}

void authvar_append_steps(struct payload_mm_authvar_write_plan *plan,
	uint32_t replaced, uint8_t old_state)
{
	_Static_assert(PAYLOAD_MM_AUTHVAR_WRITE_MAX_STEPS >= 5, "Insufficient write steps");
	const uint32_t at = plan->record_offset;
	const uint8_t transition = PAYLOAD_MM_AUTHVAR_STATE_ADDED_IN_DELETED_TRANSITION;

	if (replaced && old_state == PAYLOAD_MM_AUTHVAR_STATE_ADDED)
		add_state(plan, replaced, old_state, transition);
	plan->steps[plan->step_count++] = (struct payload_mm_authvar_write_step) {
		.kind = PAYLOAD_MM_AUTHVAR_WRITE_RECORD,
		.offset = at,
		.size = plan->record_size,
		.expected_state = PAYLOAD_MM_AUTHVAR_STATE_ERASED,
		.new_state = PAYLOAD_MM_AUTHVAR_STATE_ERASED,
	};
	add_state(plan, at, PAYLOAD_MM_AUTHVAR_STATE_ERASED,
		PAYLOAD_MM_AUTHVAR_STATE_HEADER_VALID_ONLY);
	add_state(plan, at, PAYLOAD_MM_AUTHVAR_STATE_HEADER_VALID_ONLY,
		PAYLOAD_MM_AUTHVAR_STATE_ADDED);
	if (replaced)
		add_state(plan, replaced, old_state == PAYLOAD_MM_AUTHVAR_STATE_ADDED ?
			transition : old_state,
			old_state & PAYLOAD_MM_AUTHVAR_STATE_IN_DELETED_TRANSITION &
			PAYLOAD_MM_AUTHVAR_STATE_DELETED);
}

uint64_t authvar_write_candidate(const struct authvar_set *set, uint32_t maximum_data_size,
	uint8_t *candidate, uint8_t *record, size_t maximum_store_size,
	struct payload_mm_authvar_write_plan *plan)
{
	const struct payload_mm_authvar_store_index *index = set->index;
	const struct payload_mm_authvar_policy_request *request = set->request;
	const struct payload_mm_authvar_store_entry *old = set->existing;
	const bool ram = set->volatile_store;
	const bool deleting = set->kind == PAYLOAD_MM_AUTHVAR_SET_ORDINARY_DELETE;
	const bool append = request->attributes & PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE;
	const uint32_t transition = ram ? 0 : authvar_find_transition(index, old);
	struct authvar_change change = { .existing = old };

	*plan = (struct payload_mm_authvar_write_plan) { 0 };
	if (transition == UINT32_MAX)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (deleting && !ram && (old->attributes & PAYLOAD_MM_AUTHVAR_ATTR_HARDWARE_ERROR))
		return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;

	if (!deleting) {
		const void *previous = payload_mm_authvar_store_data(index, old);
		const size_t prefix = append && old ? old->data_size : 0;
		const uint64_t invalid_size = ram ? PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES :
			PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;

		if (request->data_size > maximum_data_size ||
		    prefix > maximum_data_size - request->data_size)
			return invalid_size;
		const size_t total = prefix + request->data_size;
		const uint32_t length = authvar_record_size(request->name_size, total);

		if (!length ||
		    length > maximum_store_size - PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE)
			return invalid_size;
		if (!ram && old && !append && old->data_size == total &&
		    !memcmp(previous, request->data, total))
			return 0;
		if (!old && index->entry_count == index->entry_capacity)
			return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
		change.record = (struct payload_mm_authvar_record_descriptor) {
			.name = request->name, .name_size = request->name_size,
			.attributes =
				request->attributes & ~PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE,
		};
		memcpy(change.record.vendor_guid, request->vendor_guid, 16);
		if (prefix)
			change.spans[change.span_count++] =
				(struct payload_mm_authvar_record_span) { previous, prefix };
		change.spans[change.span_count++] = (struct payload_mm_authvar_record_span) {
			request->data, request->data_size,
		};
		plan->record_size = length;
	}

	if (ram || (!deleting && (plan->record_size > index->store_size - index->used_size ||
	    index->record_count >= index->maximum_records))) {
		if ((!ram && set->at_runtime) ||
		    !authvar_pack_bank(index, &change, 1, candidate))
			return PAYLOAD_MM_AUTHVAR_STATUS_OUT_OF_RESOURCES;
		plan->action = PAYLOAD_MM_AUTHVAR_WRITE_RECLAIM;
		return 0;
	}

	const uint32_t offset = old ? old->record_offset : 0;
	const uint8_t old_state = old ? index->store[offset + 2] : 0;
	/* Only clean updates can program the log directly. */
	const bool fast = !transition && (!old || old_state == PAYLOAD_MM_AUTHVAR_STATE_ADDED);

	memcpy(candidate, index->store, index->store_size);
	if (transition)
		candidate[transition + 2] = PAYLOAD_MM_AUTHVAR_STATE_TRANSITION_DELETED;
	if (deleting) {
		plan->action = PAYLOAD_MM_AUTHVAR_WRITE_DELETE;
		candidate[offset + 2] = old_state & PAYLOAD_MM_AUTHVAR_STATE_DELETED;
		if (fast)
			add_state(plan, offset, old_state,
				PAYLOAD_MM_AUTHVAR_STATE_ADDED_DELETED);
		return 0;
	}

	size_t used = index->used_size;

	if (!authvar_emit_record(candidate, index->store_size, &used, &change))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (old)
		candidate[offset + 2] = PAYLOAD_MM_AUTHVAR_STATE_TRANSITION_DELETED;
	plan->action = PAYLOAD_MM_AUTHVAR_WRITE_TAIL_APPEND;
	plan->record_offset = index->used_size;
	if (fast && record) {
		memcpy(record, candidate + plan->record_offset, plan->record_size);
		record[2] = PAYLOAD_MM_AUTHVAR_STATE_ERASED;
		authvar_append_steps(plan, offset, old_state);
	}
	return 0;
}
