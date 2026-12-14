/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Read EDK2's fault-tolerant write state and plan the recovery of the store.
 * This file only decides. media.c carries the plan out.
 */

#include <commonlib/bsd/helpers.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <smmstore.h>
#include <string.h>
#include <Pi/PiFirmwareVolume.h>
#include <Guid/VariableFormat.h>

#include "ass_media.h"

/* The attributes EDK2 and coreboot give the SMMSTORE firmware volume. */
#define FV_SMMSTORE_ATTRIBUTES (EFI_FVB2_READ_ENABLED_CAP | EFI_FVB2_READ_STATUS | \
	EFI_FVB2_WRITE_ENABLED_CAP | EFI_FVB2_WRITE_STATUS | EFI_FVB2_STICKY_WRITE | \
	EFI_FVB2_MEMORY_MAPPED | EFI_FVB2_ERASE_POLARITY)

static const uint8_t system_nv_data_fv_guid[16] = {
	0x8d, 0x2b, 0xf1, 0xff, 0x96, 0x76, 0x8b, 0x4c,
	0xa9, 0x85, 0x27, 0x47, 0x07, 0x5b, 0x4f, 0x50,
};
static const uint8_t authenticated_store_guid[16] = {
	0x78, 0x2c, 0xf3, 0xaa, 0x7b, 0x94, 0x9a, 0x43,
	0xa1, 0x80, 0x2e, 0x14, 0x4e, 0xc3, 0x77, 0x92,
};
static const uint8_t variable_store_guid[16] = {
	0x16, 0x36, 0xcf, 0xdd, 0x75, 0x32, 0x64, 0x41,
	0x98, 0xb6, 0xfe, 0x85, 0x70, 0x7f, 0xfe, 0x7d,
};
const uint8_t ass_ftw_coreboot_caller_guid[16] = {
	0xf3, 0x2e, 0xa5, 0xc4, 0x27, 0x4e, 0xe2, 0x47,
	0x95, 0x0b, 0xfd, 0xaa, 0xb5, 0x21, 0xb8, 0x95,
};
static const uint8_t ftw_caller_guids[][16] = {
	{
		0x76, 0xea, 0x5c, 0xfe, 0x72, 0x4f, 0xe8, 0x49,
		0x98, 0x6f, 0x2c, 0xd8, 0x99, 0xdf, 0xfe, 0x5d,
	},
	{
		0x48, 0xb2, 0x0c, 0x47, 0xac, 0xe8, 0x3c, 0x47,
		0xbb, 0x4f, 0x81, 0x06, 0x9a, 0x1f, 0xe6, 0xfd,
	},
	{
		0xec, 0xe4, 0xad, 0x3a, 0xcc, 0x63, 0x48, 0x4a,
		0xa9, 0x28, 0x5a, 0x37, 0x4d, 0xd4, 0x63, 0xeb,
	},
};

/* Only a clean, authoritative legacy primary may discard a staging copy. */
static bool uncommitted_migration(const uint8_t *active, const uint8_t *spare,
	const struct efi_fv_geometry *g)
{
	if (g->block_size != EFI_STORE_OLD_BLOCK || g->block_count < 4 || g->block_count % 2 ||
	    read_le16(active + 48) != EFI_FV_HEADER_SIZE)
		return false;
	const uint32_t image_size = g->spare_offset + g->spare_size;
	const size_t journal = g->spare_size - EFI_STORE_NEW_BLOCK;
	struct efi_store_migration record;
	uint8_t header[EFI_FV_PREFIX_SIZE];

	memcpy(&record, spare + journal, sizeof(record));
	if (record.state != 0xff || (record.store_size & image_size) != image_size ||
	    !ass_bytes_are(record.reserved, sizeof(record.reserved), 0xff) ||
	    !ass_bytes_are(spare + journal + sizeof(record),
			       EFI_STORE_NEW_BLOCK - sizeof(record), 0xff) ||
	    !ass_bytes_are(spare + g->variable_size, journal - g->variable_size, 0xff))
		return false;
	for (size_t i = 0; i < sizeof(record.magic); i++)
		if ((record.magic[i] & EFI_MIGRATION_MAGIC[i]) != EFI_MIGRATION_MAGIC[i])
			return false;

	/* A conversion to 4 KiB blocks stages data before writing the journal.
	 * Every programmed bit must belong to the exact conversion of the old FV.
	 * This comparison also recognizes a torn erase of this staging copy.
	 */
	memcpy(header, active, sizeof(header));
	efi_store_migration_resize_header(header, image_size);
	for (size_t i = 0; i < g->variable_size; i++) {
		const uint8_t expected = i < sizeof(header) ? header[i] : active[i];

		if ((spare[i] & expected) != expected)
			return false;
	}
	return true;
}

