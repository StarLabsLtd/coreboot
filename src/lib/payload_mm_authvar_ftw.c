/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_ftw.h>
#include <commonlib/bsd/helpers.h>
#include <commonlib/efi_store_migration.h>
#include <string.h>

#include "payload_mm_authvar_crc32.h"
#include "payload_mm_authvar_ranges.h"

#define FV_HEADER_MIN_SIZE 64U
#define FV_BLOCK_MAP_OFFSET 56U
#define FV_BLOCK_MAP_ENTRY_SIZE 8U
#define FV_SIGNATURE 0x4856465fU
#define FV_REVISION 2U
#define FV_SMMSTORE_ATTRIBUTES 0x00000e36U
#define VARIABLE_STORE_HEADER_SIZE 28U
#define VARIABLE_STORE_FORMATTED 0x5aU
#define VARIABLE_STORE_HEALTHY 0xfeU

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
const uint8_t payload_mm_authvar_ftw_working_block_guid[16] = {
	0x2b, 0x29, 0x58, 0x9e, 0x68, 0x7c, 0x7d, 0x49,
	0xa0, 0xce, 0x65, 0x00, 0xfd, 0x9f, 0x1b, 0x95,
};
const uint8_t payload_mm_authvar_ftw_coreboot_caller_guid[16] = {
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
	const struct payload_mm_authvar_fv_geometry *g)
{
	if (g->block_size != EFI_STORE_OLD_BLOCK || g->block_count < 4 || g->block_count % 2 ||
	    read_le16(active + 48) != PAYLOAD_MM_AUTHVAR_FV_HEADER_SIZE)
		return false;
	const uint32_t image_size = g->spare_offset + g->spare_size;
	const size_t journal = g->spare_size - EFI_STORE_NEW_BLOCK;
	struct efi_store_migration record;
	uint8_t header[PAYLOAD_MM_AUTHVAR_FV_PREFIX_SIZE];

	memcpy(&record, spare + journal, sizeof(record));
	if (record.state != 0xff || (record.store_size & image_size) != image_size ||
	    !authvar_bytes_are(record.reserved, sizeof(record.reserved), 0xff) ||
	    !authvar_bytes_are(spare + journal + sizeof(record), EFI_STORE_NEW_BLOCK - sizeof(record), 0xff) ||
	    !authvar_bytes_are(spare + g->variable_size, journal - g->variable_size, 0xff))
		return false;
	for (size_t i = 0; i < sizeof(record.magic); i++)
		if ((record.magic[i] & EFI_MIGRATION_MAGIC[i]) != EFI_MIGRATION_MAGIC[i])
			return false;

	/* The shipped writer stages data before writing the journal. Every
	 * programmed bit must belong to the exact conversion of the old FV.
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
	if (!memcmp(guid, payload_mm_authvar_ftw_coreboot_caller_guid,
		sizeof(payload_mm_authvar_ftw_coreboot_caller_guid)))
		return true;
	for (size_t i = 0; i < sizeof(ftw_caller_guids) /
	     sizeof(ftw_caller_guids[0]); i++) {
		if (!memcmp(guid, ftw_caller_guids[i], sizeof(ftw_caller_guids[i])))
			return true;
	}
	return false;
}

void authvar_ftw_workspace_header(uint8_t header[32], size_t workspace_size)
{
	memset(header, 0xff, 32);
	memcpy(header, payload_mm_authvar_ftw_working_block_guid, 16);
	write_le64(header + 24, workspace_size - 32);
	write_le32(header + 16, authvar_ftw_crc32(header, 32));
}


enum fv_header_status {
	FV_HEADER_INVALID,
	FV_HEADER_UNSUPPORTED,
	FV_HEADER_VALID,
};

static enum fv_header_status fv_status(const uint8_t *fv, size_t complete_size,
	const struct payload_mm_authvar_fv_geometry *geometry,
	uint32_t *header_size, uint32_t *store_size)
{
	uint16_t checksum = 0;
	size_t offset;
	uint64_t described_blocks = 0;

	/* Match EDK2's FVB format decision before checking ASS mount requirements. */
	const uint32_t header_limit = geometry->block_size < geometry->variable_size ?
		geometry->block_size : geometry->variable_size;
	if (header_limit < FV_HEADER_MIN_SIZE + FV_BLOCK_MAP_ENTRY_SIZE +
	    VARIABLE_STORE_HEADER_SIZE || memcmp(fv + 16, system_nv_data_fv_guid, 16) ||
	    read_le64(fv + 32) != complete_size || read_le32(fv + 40) != FV_SIGNATURE ||
	    fv[55] != FV_REVISION)
		return FV_HEADER_INVALID;
	const uint16_t length = read_le16(fv + 48);
	if (length < FV_HEADER_MIN_SIZE + FV_BLOCK_MAP_ENTRY_SIZE ||
	    (length & 1U) || length > header_limit - VARIABLE_STORE_HEADER_SIZE)
		return FV_HEADER_INVALID;
	for (size_t i = 0; i < length; i += 2U)
		checksum = (uint16_t)(checksum + read_le16(fv + i));
	if (checksum)
		return FV_HEADER_INVALID;

	const uint8_t *store = fv + length;
	const bool authenticated = !memcmp(store, authenticated_store_guid, 16);
	const uint32_t size = read_le32(store + 16U);
	if ((!authenticated && memcmp(store, variable_store_guid, 16)) ||
	    size != geometry->variable_size - length)
		return FV_HEADER_INVALID;

	if (!authenticated || read_le32(fv + 44) != FV_SMMSTORE_ATTRIBUTES ||
	    read_le16(fv + 52) || fv[54] || store[20] != VARIABLE_STORE_FORMATTED ||
	    store[21] != VARIABLE_STORE_HEALTHY || read_le16(store + 22) ||
	    read_le32(store + 24))
		return FV_HEADER_UNSUPPORTED;

	for (offset = FV_BLOCK_MAP_OFFSET; offset + FV_BLOCK_MAP_ENTRY_SIZE <= length;
	     offset += FV_BLOCK_MAP_ENTRY_SIZE) {
		const uint32_t count = read_le32(fv + offset);
		const uint32_t block = read_le32(fv + offset + 4U);

		if (!count && !block)
			break;
		if (!count || block != geometry->block_size ||
		    count > (UINT64_MAX - described_blocks) / block)
			return FV_HEADER_UNSUPPORTED;
		described_blocks += (uint64_t)count * block;
	}
	if (offset + FV_BLOCK_MAP_ENTRY_SIZE > length || described_blocks != complete_size)
		return FV_HEADER_UNSUPPORTED;

	*header_size = length;
	*store_size = size;
	return FV_HEADER_VALID;
}

