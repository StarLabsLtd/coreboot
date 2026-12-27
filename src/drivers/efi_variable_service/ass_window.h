/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_WINDOW_H
#define ASS_WINDOW_H

#include <commonlib/bsd/cb_err.h>
#include <commonlib/region.h>
#include <types.h>

#include "ass_store.h"

/*
 * After ReadyToBoot, changes to stored variables go to the boot window. ExitBootServices
 * locks it and subsequent changes go to the runtime window. Neither window is trusted.
 *
 * The first erase block holds the header and fixed slots for descriptors. The remaining
 * blocks hold SET_VARIABLE requests in order, each with the whole resulting value or with
 * no attributes or data for deletion. A torn descriptor cannot hide the next one.
 */
enum { ASS_BOOT_WINDOW, ASS_RUNTIME_WINDOW, ASS_WINDOWS };

#if CONFIG(ASS_FLASH_RANGES)
#include <fmap_config.h>

/* CONSOLE is unused with ASS. */
#define ASS_BOOT_WINDOW_START FMAP_SECTION_CONSOLE_START
#define ASS_BOOT_WINDOW_SIZE (FMAP_SECTION_CONSOLE_SIZE / 2)
#define ASS_RUNTIME_WINDOW_START (ASS_BOOT_WINDOW_START + ASS_BOOT_WINDOW_SIZE)
/* The bench test keeps its own notes in the second half. */
#define ASS_RUNTIME_WINDOW_SIZE \
	(FMAP_SECTION_CONSOLE_SIZE / (CONFIG(ASS_FLASH_RANGES_ONE_BOOT) ? 4 : 2))
#endif

#define ASS_WINDOW_MAGIC 0x32575341	/* ASW2 */

struct ass_window_header {
	uint32_t magic;
	uint32_t tries;		/* Each replay that starts clears the next bit. */
};

struct ass_window_record {
	uint32_t offset;
	uint32_t size;		/* Request size before padding */
	uint32_t crc;		/* CRC-32 of the request */
	uint32_t header_crc;	/* CRC-32 of the preceding fields */
	uint32_t commit;	/* Erased until the rest is written, then 0 */
};

struct ass_window_cursor {
	size_t index;
	size_t end;		/* First byte after the last aligned request */
};

struct ass_window {
	struct region_device region;
	struct ass_window_cursor cursor;
	bool ready;
};

/* Check the ready mark and the erased area before saving a new policy. */
bool ass_window_prepare(struct ass_window *window);
size_t ass_window_free(const struct ass_window *window);
/* After a failed write the window takes no more records. */
uint32_t ass_window_add(struct ass_window *window, const struct ass_var *var);

enum ass_window_result {
	ASS_WINDOW_OK,
	ASS_WINDOW_END,
	ASS_WINDOW_IO_ERROR,
	ASS_WINDOW_EXHAUSTED,
};

/* Start with a zero cursor. Skip incomplete or corrupt records. */
enum ass_window_result ass_window_next(const struct region_device *region,
	struct ass_window_cursor *cursor, void *buffer, size_t buffer_size, size_t *size);
enum ass_window_result ass_window_try(const struct region_device *region);
/* Make the window empty and ready. Its records are dead before any is erased. */
enum cb_err ass_window_reset(const struct region_device *region);

#endif