static bool caller_guid_valid(const uint8_t *guid)
{
	if (!memcmp(guid, ass_ftw_coreboot_caller_guid,
		sizeof(ass_ftw_coreboot_caller_guid)))
		return true;
	for (size_t i = 0; i < ARRAY_SIZE(ftw_caller_guids); i++) {
		if (!memcmp(guid, ftw_caller_guids[i], sizeof(ftw_caller_guids[i])))
			return true;
	}
	return false;
}

enum fv_header_status {
	FV_HEADER_INVALID,
	FV_HEADER_UNSUPPORTED,
	FV_HEADER_VALID,
};

/*
 * Check the firmware volume header and the variable store header after it.
 * INVALID means there is no store here. UNSUPPORTED means there is one that
 * ASS cannot use, which must not be mistaken for an empty region.
 */
static enum fv_header_status fv_status(const uint8_t *image, size_t complete_size,
	const struct efi_fv_geometry *geometry,
	uint32_t *header_size, uint32_t *store_size)
{
	const uint32_t header_limit = MIN(geometry->block_size, geometry->variable_size);
	EFI_FIRMWARE_VOLUME_HEADER fv;
	EFI_FV_BLOCK_MAP_ENTRY map;
	VARIABLE_STORE_HEADER store;
	uint64_t described_blocks = 0;
	uint16_t checksum = 0;
	size_t offset;

	/* Match EDK2's FVB format decision before checking ASS mount requirements. */
	if (header_limit < sizeof(fv) + sizeof(map) + sizeof(store))
		return FV_HEADER_INVALID;
	memcpy(&fv, image, sizeof(fv));
	if (memcmp(&fv.FileSystemGuid, system_nv_data_fv_guid, sizeof(fv.FileSystemGuid)) ||
	    fv.FvLength != complete_size || fv.Signature != EFI_FVH_SIGNATURE ||
	    fv.Revision != EFI_FVH_REVISION)
		return FV_HEADER_INVALID;
	const uint16_t length = fv.HeaderLength;

	if (length < sizeof(fv) + sizeof(map) || (length & 1) ||
	    length > header_limit - sizeof(store))
		return FV_HEADER_INVALID;
	for (size_t i = 0; i < length; i += 2)
		checksum = (uint16_t)(checksum + read_le16(image + i));
	if (checksum)
		return FV_HEADER_INVALID;

	memcpy(&store, image + length, sizeof(store));
	if ((memcmp(&store.Signature, authenticated_store_guid, sizeof(store.Signature)) &&
	     memcmp(&store.Signature, variable_store_guid, sizeof(store.Signature))) ||
	    store.Size != geometry->variable_size - length)
		return FV_HEADER_INVALID;

	if (fv.Attributes != FV_SMMSTORE_ATTRIBUTES || fv.ExtHeaderOffset || fv.Reserved[0] ||
	    !efi_auth_store_valid(image + length))
		return FV_HEADER_UNSUPPORTED;

	/* The block map must describe the whole region in blocks of the expected size. */
	for (offset = offsetof(EFI_FIRMWARE_VOLUME_HEADER, BlockMap);
	     offset + sizeof(map) <= length; offset += sizeof(map)) {
		memcpy(&map, image + offset, sizeof(map));
		if (!map.NumBlocks && !map.Length)
			break;
		if (!map.NumBlocks || map.Length != geometry->block_size ||
		    map.NumBlocks > (UINT64_MAX - described_blocks) / map.Length)
			return FV_HEADER_UNSUPPORTED;
		described_blocks += (uint64_t)map.NumBlocks * map.Length;
	}
	if (offset + sizeof(map) > length || described_blocks != complete_size)
		return FV_HEADER_UNSUPPORTED;

	*header_size = length;
	*store_size = store.Size;
	return FV_HEADER_VALID;
}

