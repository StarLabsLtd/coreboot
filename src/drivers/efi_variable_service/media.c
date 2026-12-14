/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Write the store to flash through the fault-tolerant write queue, and carry
 * out the recovery that ftw.c planned.
 */

#include <drivers/efi/efivars.h>
#include <console/console.h>
#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <efi_variable_service.h>
#include <string.h>

#include "ass_media.h"
#include "ass_store.h"

/* Subsequent operations must leave the flash untouched after a failed step. */
struct media_transaction {
	struct ass_flash *store;
	struct ass_media *media;
	uint32_t status;
};

static uint32_t flash_transfer(struct ass_flash *store,
	uint32_t offset, const void *source, void *destination, size_t size)
{
	const struct region_device *device = store->device;
	uint8_t *scratch = store->scratch;
	const size_t block = store->media.block_size;
	const size_t length = region_device_sz(device);
	const bool erasing = !source && !destination;
	struct ass_spi_window window;
	uint32_t status = ASS_STATUS_SUCCESS;

	if (offset > length || size > length - offset ||
	    (erasing && (offset % block || size % block)))
		return ASS_STATUS_DEVICE_ERROR;
	if (destination) {
		/* Reads do not open the SPI window, so check BAR0 here. */
		if (!efi_variable_service_soc_flash_allowed())
			return ASS_STATUS_DEVICE_ERROR;
	} else if (!efi_variable_service_soc_spi_begin(&window)) {
		return ASS_STATUS_DEVICE_ERROR;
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
			status = ASS_STATUS_DEVICE_ERROR;
			break;
		}
		done += chunk;
	}
	/* A write has not succeeded if write protection stayed open. */
	if (!destination && !efi_variable_service_soc_spi_end(&window))
		status = ASS_STATUS_DEVICE_ERROR;
	if (!erasing)
		for (volatile uint8_t *p = scratch; p < scratch + block; p++)
			*p = 0;
	return status;
}

static bool read_media(struct media_transaction *tx, uint32_t offset, void *buffer, size_t size)
{
	tx->status = flash_transfer(tx->store, offset, NULL, buffer, size);
	return !ass_status_error(tx->status);
}

static bool matches(const uint8_t *bytes, const uint8_t *expected, size_t size)
{
	return expected ? !memcmp(bytes, expected, size) : ass_bytes_are(bytes, size, 0xff);
}

/* Verify a span, or program/erase changed blocks and verify each write. */
static void transfer(struct media_transaction *tx, uint32_t offset,
	const void *data, size_t size, bool update)
{
	const struct ass_media *media = tx->media;
	const size_t block = media->block_size;
	const uint8_t *bytes = data;

	if (ass_status_error(tx->status))
		return;
	if (update && (offset > media->image_size || size > media->image_size - offset ||
	    (!bytes && (offset % block || size % block)))) {
		tx->status = ASS_STATUS_INVALID_PARAMETER;
		return;
	}
	while (size) {
		const size_t chunk = MIN(size, update ? block - offset % block : block);
		size_t prefix = 0;
		bool programmed = false;

		/* A programmed workspace GUID is sufficient to require an erase. */
		if (update && !bytes && offset == media->plan.geometry.working_offset) {
			if (!read_media(tx, offset, media->verify, 1))
				return;
			programmed = media->verify[0] != 0xff;
			prefix = 1;
		}
		if (!programmed && prefix < chunk &&
		    !read_media(tx, offset + prefix, media->verify + prefix, chunk - prefix))
			return;
		if (programmed || !matches(media->verify + prefix, bytes, chunk - prefix)) {
			if (update) {
				tx->status = bytes ?
					flash_transfer(tx->store, offset, bytes, NULL, chunk) :
					flash_transfer(tx->store, offset, NULL, NULL, chunk);
				if (ass_status_error(tx->status) ||
				    !read_media(tx, offset, media->verify, chunk))
					return;
			}
			if (!update || !matches(media->verify, bytes, chunk)) {
				tx->status = ASS_STATUS_DEVICE_ERROR;
				return;
			}
		}
		offset += chunk;
		size -= chunk;
		if (bytes)
			bytes += chunk;
	}
	tx->status = ASS_STATUS_SUCCESS;
}

static void program(struct media_transaction *tx, uint32_t offset, const void *data,
	size_t size)
{
	transfer(tx, offset, data, size, true);
}

static void erase(struct media_transaction *tx, uint32_t offset, size_t size)
{
	program(tx, offset, NULL, size);
}

