/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_CAPSULE_H
#define ASS_CAPSULE_H

#include <commonlib/region.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <types.h>

struct ass_capsule_range {
	uint32_t offset;
	uint32_t size;
};

/* Private owner interface, never an SMI command. The caller has checked the image
 * against the flash policy before calling. Both buffers are distinct protected block buffers.
 * Only the selected ranges within this block may change. */
int ass_capsule_program_block(const struct region_device *flash, size_t block_offset,
			      size_t block_size, const struct ass_capsule_range *ranges,
			      size_t count, uint8_t *image, uint8_t *readback,
			      bool allow_erase);

#define ASS_CAPSULE_BLOCK_SIZE (64U * 1024U)
/* A 32 MiB flash image, and one more block for the capsule header and manifest. */
#define ASS_CAPSULE_SOURCE_BLOCKS 513U
#define ASS_CAPSULE_DIGEST_SIZE 32U

struct ass_capsule_source {
	const uint8_t *external;
	size_t size;
	uint8_t block[ASS_CAPSULE_BLOCK_SIZE];
	uint8_t receipts[ASS_CAPSULE_SOURCE_BLOCKS][ASS_CAPSULE_DIGEST_SIZE];
	bool bound;
};

/*
 * Record a hash of every source block. Each later read must match it, so the
 * payload cannot change the capsule after ASS has checked it. The SMM caller
 * validates the external range.
 */
bool ass_capsule_source_bind(struct ass_capsule_source *source, const void *external,
	size_t size);
bool ass_capsule_source_read(struct ass_capsule_source *source, size_t offset,
	void *destination, size_t size);
void ass_capsule_source_close(struct ass_capsule_source *source);

struct ass_owner;

struct ass_capsule_geometry {
	uint8_t image_guid[16];
	uint32_t flash_size;
	uint32_t block_size;
	const uint8_t *installed_fmap;
};

/* The platform owns write protection and immutable block handling. */
uint32_t ass_capsule_write(uint32_t offset, const struct ass_capsule_range *ranges,
	uint32_t count, uint8_t *image, bool check_only);
/* Validate the entire request range as usable, non-protected RAM. */
const void *ass_capsule_map(uint64_t address, size_t size);

#define ASS_CAPSULE_MAX_RANGES 32

struct ass_capsule_plan {
	struct ass_capsule_range ranges[ASS_CAPSULE_MAX_RANGES];
	uint32_t count, blocks, next;
};

struct ass_capsule_transaction {
	struct ass_capsule_plan plan;
	uint32_t active;
	uint32_t last;
};

void ass_capsule_close(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source);

struct ass_capsule_platform {
	struct ass_capsule_geometry geometry;
	struct ass_capsule_range store, bios;
	size_t installed_fmap_size;
};

/* All bounds are exclusive at the upper end; the mailbox is never image RAM. */
bool ass_capsule_source_in_ram(uint64_t address, size_t size, uintptr_t ram_start,
	uintptr_t ram_end, uintptr_t mailbox, size_t mailbox_size);

/* Serve one of the ASS_CMD_CAPSULE_* commands on the SMRAM copy of its parameters. */
uint32_t ass_capsule_dispatch(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, struct ass_owner *owner,
	const struct ass_capsule_platform *platform, uint32_t command,
	void *data, size_t size, uint8_t *image, size_t *response);

struct ass_handoff;

/* Prepare capsule policy from producer-owned state and the flash layout. */
const struct ass_capsule_platform *ass_smm_capsule_platform(
	const struct ass_handoff *handoff);

#endif