/* A 4 KiB build can retain a store written with 64 KiB blocks. */
static bool has_other_fv(const uint8_t *region, size_t region_size, size_t block_size)
{
	struct efi_fv_geometry legacy;
	uint32_t header_size, store_size;

	const size_t other = block_size == 4 * KiB ? 64 * KiB : 4 * KiB;

	if (!efi_fv_geometry(&legacy, region_size, other))
		return false;

	return fv_status(region, region_size, &legacy, &header_size, &store_size) !=
		FV_HEADER_INVALID ||
		fv_status(region + legacy.spare_offset, region_size, &legacy,
			&header_size, &store_size) != FV_HEADER_INVALID;
}

static bool workspace_header_valid(const uint8_t *workspace, size_t size)
{
	uint8_t canonical[EFI_FTW_WORK_HEADER_SIZE];

	if (size < sizeof(canonical))
		return false;
	efi_ftw_workspace_header(canonical, size);
	canonical[EFI_FTW_WORK_STATE_OFFSET] = EFI_FTW_WORK_VALID;
	return !memcmp(workspace, canonical, sizeof(canonical));
}

static bool workspace_uncommitted(const uint8_t *workspace, size_t size)
{
	uint8_t canonical[EFI_FTW_WORK_HEADER_SIZE];
	bool has_data = false;

	if (size < EFI_FTW_WORK_HEADER_SIZE)
		return false;
	efi_ftw_workspace_header(canonical, size);
	for (size_t i = 0; i < size; i++) {
		const uint8_t expected = i < sizeof(canonical) ? canonical[i] : 0xffU;

		if (workspace[i] == 0xffU)
			continue;
		if ((workspace[i] & expected) != expected)
			return false;
		has_data = true;
	}
	return has_data;
}

static bool workspace_erased_subset(const uint8_t *authoritative,
	const uint8_t *candidate, size_t size)
{
	bool has_data = false;

	for (size_t i = 0; i < size; i++) {
		if (candidate[i] == 0xffU)
			continue;
		if ((candidate[i] & authoritative[i]) != authoritative[i])
			return false;
		has_data = true;
	}
	return has_data;
}

static bool record_bounds_valid(const uint8_t *record,
	const struct efi_fv_geometry *geometry,
	uint32_t fv_header_size, uint32_t store_size)
{
	const uint8_t state = record[0];
	const int64_t relative = (int64_t)read_le64(record + 32);

	if ((state & 0xf8U) != 0xf8U || !ass_bytes_are(record + 1, 7, 0xff) ||
	    !(state & 1U) || read_le64(record + 8) ||
	    read_le64(record + 16) != fv_header_size ||
	    read_le64(record + 24) != store_size ||
	    relative != -(int64_t)geometry->spare_offset)
		return false;
	return true;
}

/*
 * Return the size of the queue entry at header, or 0 if its header or one of
 * its records holds something EDK2's fault tolerant write driver never writes.
 */