static void marker(struct media_transaction *tx, uint32_t offset, uint8_t expected,
	uint8_t wanted)
{
	uint8_t byte;

	if (ass_status_error(tx->status) || !read_media(tx, offset, &byte, 1))
		return;
	if (byte != expected || (expected & wanted) != wanted)
		tx->status = ASS_STATUS_COMPROMISED_DATA;
	program(tx, offset, &wanted, 1);
}

static void replace_area(struct media_transaction *tx, uint32_t offset, size_t extent,
	const uint8_t *bytes, size_t size)
{
	erase(tx, offset, extent);
	program(tx, offset, bytes, size);
}

static void write_workspace(struct media_transaction *tx, uint32_t offset, size_t erase_size)
{
	uint8_t *workspace = tx->media->workspace;
	const uint32_t state = EFI_FTW_WORK_STATE_OFFSET;

	workspace[state] = ASS_FTW_STATE_ERASED;
	replace_area(tx, offset, erase_size, workspace, tx->media->plan.geometry.working_size);
	marker(tx, offset + state, ASS_FTW_STATE_ERASED,
		EFI_FTW_WORK_VALID);
}

static void recover_workspace(struct media_transaction *tx)
{
	struct ass_media *media = tx->media;
	const struct ass_ftw_plan *p = &media->plan;
	const struct efi_fv_geometry *g = &p->geometry;

	if (p->action == ASS_FTW_RESTORE_WORKSPACE) {
		memcpy(media->workspace, media->image + g->spare_offset, g->working_size);
	} else {
		memset(media->workspace, 0xff, g->working_size);
		efi_ftw_workspace_header(media->workspace, g->working_size);
		write_workspace(tx, g->spare_offset, g->spare_size);
		if (p->action == ASS_FTW_RECLAIM_WORKSPACE)
			marker(tx, g->working_offset + EFI_FTW_WORK_STATE_OFFSET,
				0xfe, 0xfc);
		if (ass_status_error(tx->status))
			return;
	}

	write_workspace(tx, g->working_offset, g->working_size);
	if (p->queue_disposition == ASS_FTW_QUEUE_ABORT_OLD) {
		const uint8_t state = media->workspace[p->queue_offset];

		marker(tx, g->working_offset + p->queue_offset, state,
			state == 0xfe ? 0xfa : 0xf8);
	}
	erase(tx, g->spare_offset, g->spare_size);
}

static void complete_transaction(struct media_transaction *tx, uint32_t queue)
{
	const struct efi_fv_geometry *g = &tx->media->plan.geometry;

	marker(tx, queue, ASS_FTW_HEADER_WRITES_ALLOCATED,
		ASS_FTW_HEADER_COMPLETE);
	erase(tx, g->spare_offset, g->spare_size);
}

static void finish_image(struct media_transaction *tx, uint32_t queue, const uint8_t *image)
{
	const struct efi_fv_geometry *g = &tx->media->plan.geometry;

	replace_area(tx, g->variable_offset, g->variable_size, image, g->variable_size);
	marker(tx, queue + ASS_FTW_WRITE_HEADER_SIZE,
		ASS_FTW_RECORD_SPARE_COMPLETE,
		ASS_FTW_RECORD_DESTINATION_COMPLETE);
	complete_transaction(tx, queue);
}

static void recover_once(struct media_transaction *tx)
{
	const struct ass_ftw_plan *p = &tx->media->plan;
	const struct efi_fv_geometry *g = &p->geometry;
	const uint32_t queue = g->working_offset + p->queue_offset;

	switch (p->action) {
	case ASS_FTW_INITIALIZE_WORKSPACE:
	case ASS_FTW_RECLAIM_WORKSPACE:
	case ASS_FTW_RESTORE_WORKSPACE:
		recover_workspace(tx);
		break;
	case ASS_FTW_DISCARD_UNCOMMITTED:
	case ASS_FTW_CLEANUP_SPARE:
		if (p->workspace == ASS_FTW_WORKSPACE_WORKING)
			erase(tx, g->working_offset, g->working_size);
		else
			erase(tx, g->spare_offset, g->spare_size);
		break;
	case ASS_FTW_ABORT_OLD:
		if (tx->media->image[queue] == ASS_FTW_HEADER_ALLOCATED) {
			marker(tx, queue, 0xfe, 0xfa);
		} else {
			erase(tx, g->spare_offset, g->spare_size);
			marker(tx, queue, 0xfc, 0xf8);
		}
		break;
	case ASS_FTW_REPLAY_SPARE:
		finish_image(tx, queue, tx->media->image + g->spare_offset);
		break;
	case ASS_FTW_COMPLETE_NEW:
		complete_transaction(tx, queue);
		break;
	default:
		tx->status = ASS_STATUS_COMPROMISED_DATA;
	}
}

