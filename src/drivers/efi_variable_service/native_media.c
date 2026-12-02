/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/authvar_media.h>
#include <boot/payload_mm_authvar_service.h>
#include <commonlib/helpers.h>
#include <commonlib/payload_mm_authvar_fv.h>
#include <efi_variable_service.h>
#include <limits.h>
#include <string.h>

#include "native_media.h"

static uint64_t media_transfer(struct ass_native_store *store,
	uint32_t offset, const void *source, void *destination, size_t size)
{
	const struct region_device *device = store->device;
	uint8_t *scratch = store->scratch;
	const size_t block = store->media.block_size;
	const size_t length = region_device_sz(device);
	const bool erasing = !source && !destination;
	struct efi_variable_service_spi_window window;
	uint64_t status = PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;

	if (offset > length || size > length - offset ||
	    (erasing && (offset % block || size % block)))
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	if (destination) {
		/* Reads do not open the SPI window, so check BAR0 here. */
		if (!efi_variable_service_flash_allowed())
			return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	} else if (!efi_variable_service_spi_begin(&window)) {
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}

	/* Reads and writes use only the private scratch block within SMRAM. */
	for (size_t done = 0; done < size;) {
		const size_t position = offset + done;
		const size_t chunk = MIN(size - done, block - position % block);
		ssize_t ret;

		if (erasing) {
			ret = rdev_eraseat(device, position, chunk);
		} else if (source) {
			memcpy(scratch, (const uint8_t *)source + done, chunk);
			ret = rdev_writeat(device, scratch, position, chunk);
		} else {
			ret = rdev_readat(device, scratch, position, chunk);
			if (ret == (ssize_t)chunk)
				memcpy((uint8_t *)destination + done, scratch, chunk);
		}
		if (ret != (ssize_t)chunk) {
			status = PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
			break;
		}
		done += chunk;
	}
	/* A write has not succeeded if write protection stayed open. */
	if (!destination && !efi_variable_service_spi_end(&window))
		status = PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	if (!erasing)
		for (volatile uint8_t *p = scratch; p < scratch + block; p++)
			*p = 0;
	return status;
}

static uint64_t native_read(void *context, uint32_t offset, void *buffer, size_t size)
{
	return buffer ? media_transfer(context, offset, NULL, buffer, size) :
		PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
}

static uint64_t native_write(void *context, uint32_t offset, const void *buffer, size_t size)
{
	return buffer ? media_transfer(context, offset, buffer, NULL, size) :
		PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
}

static uint64_t native_erase(void *context, uint32_t offset, size_t size)
{
	return media_transfer(context, offset, NULL, NULL, size);
}

static struct authvar_media_io native_io(struct ass_native_store *store)
{
	return (struct authvar_media_io) {
		.context = store, .read = native_read,
		.write = native_write, .erase = native_erase,
	};
}

static bool bind_store(struct ass_native_store *store, const struct region_device *region,
	void *scratch)
{
	const size_t block = store->media.block_size;

	if (!region || !scratch || !block || block > INT_MAX ||
	    !region_device_sz(region) || region_device_sz(region) % block ||
	    block - 1 > UINTPTR_MAX - (uintptr_t)scratch)
		return false;
	store->device = region;
	store->scratch = scratch;
	return true;
}

bool ass_native_store_layout(struct ass_native_store *store,
	struct ass_native_store_memory *memory, void *arena, size_t arena_size,
	size_t image_size, uint32_t block_size)
{
	struct payload_mm_authvar_fv_geometry geometry;
	const size_t owner_size = ALIGN_UP(sizeof(struct authvar_owner), 16);
	uint8_t *base = arena;

	if (!store || !memory || !arena || (uintptr_t)arena % 16 ||
	    arena_size > UINTPTR_MAX - (uintptr_t)arena || owner_size > arena_size ||
	    !payload_mm_authvar_fv_geometry(&geometry, image_size, block_size))
		return false;
	const size_t workspace = authvar_owner_workspace_size(geometry.variable_size -
		PAYLOAD_MM_AUTHVAR_FV_HEADER_SIZE);
	if (!workspace || workspace > arena_size - owner_size)
		return false;
	size_t left = arena_size - owner_size - workspace;
	if (image_size > left / 2)
		return false;
	left -= 2 * image_size;
	if (block_size > left / 3)
		return false;

	uint8_t *image = base + owner_size + workspace;
	uint8_t *candidate = image + image_size;
	uint8_t *verify = candidate + image_size;
	uint8_t *journal = verify + block_size;
	*memory = (struct ass_native_store_memory) {
		.owner = arena, .workspace = base + owner_size,
		.workspace_size = workspace, .scratch = journal + block_size,
	};
	store->media = (struct authvar_media) {
		.image = image, .candidate = candidate, .verify = verify, .workspace = journal,
		.image_size = image_size, .candidate_size = image_size,
		.block_size = block_size,
		.tolerate_faults = !CONFIG(SECURITY_FAIL_CLOSED),
	};
	return true;
}

static uint64_t commit_native_store(void *context, const void *data, size_t size,
	const struct payload_mm_authvar_write_plan *append, const void *record)
{
	struct ass_native_store *store = context;
	const struct authvar_media_io io = native_io(store);

	return authvar_media_commit(&store->media, &io, data, size, append, record);
}

static const void *reload_native_store(void *context)
{
	struct ass_native_store *store = context;
	const struct authvar_media_io io = native_io(store);

	return authvar_media_reload(&store->media, &io) ? NULL : store->media.store;
}

bool ass_native_store_resume(struct ass_native_store *store, struct authvar_owner *owner,
	const struct region_device *region, void *scratch)
{
	if (owner->commit_context != store || !bind_store(store, region, scratch))
		return false;
	owner->commit = commit_native_store;
	owner->reload = reload_native_store;
	return true;
}

uint64_t ass_native_store_open(struct ass_native_store *store, struct authvar_owner *owner,
	const struct region_device *region, void *scratch, void *workspace,
	size_t workspace_size, size_t maximum_data_size)
{
	if (!store || !owner || !region ||
	    region_device_sz(region) != store->media.image_size ||
	    !bind_store(store, region, scratch))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	const struct authvar_media_io io = native_io(store);
	uint64_t status = authvar_media_initialize(&store->media, &io);
	if (status)
		return status;
	return authvar_owner_init(owner, store->media.store, store->media.store_size,
		maximum_data_size, commit_native_store, reload_native_store, store,
		workspace, workspace_size);
}