static size_t queue_entry_size(const uint8_t *header, size_t remaining, size_t workspace_size)
{
	const uint8_t state = header[0];
	const uint64_t writes = read_le64(header + 24);
	const uint64_t private_size = read_le64(header + 32);

	if ((state != ASS_FTW_HEADER_ALLOCATED && state != ASS_FTW_HEADER_WRITES_ALLOCATED &&
	     state != ASS_FTW_HEADER_ABORTED && state != ASS_FTW_HEADER_COMPLETE) ||
	    !ass_bytes_are(header + 1, 3, 0xff) || !caller_guid_valid(header + 4) ||
	    !ass_bytes_are(header + 20, 4, 0xff) || !writes ||
	    writes > remaining / ASS_FTW_WRITE_RECORD_SIZE || private_size > workspace_size ||
	    writes > (SIZE_MAX - ASS_FTW_WRITE_HEADER_SIZE) /
		(ASS_FTW_WRITE_RECORD_SIZE + private_size))
		return 0;
	const size_t record_size = ASS_FTW_WRITE_RECORD_SIZE + (size_t)private_size;
	const size_t entry_size = ASS_FTW_WRITE_HEADER_SIZE + (size_t)writes * record_size;

	if (entry_size > remaining)
		return 0;
	for (uint64_t i = 0; i < writes; i++) {
		const uint8_t *record = header + ASS_FTW_WRITE_HEADER_SIZE +
			(size_t)i * record_size;

		if ((record[0] != ASS_FTW_STATE_ERASED &&
		     record[0] != ASS_FTW_RECORD_SPARE_COMPLETE &&
		     record[0] != ASS_FTW_RECORD_DESTINATION_COMPLETE) ||
		    !ass_bytes_are(record + 1, 7, 0xff))
			return 0;
	}
	return entry_size;
}

/* ASS queues one write of the whole store per entry, with no private data. */
static bool single_write(const uint8_t *header)
{
	return read_le64(header + 24) == 1 && !read_le64(header + 32);
}

/* Check an entry that was aborted or completed, which recovery steps over. */
static bool finished_entry_valid(const uint8_t *header, const struct ass_ftw_plan *plan)
{
	const uint8_t *record = header + ASS_FTW_WRITE_HEADER_SIZE;

	if (!single_write(header))
		return false;
	if (header[0] == ASS_FTW_HEADER_ABORTED)
		return ass_bytes_are(record, ASS_FTW_WRITE_RECORD_SIZE, 0xff);
	/* A completed header may sit over a record whose own state was never written. */
	if (record[0] == ASS_FTW_STATE_ERASED)
		return true;
	return record[0] == ASS_FTW_RECORD_DESTINATION_COMPLETE &&
		record_bounds_valid(record, &plan->geometry, plan->fv_header_size,
			plan->variable_store_size);
}

/* Decide what to do with the one entry that was neither aborted nor completed. */
static enum ass_ftw_action classify_pending(const uint8_t *header, uint32_t offset,
	struct ass_ftw_plan *plan, bool active_valid, bool spare_valid, bool restoring)
{
	const uint8_t *record = header + ASS_FTW_WRITE_HEADER_SIZE;
	const enum ass_ftw_action abort_old = active_valid ? ASS_FTW_ABORT_OLD :
		ASS_FTW_FAIL_CLOSED;

	if (!single_write(header))
		return ASS_FTW_FAIL_CLOSED;
	/* Nothing was copied to the spare yet, so the store is still the old one. */
	if (header[0] == ASS_FTW_HEADER_ALLOCATED || record[0] == ASS_FTW_STATE_ERASED) {
		if (header[0] == ASS_FTW_HEADER_ALLOCATED &&
		    !ass_bytes_are(record, ASS_FTW_WRITE_RECORD_SIZE, 0xff))
			return ASS_FTW_FAIL_CLOSED;
		plan->queue_offset = offset;
		plan->queue_disposition = ASS_FTW_QUEUE_ABORT_OLD;
		return abort_old;
	}
	if (!record_bounds_valid(record, &plan->geometry, plan->fv_header_size,
	    plan->variable_store_size))
		return ASS_FTW_FAIL_CLOSED;
	plan->queue_offset = offset;
	if (restoring) {
		plan->queue_disposition = ASS_FTW_QUEUE_ABORT_OLD;
		return abort_old;
	}
	/* The spare holds the new store: copy it again. */
	if (record[0] == ASS_FTW_RECORD_SPARE_COMPLETE)
		return spare_valid ? ASS_FTW_REPLAY_SPARE : ASS_FTW_FAIL_CLOSED;
	/* The new store is in place: only the entry is left to close. */
	if (record[0] == ASS_FTW_RECORD_DESTINATION_COMPLETE)
		return active_valid ? ASS_FTW_COMPLETE_NEW : ASS_FTW_FAIL_CLOSED;
	return ASS_FTW_FAIL_CLOSED;
}

