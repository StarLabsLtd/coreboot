/* SPDX-License-Identifier: GPL-2.0-only */

#include <string.h>

#include "ass_verify.h"
#include "ass_service.h"
#include "ass_store.h"
#include "ass_owner.h"
#include "wire.h"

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

	if (replaced && old_state == ASS_STATE_ADDED)
		add_state(plan, replaced, old_state, transition);
	plan->steps[plan->step_count++] = (struct ass_write_step) {
		.kind = ASS_WRITE_RECORD,
		.offset = at,
		.size = plan->record_size,
		.expected_state = ASS_STATE_ERASED,
		.new_state = ASS_STATE_ERASED,
	};
	add_state(plan, at, ASS_STATE_ERASED,
		ASS_STATE_HEADER_VALID_ONLY);
	add_state(plan, at, ASS_STATE_HEADER_VALID_ONLY,
		ASS_STATE_ADDED);
	if (replaced)
		add_state(plan, replaced, old_state == ASS_STATE_ADDED ?
			transition : old_state,
			old_state & ASS_STATE_IN_DELETED_TRANSITION &
			ASS_STATE_DELETED);
}

uint64_t ass_write_candidate(const struct ass_set *set, uint32_t maximum_data_size,
	uint8_t *candidate, uint8_t *record, size_t maximum_store_size,
	struct ass_write_plan *plan)
{
	const struct ass_store_index *index = set->index;
	const struct ass_policy_request *request = set->request;
	const struct ass_store_entry *old = set->existing;
	const bool ram = set->volatile_store;
	const bool deleting = set->kind == ASS_SET_ORDINARY_DELETE;
	const bool append = request->attributes & ASS_ATTR_APPEND_WRITE;
	const uint32_t stale = ram ? 0 : ass_find_stale(index, old, NULL);
	struct ass_change change = { .existing = old };

	*plan = (struct ass_write_plan) { 0 };
	if (stale == UINT32_MAX)
		return ASS_STATUS_INVALID_PARAMETER;
	if (deleting && !ram && (old->attributes & ASS_ATTR_HARDWARE_ERROR))
		return ASS_STATUS_UNSUPPORTED;

	if (!deleting) {
		const void *previous = ass_store_data(index, old);
		const size_t prefix = append && old ? old->data_size : 0;
		const uint64_t invalid_size = ram ? ASS_STATUS_OUT_OF_RESOURCES :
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
		if (!ass_variable_fits_readback(request->name_size, total))
			return ASS_STATUS_INVALID_PARAMETER;
		if (!old && index->entry_count == index->entry_capacity)
			return ASS_STATUS_OUT_OF_RESOURCES;
		change.record = (struct ass_record_descriptor) {
			.name = request->name, .name_size = request->name_size,
			.attributes =
				request->attributes & ~ASS_ATTR_APPEND_WRITE,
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
	const bool fast = !stale && (!old || old_state == ASS_STATE_ADDED);

	memcpy(candidate, index->store, index->store_size);
	if (stale)
		ass_find_stale(index, old, candidate);
	if (deleting) {
		plan->action = ASS_WRITE_DELETE;
		candidate[offset + 2] = old_state & ASS_STATE_DELETED;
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