/* Report a replay only after the final read confirms a clean workspace. */
static bool recover(struct media_transaction *tx, bool read_needed, bool initializing)
{
	struct ass_media *media = tx->media;
	bool replayed = false;

	/* Each recovery either settles a queue entry or rebuilds its workspace. */
	for (unsigned int pass = 0; pass < 8 && !ass_status_error(tx->status);
	     pass++, read_needed = true) {
		if (read_needed && !read_media(tx, 0, media->image, media->image_size))
			return false;
		enum cb_err ret = ass_ftw_plan(media->image, media->image_size,
			media->block_size, &media->plan);
		if (ret != CB_SUCCESS) {
			const struct ass_ftw_plan *p = &media->plan;

			/* Like EDK2, start a new workspace when neither one is valid. Keep
			 * a spare that may hold the only complete store.
			 */
			if (!initializing || !media->tolerate_faults ||
			    p->action != ASS_FTW_FAIL_CLOSED ||
			    !p->fv_header_size ||
			    !p->reinitializable)
				break;
			printk(BIOS_WARNING, "ASS: discarding unusable FTW workspace\n");
			media->plan.action = ASS_FTW_INITIALIZE_WORKSPACE;
			media->plan.workspace = ASS_FTW_WORKSPACE_WORKING;
			media->plan.queue_offset = 0;
			media->plan.queue_disposition = ASS_FTW_QUEUE_NONE;
		} else if (media->plan.action == ASS_FTW_CLEAN) {
			tx->status = ASS_STATUS_SUCCESS;
			return replayed;
		}
		replayed |= media->plan.action == ASS_FTW_REPLAY_SPARE;
		recover_once(tx);
	}
	if (!ass_status_error(tx->status))
		tx->status = ASS_STATUS_COMPROMISED_DATA;
	return false;
}

static void execute_append(struct media_transaction *tx, const uint8_t *store,
	const struct ass_write_plan *plan, const uint8_t *record)
{
	struct ass_media *media = tx->media;
	const uint32_t fv = media->plan.fv_header_size;

	if (plan->action == ASS_WRITE_TAIL_APPEND)
		transfer(tx, fv + plan->record_offset, NULL, plan->record_size, false);
	for (size_t i = 0; !ass_status_error(tx->status) && i < plan->step_count; i++) {
		const struct ass_write_step *step = &plan->steps[i];
		const uint32_t offset = fv + step->offset;

		if (step->kind == ASS_WRITE_STATE) {
			marker(tx, offset, step->expected_state, step->new_state);
		} else {
			/* A torn header must leave the body erased. */
			const size_t header = ASS_RECORD_HEADER_SIZE;
			program(tx, offset, record, header);
			program(tx, offset + header, record + header, step->size - header);
		}
	}
	transfer(tx, fv, store, media->store_size, false);
	if (!ass_status_error(tx->status))
		memcpy(media->store, store, media->store_size);
}

static void publish_image(struct media_transaction *tx)
{
	const struct ass_media *media = tx->media;
	const struct efi_fv_geometry *g = &media->plan.geometry;
	const uint32_t queue = g->working_offset + media->plan.queue_offset;
	const uint32_t header = ASS_FTW_WRITE_HEADER_SIZE;
	const uint32_t record = ASS_FTW_WRITE_RECORD_SIZE;
	uint8_t metadata[ASS_FTW_WRITE_HEADER_SIZE +
		ASS_FTW_WRITE_RECORD_SIZE];

	memset(metadata, 0xff, sizeof(metadata));
	memcpy(metadata + 4, ass_ftw_coreboot_caller_guid, 16);
	write_le64(metadata + 24, 1);
	write_le64(metadata + 32, 0);
	write_le64(metadata + 48, 0);
	write_le64(metadata + 56, media->plan.fv_header_size);
	write_le64(metadata + 64, media->store_size);
	write_le64(metadata + 72, (uint64_t)-(int64_t)g->spare_offset);
	program(tx, queue + 1, metadata + 1, header - 1);
	marker(tx, queue, 0xff, ASS_FTW_HEADER_ALLOCATED);
	marker(tx, queue, ASS_FTW_HEADER_ALLOCATED,
		ASS_FTW_HEADER_WRITES_ALLOCATED);
	program(tx, queue + header + 1, metadata + header + 1, record - 1);
	replace_area(tx, g->spare_offset, g->spare_size, media->candidate, g->variable_size);
	marker(tx, queue + header, 0xff, ASS_FTW_RECORD_SPARE_COMPLETE);
	finish_image(tx, queue, media->candidate);
	recover(tx, true, false);
}