/*
 * Walk the write queue of a workspace and return what recovery must do. The
 * queue offset and disposition go into the plan, whose geometry and sizes the
 * caller has filled in. 'restoring' means the workspace is being put back from
 * the spare, where no entry can have started to copy the store.
 */
static enum ass_ftw_action classify_queue(const uint8_t *workspace, struct ass_ftw_plan *plan,
	bool active_valid, bool spare_valid, bool restoring)
{
	const enum ass_ftw_action reclaim = active_valid ? ASS_FTW_RECLAIM_WORKSPACE :
		ASS_FTW_FAIL_CLOSED;
	const size_t size = plan->geometry.working_size;
	size_t offset = EFI_FTW_WORK_HEADER_SIZE;
	bool completed_history = false;

	while (offset < size) {
		const uint8_t *header = workspace + offset;

		/* The rest of the queue is free. */
		if (ass_bytes_are(header, size - offset, 0xff)) {
			if (!active_valid)
				return ASS_FTW_FAIL_CLOSED;
			plan->queue_offset = offset;
			if (size - offset <
			    ASS_FTW_WRITE_HEADER_SIZE + ASS_FTW_WRITE_RECORD_SIZE)
				return ASS_FTW_RECLAIM_WORKSPACE;
			if (!completed_history)
				plan->queue_disposition = ASS_FTW_QUEUE_EMPTY;
			return ASS_FTW_CLEAN;
		}
		/* Data after a header that was never allocated is a torn write. */
		if (header[0] == ASS_FTW_STATE_ERASED) {
			plan->queue_offset = offset;
			return reclaim;
		}
		if (size - offset < ASS_FTW_WRITE_HEADER_SIZE)
			return ASS_FTW_FAIL_CLOSED;
		/*
		 * As in EDK2, an interrupted header write may leave its fields
		 * incomplete. No data write starts before WritesAllocated, so reclaim.
		 */
		if (header[0] == ASS_FTW_HEADER_ALLOCATED && !restoring) {
			plan->queue_offset = offset;
			return reclaim;
		}
		const size_t entry_size = queue_entry_size(header, size - offset, size);

		if (!entry_size)
			return ASS_FTW_FAIL_CLOSED;
		if (header[0] != ASS_FTW_HEADER_ABORTED && header[0] != ASS_FTW_HEADER_COMPLETE)
			return classify_pending(header, offset, plan, active_valid, spare_valid,
				restoring);
		if (!finished_entry_valid(header, plan))
			return ASS_FTW_FAIL_CLOSED;
		offset += entry_size;
		completed_history = true;
	}
	/* The queue is full of finished entries. */
	if (active_valid)
		plan->queue_offset = offset;
	return reclaim;
}

/* True if the spare block holds nothing after its first 'used' bytes. */
static bool spare_tail_erased(const uint8_t *spare, const struct efi_fv_geometry *g,
	size_t used)
{
	return ass_bytes_are(spare + used, g->spare_size - used, 0xff);
}

/* Classify the workspace copy in the spare and say whether it can replace the working one. */
static bool staged_workspace_usable(const uint8_t *spare, struct ass_ftw_plan *plan)
{
	const enum ass_ftw_action action = classify_queue(spare, plan, true, false, true);

	return (action == ASS_FTW_CLEAN &&
		plan->queue_disposition == ASS_FTW_QUEUE_EMPTY) ||
	       (action == ASS_FTW_ABORT_OLD &&
		plan->queue_disposition == ASS_FTW_QUEUE_ABORT_OLD);
}

