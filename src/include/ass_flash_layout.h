/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_FLASH_LAYOUT_H
#define ASS_FLASH_LAYOUT_H

#include <fmap_config.h>

/* CONSOLE is unused with ASS. */
#define ASS_BOOT_WINDOW_START FMAP_SECTION_CONSOLE_START
#define ASS_BOOT_WINDOW_SIZE (FMAP_SECTION_CONSOLE_SIZE / 2)
#define ASS_RUNTIME_WINDOW_START (ASS_BOOT_WINDOW_START + ASS_BOOT_WINDOW_SIZE)
/* The bench test keeps its own notes after the shorter runtime window. */
#define ASS_RUNTIME_WINDOW_SIZE \
	(FMAP_SECTION_CONSOLE_SIZE / (CONFIG(ASS_FLASH_RANGES_ONE_BOOT) ? 4 : 2))

#endif
