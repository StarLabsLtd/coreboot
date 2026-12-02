/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_NATIVE_CAPSULE_SOURCE_H
#define EFI_VARIABLE_SERVICE_NATIVE_CAPSULE_SOURCE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ASS_CAPSULE_SOURCE_BLOCK (64U * 1024U)
#define ASS_CAPSULE_SOURCE_BLOCKS 513U
#define ASS_CAPSULE_DIGEST_SIZE 32U

struct ass_capsule_source {
	const uint8_t *external;
	size_t size;
	uint8_t block[ASS_CAPSULE_SOURCE_BLOCK];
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

#endif