/* Both the working block and the spare hold a valid workspace header. */
static void plan_two_workspaces(struct ass_ftw_plan *plan, const uint8_t *working,
	const uint8_t *spare)
{
	const struct efi_fv_geometry *g = &plan->geometry;
	struct ass_ftw_plan old = *plan;
	const enum ass_ftw_action old_action = classify_queue(working, &old, true, false, true);
	const bool usable = staged_workspace_usable(spare, plan);
	const bool empty = usable && plan->queue_disposition == ASS_FTW_QUEUE_EMPTY;

	/*
	 * Erase can restore the old valid marker while damaging its queue.
	 * Trust an empty committed spare in that case.
	 */
	if (!usable || (old_action == ASS_FTW_FAIL_CLOSED &&
	    (!empty || !spare_tail_erased(spare, g, g->working_size)))) {
		plan->action = ASS_FTW_FAIL_CLOSED;
		return;
	}
	plan->workspace = ASS_FTW_WORKSPACE_SPARE;
	if (empty && !memcmp(working, spare, g->working_size)) {
		plan->action = ASS_FTW_DISCARD_UNCOMMITTED;
		plan->queue_disposition = ASS_FTW_QUEUE_NONE;
	} else {
		plan->action = ASS_FTW_RESTORE_WORKSPACE;
	}
}

/* Only the working block holds a valid workspace header: the normal case. */
static void plan_working_workspace(struct ass_ftw_plan *plan, const uint8_t *store,
	bool active_valid, bool spare_valid)
{
	const struct efi_fv_geometry *g = &plan->geometry;
	const uint8_t *working = store + g->working_offset;
	const uint8_t *spare = store + g->spare_offset;

	plan->action = classify_queue(working, plan, active_valid, spare_valid, false);
	plan->workspace = ASS_FTW_WORKSPACE_WORKING;
	if ((plan->action != ASS_FTW_CLEAN && plan->action != ASS_FTW_RECLAIM_WORKSPACE) ||
	    ass_bytes_are(spare, g->spare_size, 0xff))
		return;

	/* The queue is settled, but something was left in the spare. */
	bool spare_copy = false;

	if (spare_tail_erased(spare, g, g->variable_size))
		spare_copy = !memcmp(store, spare, g->variable_size) ? spare_valid :
			workspace_erased_subset(store, spare, g->variable_size);
	if (spare_copy || (active_valid && plan->action == ASS_FTW_CLEAN &&
	    uncommitted_migration(store, spare, g))) {
		plan->action = ASS_FTW_CLEANUP_SPARE;
		plan->queue_offset = 0;
	} else if (spare_tail_erased(spare, g, g->working_size) &&
		   (workspace_uncommitted(spare, g->working_size) ||
		    workspace_erased_subset(working, spare, g->working_size))) {
		plan->action = ASS_FTW_DISCARD_UNCOMMITTED;
	} else {
		plan->action = ASS_FTW_FAIL_CLOSED;
		return;
	}
	plan->workspace = ASS_FTW_WORKSPACE_SPARE;
	plan->queue_disposition = ASS_FTW_QUEUE_NONE;
}

/* Neither block holds a valid workspace header. */
static void plan_no_workspace(struct ass_ftw_plan *plan, const uint8_t *store,
	bool active_valid)
{
	const struct efi_fv_geometry *g = &plan->geometry;
	const uint8_t *working = store + g->working_offset;
	const uint8_t *spare = store + g->spare_offset;
	const bool working_erased = ass_bytes_are(working, g->working_size, 0xff);
	const bool spare_erased = ass_bytes_are(spare, g->spare_size, 0xff);

	plan->action = ASS_FTW_FAIL_CLOSED;
	if (!active_valid)
		return;
	if (working_erased && spare_erased) {
		/* Only a store with no records is being provisioned. */
		if (ass_bytes_are(store + plan->fv_header_size + sizeof(VARIABLE_STORE_HEADER),
		    plan->variable_store_size - sizeof(VARIABLE_STORE_HEADER), 0xff)) {
			plan->action = ASS_FTW_INITIALIZE_WORKSPACE;
			plan->workspace = ASS_FTW_WORKSPACE_WORKING;
		}
	} else if (spare_erased && workspace_uncommitted(working, g->working_size)) {
		plan->action = ASS_FTW_DISCARD_UNCOMMITTED;
		plan->workspace = ASS_FTW_WORKSPACE_WORKING;
	} else if (working_erased && workspace_uncommitted(spare, g->working_size) &&
		   spare_tail_erased(spare, g, g->working_size)) {
		plan->action = ASS_FTW_DISCARD_UNCOMMITTED;
		plan->workspace = ASS_FTW_WORKSPACE_SPARE;
	}
}