uint32_t ass_media_commit(struct ass_flash *flash, const void *store, size_t size,
	const struct ass_write_plan *append, const void *record)
{
	struct ass_media *media = &flash->media;
	struct media_transaction tx = { .store = flash, .media = media };

	if (!store || size != media->store_size)
		return ASS_STATUS_INVALID_PARAMETER;
	/* The owner reloads the store from flash after a failed write. */
	if (media->failed)
		return ASS_STATUS_DEVICE_ERROR;
	/* The engine owns admission; media refuses a stale source before mutation. */
	transfer(&tx, 0, media->image, media->image_size, false);
	if (ass_status_error(tx.status))
		goto fail;
	/* The owner validates record bodies. Prevent a change to the store header. */
	if (memcmp(store, media->store, ASS_STORE_HEADER_SIZE))
		return ASS_STATUS_INVALID_PARAMETER;
	if (!append && media->plan.action == ASS_FTW_CLEAN &&
	    !memcmp(store, media->store, size))
		return ASS_STATUS_SUCCESS;
	if (append) {
		/* The final readback catches any step that did not produce the store. */
		execute_append(&tx, store, append, record);
	} else {
		const uint32_t fv = media->plan.fv_header_size;

		/* A clean plan always has room for one complete entry. */
		memcpy(media->candidate, media->image, fv);
		memmove(media->candidate + fv, store, size);
		publish_image(&tx);
		if (!ass_status_error(tx.status) &&
		    memcmp(media->image + media->plan.fv_header_size, store, size))
			tx.status = ASS_STATUS_DEVICE_ERROR;
	}
	if (!ass_status_error(tx.status))
		return ASS_STATUS_SUCCESS;
fail:
	/* Settled by the owner's reload or on next boot, never published from RAM. */
	media->failed = true;
	return tx.status;
}

uint32_t ass_media_reload(struct ass_flash *store)
{
	struct ass_media *media = &store->media;
	struct media_transaction tx = { .store = store, .media = media };

	if (!media->tolerate_faults)
		return ASS_STATUS_INVALID_PARAMETER;
	recover(&tx, true, false);
	if (!ass_status_error(tx.status))
		media->failed = false;
	return tx.status;
}

static uint32_t ass_media_initialize(struct ass_flash *store)
{
	struct ass_media *media = &store->media;
	struct media_transaction tx = { .store = store, .media = media };
	bool read_needed = false;

	if (!media->image || !media->candidate || !media->verify || !media->workspace ||
	    !media->block_size || media->candidate_size < media->image_size)
		return ASS_STATUS_INVALID_PARAMETER;
	if (media->image_size > UINT32_MAX)
		return ASS_STATUS_UNSUPPORTED;
	if (!efi_fv_format_header(media->candidate, media->image_size,
		media->image_size, media->block_size))
		return ASS_STATUS_COMPROMISED_DATA;
	memset(media->candidate + EFI_FV_PREFIX_SIZE, 0xff,
		media->image_size - EFI_FV_PREFIX_SIZE);
	if (!read_media(&tx, 0, media->image, media->image_size))
		return tx.status;
	if (efi_store_erased_subset(media->candidate, media->image, media->image_size) &&
	    memcmp(media->candidate, media->image, media->image_size)) {
		/* Format only proven erased/NOR-subset media, without erasing it.
		 * The owner adds the Secure Boot metadata through the workspace.
		 */
		program(&tx, 0, media->candidate, EFI_FV_PREFIX_SIZE);
		read_needed = true;
	}
	media->replayed_primary = recover(&tx, read_needed, true);
	if (ass_status_error(tx.status))
		return tx.status;
	media->store = media->image + media->plan.fv_header_size;
	media->store_size = media->plan.variable_store_size;
	return ASS_STATUS_SUCCESS;
}

void ass_flash_resume(struct ass_flash *store, const struct region_device *region)
{
	store->device = region;
}

uint32_t ass_flash_open(struct ass_flash *store, const struct region_device *region)
{
	if (region_device_sz(region) != store->media.image_size)
		return ASS_STATUS_INVALID_PARAMETER;
	store->device = region;
	return ass_media_initialize(store);
}