/* A 4 KiB build can retain a store written with 64 KiB blocks. */
static bool has_other_fv(const uint8_t *region, size_t region_size, size_t block_size)
{
	struct payload_mm_authvar_fv_geometry legacy;
	uint32_t header_size, store_size;

	const size_t other = block_size == 4 * KiB ? 64 * KiB : 4 * KiB;

	if (!payload_mm_authvar_fv_geometry(&legacy, region_size, other))
		return false;

	return fv_status(region, region_size, &legacy, &header_size, &store_size) !=
		FV_HEADER_INVALID ||
		fv_status(region + legacy.spare_offset, region_size, &legacy,
			&header_size, &store_size) != FV_HEADER_INVALID;
}

static bool workspace_header_valid(const uint8_t *workspace, size_t size,
	uint8_t expected_state)
{
	uint8_t canonical[PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE];

	if (size < PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE ||
	    memcmp(workspace, payload_mm_authvar_ftw_working_block_guid,
		sizeof(payload_mm_authvar_ftw_working_block_guid)) ||
	    workspace[PAYLOAD_MM_AUTHVAR_FTW_WORK_STATE_OFFSET] != expected_state ||
	    !authvar_bytes_are(workspace + PAYLOAD_MM_AUTHVAR_FTW_WORK_STATE_OFFSET + 1U,
		3, PAYLOAD_MM_AUTHVAR_FTW_STATE_ERASED) ||
	    read_le64(workspace + 24) != size - PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE)
		return false;
	memcpy(canonical, workspace, sizeof(canonical));
	memset(canonical + 16, 0xff, 8);
	return read_le32(workspace + 16) == authvar_ftw_crc32(canonical, sizeof(canonical));
}