enum cb_err ass_ftw_plan(const void *region, size_t region_size,
	size_t block_size, struct ass_ftw_plan *plan)
{
	struct ass_ftw_plan candidate = { 0 };
	const struct efi_fv_geometry *g = &candidate.geometry;
	const uint8_t *store = region;
	uint32_t active_header_size = 0, active_store_size = 0;
	uint32_t spare_header_size = 0, spare_store_size = 0;

	if (plan)
		memset(plan, 0, sizeof(*plan));
	if (!region || !plan || !efi_fv_geometry(&candidate.geometry, region_size, block_size))
		return CB_ERR;
	const uint8_t *working = store + g->working_offset;
	const uint8_t *spare = store + g->spare_offset;
	const enum fv_header_status active_status = fv_status(store, region_size, g,
		&active_header_size, &active_store_size);
	const enum fv_header_status spare_status = fv_status(spare, region_size, g,
		&spare_header_size, &spare_store_size);
	const bool active_valid = active_status == FV_HEADER_VALID;
	const bool spare_valid = spare_status == FV_HEADER_VALID;

	if (active_status == FV_HEADER_INVALID && spare_status == FV_HEADER_INVALID &&
	    !has_other_fv(store, region_size, block_size))
		return CB_EFI_FVH_INVALID;
	if (!active_valid && !spare_valid)
		return CB_ERR;
	/* A store copy in the spare must describe the same store as the primary. */
	if (active_valid && spare_valid && (active_header_size != spare_header_size ||
	    active_store_size != spare_store_size))
		return CB_ERR;
	candidate.fv_header_size = active_valid ? active_header_size : spare_header_size;
	candidate.variable_store_size = active_valid ? active_store_size : spare_store_size;

	const bool working_valid = workspace_header_valid(working, g->working_size);
	/* While the workspace is rewritten, the spare holds its copy, not a store. */
	const bool staged_valid = active_valid &&
		workspace_header_valid(spare, g->working_size);

	candidate.reinitializable = !working_valid && !staged_valid &&
		spare_status == FV_HEADER_INVALID;
	if (working_valid && staged_valid) {
		plan_two_workspaces(&candidate, working, spare);
	} else if (working_valid) {
		plan_working_workspace(&candidate, store, active_valid, spare_valid);
	} else if (staged_valid) {
		candidate.action = staged_workspace_usable(spare, &candidate) ?
			ASS_FTW_RESTORE_WORKSPACE : ASS_FTW_FAIL_CLOSED;
		if (candidate.action == ASS_FTW_RESTORE_WORKSPACE)
			candidate.workspace = ASS_FTW_WORKSPACE_SPARE;
	} else {
		plan_no_workspace(&candidate, store, active_valid);
	}
	/* A refused plan still reports the geometry of a valid primary store. */
	if (candidate.action != ASS_FTW_FAIL_CLOSED || active_valid)
		*plan = candidate;
	return candidate.action == ASS_FTW_FAIL_CLOSED ? CB_ERR : CB_SUCCESS;
}

bool ass_store_settled(const struct region_device *rdev)
{
	struct ass_ftw_plan plan;
	size_t block_size;

	if (efi_fv_store_block_size(rdev, SMM_BLOCK_SIZE, &block_size) != CB_SUCCESS)
		return false;

	const void *image = rdev_mmap_full(rdev);

	if (!image)
		return false;
	const bool clean = ass_ftw_plan(image, region_device_sz(rdev), block_size, &plan) ==
		CB_SUCCESS && plan.action == ASS_FTW_CLEAN;

	rdev_munmap(rdev, (void *)image);
	return clean;
}
