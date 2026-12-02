/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_NATIVE_MEDIA_H
#define EFI_VARIABLE_SERVICE_NATIVE_MEDIA_H

#include <commonlib/region.h>
#include <boot/authvar_media.h>
#include <boot/authvar_owner.h>

struct ass_native_store {
	struct authvar_media media;
	const struct region_device *device;
	uint8_t *scratch;
	bool (*write_enabled)(void);
};

struct ass_native_store_memory {
	struct authvar_owner *owner;
	void *workspace;
	size_t workspace_size;
	void *scratch;
};

/* The caller owns the aligned SMRAM arena for the service's entire lifetime. */
bool ass_native_store_layout(struct ass_native_store *store,
	struct ass_native_store_memory *memory, void *arena, size_t arena_size,
	size_t image_size, uint32_t block_size);
bool ass_native_store_resume(struct ass_native_store *store, struct authvar_owner *owner,
	const struct region_device *region, void *scratch, bool (*write_enabled)(void));

/* Recover the on-flash store before publishing the owner to any caller. */
uint64_t ass_native_store_open(struct ass_native_store *store, struct authvar_owner *owner,
	const struct region_device *region, void *scratch, bool (*write_enabled)(void),
	void *workspace, size_t workspace_size, size_t maximum_data_size, bool secure_boot);

#endif