static bool workspace_uncommitted(const uint8_t *workspace, size_t size)
{
	uint8_t canonical[PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE];
	bool has_data = false;

	if (size < PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE)
		return false;
	authvar_ftw_workspace_header(canonical, size);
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
	const struct payload_mm_authvar_fv_geometry *geometry,
	uint32_t fv_header_size, uint32_t store_size)
{
	const uint8_t state = record[0];
	const int64_t relative = (int64_t)read_le64(record + 32);

	if ((state & 0xf8U) != 0xf8U || !authvar_bytes_are(record + 1, 7, 0xff) ||
	    !(state & 1U) || read_le64(record + 8) ||
	    read_le64(record + 16) != fv_header_size ||
	    read_le64(record + 24) != store_size ||
	    relative != -(int64_t)geometry->spare_offset)
		return false;
	return true;
}

static enum payload_mm_authvar_ftw_action classify_queue(const uint8_t *workspace,
	bool active_valid, bool spare_valid, bool restoring_workspace,
	const struct payload_mm_authvar_fv_geometry *geometry,
	uint32_t fv_header_size, uint32_t store_size, uint32_t *queue_offset,
	uint32_t *queue_entry_size,
	enum payload_mm_authvar_ftw_queue_disposition *queue_disposition)
{
	size_t offset = PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE;
	const size_t size = geometry->working_size;
	bool completed_history = false;

	while (offset < size) {
		const uint8_t *header = workspace + offset;
		uint64_t writes;
		uint64_t private_size;
		size_t entry_size;
		const uint8_t *record;
		uint8_t header_state;
		uint8_t record_state;

		if (authvar_bytes_are(header, size - offset, 0xff)) {
			if (!active_valid)
				return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
			*queue_offset = (uint32_t)offset;
			if (size - offset < PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE +
			    PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE) {
				return PAYLOAD_MM_AUTHVAR_FTW_RECLAIM_WORKSPACE;
			}
			if (!completed_history)
				*queue_disposition = PAYLOAD_MM_AUTHVAR_FTW_QUEUE_EMPTY;
			return PAYLOAD_MM_AUTHVAR_FTW_CLEAN;
		}
		if (header[0] == PAYLOAD_MM_AUTHVAR_FTW_STATE_ERASED) {
			*queue_offset = (uint32_t)offset;
			return active_valid ? PAYLOAD_MM_AUTHVAR_FTW_RECLAIM_WORKSPACE :
				PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		}
		if (size - offset < PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE)
			return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		header_state = header[0];
		/* As in EDK2, an interrupted header write may leave its fields
		 * incomplete. No data write starts before WritesAllocated, so reclaim.
		 */
		if (header_state == PAYLOAD_MM_AUTHVAR_FTW_HEADER_ALLOCATED &&
		    !restoring_workspace) {
			*queue_offset = (uint32_t)offset;
			return active_valid ? PAYLOAD_MM_AUTHVAR_FTW_RECLAIM_WORKSPACE :
				PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		}
		writes = read_le64(header + 24);
		private_size = read_le64(header + 32);
		if ((header_state != PAYLOAD_MM_AUTHVAR_FTW_HEADER_ALLOCATED &&
		     header_state != PAYLOAD_MM_AUTHVAR_FTW_HEADER_WRITES_ALLOCATED &&
		     header_state != PAYLOAD_MM_AUTHVAR_FTW_HEADER_ABORTED &&
		     header_state != PAYLOAD_MM_AUTHVAR_FTW_HEADER_COMPLETE) ||
		    !authvar_bytes_are(header + 1, 3, 0xff) ||
		    !caller_guid_valid(header + 4) ||
		    !authvar_bytes_are(header + 20, 4, 0xff) ||
		    !writes || writes > (size - offset) / PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE ||
		    private_size > size ||
		    writes > (SIZE_MAX - PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE) /
			(PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE + private_size))
			return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		entry_size = PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE +
			(size_t)writes * (PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE + (size_t)private_size);
		if (entry_size > size - offset)
			return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		for (uint64_t i = 0; i < writes; i++) {
			record = header + PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE +
				(size_t)i * (PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE + (size_t)private_size);
			if ((record[0] != PAYLOAD_MM_AUTHVAR_FTW_STATE_ERASED &&
			     record[0] != PAYLOAD_MM_AUTHVAR_FTW_RECORD_SPARE_COMPLETE &&
			     record[0] !=
				PAYLOAD_MM_AUTHVAR_FTW_RECORD_DESTINATION_COMPLETE) ||
			    !authvar_bytes_are(record + 1, 7, 0xff))
				return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		}
		if (header_state == PAYLOAD_MM_AUTHVAR_FTW_HEADER_ABORTED ||
		    header_state == PAYLOAD_MM_AUTHVAR_FTW_HEADER_COMPLETE) {
			if (private_size || writes != 1U)
				return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
			record = header + PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE;
			if (header_state == PAYLOAD_MM_AUTHVAR_FTW_HEADER_ABORTED) {
				if (!authvar_bytes_are(record, PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE, 0xff))
					return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
			} else if (record[0] == PAYLOAD_MM_AUTHVAR_FTW_STATE_ERASED) {
				if (!authvar_bytes_are(record + 1, 7, 0xff))
					return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
			} else if (record[0] !=
				   PAYLOAD_MM_AUTHVAR_FTW_RECORD_DESTINATION_COMPLETE ||
				   !record_bounds_valid(record, geometry, fv_header_size,
					store_size)) {
				return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
			}
			offset += entry_size;
			completed_history = true;
			continue;
		}
		if (writes != 1U || private_size)
			return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		record = header + PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE;
		if (header_state == PAYLOAD_MM_AUTHVAR_FTW_HEADER_ALLOCATED) {
			if (!authvar_bytes_are(record, PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE, 0xff))
				return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
			*queue_offset = (uint32_t)offset;
			*queue_entry_size = (uint32_t)entry_size;
			*queue_disposition = PAYLOAD_MM_AUTHVAR_FTW_QUEUE_ABORT_OLD;
			return active_valid ? PAYLOAD_MM_AUTHVAR_FTW_ABORT_OLD :
				PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		}
		if (record[0] == PAYLOAD_MM_AUTHVAR_FTW_STATE_ERASED) {
			*queue_offset = (uint32_t)offset;
			*queue_entry_size = (uint32_t)entry_size;
			*queue_disposition = PAYLOAD_MM_AUTHVAR_FTW_QUEUE_ABORT_OLD;
			return active_valid ? PAYLOAD_MM_AUTHVAR_FTW_ABORT_OLD :
				PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		}
		if (!record_bounds_valid(record, geometry, fv_header_size, store_size))
			return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		*queue_offset = (uint32_t)offset;
		*queue_entry_size = (uint32_t)entry_size;
		record_state = record[0];
		if (restoring_workspace) {
			*queue_disposition = PAYLOAD_MM_AUTHVAR_FTW_QUEUE_ABORT_OLD;
			return active_valid ? PAYLOAD_MM_AUTHVAR_FTW_ABORT_OLD :
				PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		}
		if (record_state == PAYLOAD_MM_AUTHVAR_FTW_RECORD_SPARE_COMPLETE)
			return spare_valid ? PAYLOAD_MM_AUTHVAR_FTW_REPLAY_SPARE :
				PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		if (record_state ==
		    PAYLOAD_MM_AUTHVAR_FTW_RECORD_DESTINATION_COMPLETE)
			return active_valid ? PAYLOAD_MM_AUTHVAR_FTW_COMPLETE_NEW :
				PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
	}
	if (active_valid) {
		*queue_offset = (uint32_t)offset;
		return PAYLOAD_MM_AUTHVAR_FTW_RECLAIM_WORKSPACE;
	}
	return PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
}

