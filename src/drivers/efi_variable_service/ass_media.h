/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_MEDIA_H
#define ASS_MEDIA_H

#include <drivers/efi/efivars.h>
#include <commonlib/region.h>
#include <stddef.h>
#include <stdint.h>
#include <types.h>

#include "ass_store.h"

/* Reflected CRC-32 used for the UEFI FTW workspace header. */
static inline uint32_t ass_ftw_crc32(const uint8_t *data, size_t size)
{
	uint32_t crc = UINT32_MAX;

	while (size--) {
		crc ^= *data++;
		for (unsigned int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (uint32_t)-(int32_t)(crc & 1U));
	}
	return ~crc;
}

#define ASS_FTW_WORK_HEADER_SIZE 32U
#define ASS_FTW_WRITE_HEADER_SIZE 40U
#define ASS_FTW_WRITE_RECORD_SIZE 40U
#define ASS_FTW_WORK_STATE_OFFSET 20U
#define ASS_FTW_STATE_ERASED 0xffU
#define ASS_FTW_WORK_VALID 0xfeU
#define ASS_FTW_HEADER_ALLOCATED 0xfeU
#define ASS_FTW_HEADER_WRITES_ALLOCATED 0xfcU
#define ASS_FTW_HEADER_ABORTED 0xfaU
#define ASS_FTW_HEADER_COMPLETE 0xf8U
#define ASS_FTW_RECORD_SPARE_COMPLETE 0xfdU
#define ASS_FTW_RECORD_DESTINATION_COMPLETE 0xf9U

extern const uint8_t ass_ftw_coreboot_caller_guid[16];
extern const uint8_t ass_ftw_working_block_guid[16];

enum ass_ftw_action {
	ASS_FTW_FAIL_CLOSED = 0,
	ASS_FTW_CLEAN,
	ASS_FTW_INITIALIZE_WORKSPACE,
	ASS_FTW_DISCARD_UNCOMMITTED,
	ASS_FTW_RECLAIM_WORKSPACE,
	ASS_FTW_ABORT_OLD,
	ASS_FTW_REPLAY_SPARE,
	ASS_FTW_COMPLETE_NEW,
	ASS_FTW_RESTORE_WORKSPACE,
	ASS_FTW_CLEANUP_SPARE,
};

enum ass_ftw_workspace {
	ASS_FTW_WORKSPACE_NONE = 0,
	ASS_FTW_WORKSPACE_WORKING,
	ASS_FTW_WORKSPACE_SPARE,
};

enum ass_ftw_queue_disposition {
	ASS_FTW_QUEUE_NONE = 0,
	ASS_FTW_QUEUE_EMPTY,
	ASS_FTW_QUEUE_ABORT_OLD,
};

struct ass_ftw_plan {
	enum ass_ftw_action action;
	/* All geometry offsets are relative to the complete SMMSTORE region. */
	struct efi_fv_geometry geometry;
	/* These sizes come only from the decoder-validated active/spare FV. */
	uint32_t fv_header_size;
	uint32_t variable_store_size;
	/* Queue coordinates are relative to, and span only, the workspace below. */
	uint32_t queue_offset;
	/* Working or spare range that DISCARD_UNCOMMITTED or CLEANUP_SPARE erases. */
	enum ass_ftw_workspace workspace;
	enum ass_ftw_queue_disposition queue_disposition;
	/*
	 * On FAIL_CLOSED: neither workspace header is valid and the spare holds
	 * no store image, so a new workspace loses nothing, as in EDK2.
	 */
	bool reinitializable;
};

/* Encode an uncommitted header. The caller clears the valid bit after readback. */
void ass_ftw_workspace_header(uint8_t header[ASS_FTW_WORK_HEADER_SIZE],
	size_t workspace_size);

/*
 * CB_EFI_FVH_INVALID means both store headers are invalid. On other errors the
 * plan is cleared, unless the active store header is valid: then it keeps the
 * geometry and sizes with action FAIL_CLOSED.
 */
enum cb_err ass_ftw_plan(const void *region, size_t region_size,
	size_t block_size, struct ass_ftw_plan *plan);

struct ass_media {
	uint8_t *image;
	uint8_t *candidate;
	uint8_t *verify;
	uint8_t *workspace;
	uint8_t *store;
	size_t image_size;
	size_t candidate_size;
	size_t store_size;
	uint32_t block_size;
	struct ass_ftw_plan plan;
	bool failed;
	/* Settle faults as stock EDK2 does instead of refusing the store. */
	bool tolerate_faults;
};

/* The media and the scratch block must live in SMRAM. */
struct ass_flash {
	struct ass_media media;
	const struct region_device *device;
	uint8_t *scratch;
};

/* After a failed commit, settle the journal and read the store back. */
uint64_t ass_media_reload(struct ass_flash *store);
uint64_t ass_media_commit(struct ass_flash *flash, const void *store, size_t size,
	const struct ass_write_plan *append, const void *record);

/* Recover and read the store. The owner is initialized from it separately. */
uint64_t ass_flash_open(struct ass_flash *store, const struct region_device *region);
/* The handler may load at a new address after S3. */
void ass_flash_resume(struct ass_flash *store, const struct region_device *region);

#endif
