/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_CAPSULE_H
#define ASS_CAPSULE_H

#include <commonlib/helpers.h>
#include <commonlib/region.h>
#include <types.h>

struct ass_capsule_range {
	uint32_t offset;
	uint32_t size;
};

#define ASS_CAPSULE_BLOCK_SIZE (64U * KiB)

/*
 * Write the selected ranges of one block and keep the rest, after the caller has checked
 * the image. image and readback are separate SMRAM blocks, and both get overwritten.
 */
enum cb_err ass_capsule_program_block(const struct region_device *flash, size_t block_offset,
	const struct ass_capsule_range *ranges, size_t count, uint8_t *image, uint8_t *readback,
	bool allow_erase);

/* The capsule in RAM, as the payload placed it. */
struct ass_capsule_source {
	const uint8_t *data;
	size_t size;
};

struct ass_owner;

struct ass_capsule_geometry {
	uint8_t image_guid[16];
	uint32_t flash_size;
	uint32_t block_size;
	const uint8_t *installed_fmap;
};

/* Platform hook, as it owns write protection and the blocks that must not change */
uint32_t ass_capsule_write(uint32_t offset, const struct ass_capsule_range *ranges,
	uint32_t count, uint8_t *image, bool check_only);
/* Return the range if all of it is RAM a capsule may lie in, else NULL */
const void *ass_capsule_map(uint64_t address, size_t size);

#define ASS_CAPSULE_MAX_RANGES 32

struct ass_capsule_plan {
	struct ass_capsule_range ranges[ASS_CAPSULE_MAX_RANGES];
	uint32_t count, blocks, next;
};

struct ass_capsule_transaction {
	struct ass_capsule_plan plan;
	struct ass_capsule_source source;
	uint32_t active;
	uint32_t last;
};

struct ass_capsule_platform {
	struct ass_capsule_geometry geometry;
	struct ass_capsule_range store, bios;
	size_t installed_fmap_size;
};

/* Upper bounds are exclusive, and the mailbox never counts as image RAM */
bool ass_capsule_source_in_ram(uint64_t address, size_t size, uintptr_t ram_start,
	uintptr_t ram_end, uintptr_t mailbox, size_t mailbox_size);

/* Serve one of the ASS_CMD_CAPSULE_* commands on the SMRAM copy of its parameters. */
uint32_t ass_capsule_dispatch(struct ass_capsule_transaction *transaction,
	const struct ass_owner *owner, const struct ass_capsule_platform *platform,
	uint32_t command, void *data, size_t size, uint8_t *image, size_t *response);

struct ass_handoff;

/* Set up the capsule limits from the handoff and the installed flash */
const struct ass_capsule_platform *ass_smm_capsule_platform(
	const struct ass_handoff *handoff);

#endif