enum cb_err payload_mm_authvar_ftw_plan(const void *region, size_t region_size,
	size_t block_size, struct payload_mm_authvar_ftw_plan *plan)
{
	struct payload_mm_authvar_ftw_plan candidate = { 0 };
	const uint8_t *bytes = region;
	const uint8_t *working;
	const uint8_t *spare;
	uint32_t active_header_size = 0;
	uint32_t active_store_size = 0;
	uint32_t spare_header_size = 0;
	uint32_t spare_store_size = 0;
	uint32_t header_size;
	uint32_t store_size;
	bool active_valid;
	bool spare_valid;
	bool working_valid;
	bool staged_valid;

	if (plan)
		memset(plan, 0, sizeof(*plan));
	if (!region || !plan || !payload_mm_authvar_fv_geometry(&candidate.geometry,
		region_size, block_size))
		return CB_ERR;
	working = bytes + candidate.geometry.working_offset;
	spare = bytes + candidate.geometry.spare_offset;
	enum fv_header_status active_status = fv_status(bytes, region_size,
		&candidate.geometry, &active_header_size, &active_store_size);
	enum fv_header_status spare_status = fv_status(spare, region_size,
		&candidate.geometry, &spare_header_size, &spare_store_size);

	if (active_status == FV_HEADER_INVALID && spare_status == FV_HEADER_INVALID &&
	    !has_other_fv(bytes, region_size, block_size))
		return CB_EFI_FVH_INVALID;
	active_valid = active_status == FV_HEADER_VALID;
	spare_valid = spare_status == FV_HEADER_VALID;
	if (active_valid) {
		header_size = active_header_size;
		store_size = active_store_size;
	} else if (spare_valid) {
		header_size = spare_header_size;
		store_size = spare_store_size;
	} else {
		return CB_ERR;
	}
	if (active_valid && spare_valid &&
	    (active_header_size != spare_header_size ||
	     active_store_size != spare_store_size))
		return CB_ERR;
	candidate.fv_header_size = header_size;
	candidate.variable_store_size = store_size;
	working_valid = workspace_header_valid(working,
		candidate.geometry.working_size, PAYLOAD_MM_AUTHVAR_FTW_WORK_VALID);
	staged_valid = active_valid && workspace_header_valid(spare,
		candidate.geometry.working_size, PAYLOAD_MM_AUTHVAR_FTW_WORK_VALID);
	candidate.reinitializable = !working_valid && !staged_valid &&
		spare_status == FV_HEADER_INVALID;
	if (working_valid && staged_valid) {
		uint32_t old_queue_offset = 0;
		uint32_t old_queue_entry_size = 0;
		enum payload_mm_authvar_ftw_queue_disposition old_disposition =
			PAYLOAD_MM_AUTHVAR_FTW_QUEUE_NONE;
		const enum payload_mm_authvar_ftw_action old_action = classify_queue(
			working, active_valid, false, true, &candidate.geometry,
			header_size, store_size, &old_queue_offset,
			&old_queue_entry_size, &old_disposition);
		const enum payload_mm_authvar_ftw_action staged_action = classify_queue(
			spare, true, false, true, &candidate.geometry, header_size, store_size,
			&candidate.queue_offset, &candidate.queue_entry_size,
			&candidate.queue_disposition);

		const bool staged_empty = staged_action == PAYLOAD_MM_AUTHVAR_FTW_CLEAN &&
			candidate.queue_disposition == PAYLOAD_MM_AUTHVAR_FTW_QUEUE_EMPTY;
		const bool staged_abort = staged_action == PAYLOAD_MM_AUTHVAR_FTW_ABORT_OLD &&
			candidate.queue_disposition == PAYLOAD_MM_AUTHVAR_FTW_QUEUE_ABORT_OLD;

		/*
		 * Erase can restore the old valid marker while damaging its
		 * queue. Trust an empty committed spare in that case.
		 */
		if ((!staged_empty && !staged_abort) ||
		    (old_action == PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED &&
		     (!staged_empty || !authvar_bytes_are(spare + candidate.geometry.working_size,
			candidate.geometry.spare_size - candidate.geometry.working_size, 0xffU)))) {
			candidate.action = PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		} else if (!memcmp(working, spare, candidate.geometry.working_size) &&
			   candidate.queue_disposition == PAYLOAD_MM_AUTHVAR_FTW_QUEUE_EMPTY) {
			candidate.action = PAYLOAD_MM_AUTHVAR_FTW_DISCARD_UNCOMMITTED;
			candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_SPARE;
			candidate.queue_disposition = PAYLOAD_MM_AUTHVAR_FTW_QUEUE_NONE;
		} else {
			candidate.action = PAYLOAD_MM_AUTHVAR_FTW_RESTORE_WORKSPACE;
			candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_SPARE;
		}
	} else if (working_valid) {
		bool spare_tail_erased;
		bool spare_fv_erased_subset;

		candidate.action = classify_queue(working, active_valid, spare_valid, false,
			&candidate.geometry, header_size, store_size,
			&candidate.queue_offset, &candidate.queue_entry_size,
			&candidate.queue_disposition);
		candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_WORKING;
		spare_tail_erased = authvar_bytes_are(spare + candidate.geometry.variable_size,
			candidate.geometry.spare_size - candidate.geometry.variable_size,
			0xffU);
		spare_fv_erased_subset = memcmp(bytes, spare,
			candidate.geometry.variable_size) &&
			workspace_erased_subset(bytes, spare,
				candidate.geometry.variable_size) && spare_tail_erased;
		if ((candidate.action == PAYLOAD_MM_AUTHVAR_FTW_CLEAN ||
		     candidate.action == PAYLOAD_MM_AUTHVAR_FTW_RECLAIM_WORKSPACE) &&
		    !authvar_bytes_are(spare, candidate.geometry.spare_size, 0xffU)) {
			if ((spare_valid && spare_tail_erased &&
			     !memcmp(bytes, spare, candidate.geometry.variable_size)) ||
			    spare_fv_erased_subset ||
			    (active_valid && candidate.action == PAYLOAD_MM_AUTHVAR_FTW_CLEAN &&
			     uncommitted_migration(bytes, spare, &candidate.geometry))) {
				candidate.action = PAYLOAD_MM_AUTHVAR_FTW_CLEANUP_SPARE;
				candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_SPARE;
				candidate.queue_offset = 0;
				candidate.queue_entry_size = 0;
				candidate.queue_disposition =
					PAYLOAD_MM_AUTHVAR_FTW_QUEUE_NONE;
			} else if ((workspace_uncommitted(spare,
				    candidate.geometry.working_size) &&
			     authvar_bytes_are(spare + candidate.geometry.working_size,
				candidate.geometry.spare_size -
					candidate.geometry.working_size, 0xffU)) ||
			    (workspace_erased_subset(working, spare,
				candidate.geometry.working_size) &&
			     authvar_bytes_are(spare + candidate.geometry.working_size,
				candidate.geometry.spare_size -
					candidate.geometry.working_size, 0xffU))) {
				candidate.action = PAYLOAD_MM_AUTHVAR_FTW_DISCARD_UNCOMMITTED;
				candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_SPARE;
				candidate.queue_disposition = PAYLOAD_MM_AUTHVAR_FTW_QUEUE_NONE;
			} else {
				candidate.action = PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
			}
		}
	} else if (staged_valid) {
		const enum payload_mm_authvar_ftw_action staged_action = classify_queue(
			spare, true, false, true, &candidate.geometry, header_size, store_size,
			&candidate.queue_offset, &candidate.queue_entry_size,
			&candidate.queue_disposition);

		if ((staged_action == PAYLOAD_MM_AUTHVAR_FTW_CLEAN &&
		     candidate.queue_disposition == PAYLOAD_MM_AUTHVAR_FTW_QUEUE_EMPTY) ||
		    (staged_action == PAYLOAD_MM_AUTHVAR_FTW_ABORT_OLD &&
		     candidate.queue_disposition == PAYLOAD_MM_AUTHVAR_FTW_QUEUE_ABORT_OLD)) {
			candidate.action = PAYLOAD_MM_AUTHVAR_FTW_RESTORE_WORKSPACE;
			candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_SPARE;
		} else {
			candidate.action = PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
		}
	} else if (active_valid &&
		   authvar_bytes_are(working, candidate.geometry.working_size, 0xff) &&
		   authvar_bytes_are(spare, candidate.geometry.spare_size, 0xff) &&
		   /* Only a store with no records is being provisioned. */
		   authvar_bytes_are(bytes + header_size + VARIABLE_STORE_HEADER_SIZE,
			store_size - VARIABLE_STORE_HEADER_SIZE, 0xff)) {
		candidate.action = PAYLOAD_MM_AUTHVAR_FTW_INITIALIZE_WORKSPACE;
		candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_WORKING;
	} else if (active_valid && workspace_uncommitted(working,
		   candidate.geometry.working_size) &&
		   authvar_bytes_are(spare, candidate.geometry.spare_size, 0xff)) {
		candidate.action = PAYLOAD_MM_AUTHVAR_FTW_DISCARD_UNCOMMITTED;
		candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_WORKING;
	} else if (active_valid &&
		   authvar_bytes_are(working, candidate.geometry.working_size, 0xff) &&
		   workspace_uncommitted(spare, candidate.geometry.working_size) &&
		   authvar_bytes_are(spare + candidate.geometry.working_size,
			candidate.geometry.spare_size - candidate.geometry.working_size,
			0xffU)) {
		candidate.action = PAYLOAD_MM_AUTHVAR_FTW_DISCARD_UNCOMMITTED;
		candidate.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_SPARE;
	} else {
		candidate.action = PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED;
	}
	if (candidate.action == PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED) {
		if (active_valid)
			*plan = candidate;
		return CB_ERR;
	}
	*plan = candidate;
	return CB_SUCCESS;
}
