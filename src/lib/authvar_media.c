/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/authvar_media.h>
#include <boot/payload_mm_authvar_default_store.h>
#include <boot/payload_mm_authvar_service.h>
#include <console/console.h>
#include <commonlib/efi_store_migration.h>
#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <string.h>

#include "payload_mm_authvar_internal.h"
#include "payload_mm_authvar_ranges.h"

static bool error(uint64_t status)
{
	return (status & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT) != 0;
}

/* Subsequent operations must leave the flash untouched after a failed step. */
struct media_transaction {
	struct authvar_media *media;
	const struct authvar_media_io *io;
	uint64_t status;
};

static bool read_media(struct media_transaction *tx, uint32_t offset, void *buffer, size_t size)
{
	tx->status = tx->io->read(tx->io->context, offset, buffer, size);
	return !error(tx->status);
}

static bool matches(const uint8_t *bytes, const uint8_t *expected, size_t size)
{
	return expected ? !memcmp(bytes, expected, size) : authvar_bytes_are(bytes, size, 0xff);
}

/* Verify a span, or program/erase changed blocks and verify each write. */
static void transfer(struct media_transaction *tx, uint32_t offset,
	const void *data, size_t size, bool update)
{
	const struct authvar_media *media = tx->media;
	const struct authvar_media_io *io = tx->io;
	const size_t block = media->block_size;
	const uint8_t *bytes = data;

	if (error(tx->status))
		return;
	if (update && (offset > media->image_size || size > media->image_size - offset ||
	    (!bytes && (offset % block || size % block)))) {
		tx->status = PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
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
					io->write(io->context, offset, bytes, chunk) :
					io->erase(io->context, offset, chunk);
				if (error(tx->status) ||
				    !read_media(tx, offset, media->verify, chunk))
					return;
			}
			if (!update || !matches(media->verify, bytes, chunk)) {
				tx->status = PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
				return;
			}
		}
		offset += chunk;
		size -= chunk;
		if (bytes)
			bytes += chunk;
	}
	tx->status = PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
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

	if (error(tx->status) || !read_media(tx, offset, &byte, 1))
		return;
	if (byte != expected || (expected & wanted) != wanted)
		tx->status = PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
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
	const uint32_t state = PAYLOAD_MM_AUTHVAR_FTW_WORK_STATE_OFFSET;

	workspace[state] = PAYLOAD_MM_AUTHVAR_FTW_STATE_ERASED;
	replace_area(tx, offset, erase_size, workspace, tx->media->plan.geometry.working_size);
	marker(tx, offset + state, PAYLOAD_MM_AUTHVAR_FTW_STATE_ERASED,
		PAYLOAD_MM_AUTHVAR_FTW_WORK_VALID);
}

static void recover_workspace(struct media_transaction *tx)
{
	struct authvar_media *media = tx->media;
	const struct payload_mm_authvar_ftw_plan *p = &media->plan;
	const struct payload_mm_authvar_fv_geometry *g = &p->geometry;

	if (p->action == PAYLOAD_MM_AUTHVAR_FTW_RESTORE_WORKSPACE) {
		memcpy(media->workspace, media->image + g->spare_offset, g->working_size);
	} else {
		memset(media->workspace, 0xff, g->working_size);
		authvar_ftw_workspace_header(media->workspace, g->working_size);
		write_workspace(tx, g->spare_offset, g->spare_size);
		if (p->action == PAYLOAD_MM_AUTHVAR_FTW_RECLAIM_WORKSPACE)
			marker(tx, g->working_offset + PAYLOAD_MM_AUTHVAR_FTW_WORK_STATE_OFFSET,
				0xfe, 0xfc);
		if (error(tx->status))
			return;
	}

	write_workspace(tx, g->working_offset, g->working_size);
	if (p->queue_disposition == PAYLOAD_MM_AUTHVAR_FTW_QUEUE_ABORT_OLD) {
		const uint8_t state = media->workspace[p->queue_offset];

		marker(tx, g->working_offset + p->queue_offset, state,
			state == 0xfe ? 0xfa : 0xf8);
	}
	erase(tx, g->spare_offset, g->spare_size);
}

static void complete_transaction(struct media_transaction *tx, uint32_t queue)
{
	const struct payload_mm_authvar_fv_geometry *g = &tx->media->plan.geometry;

	marker(tx, queue, PAYLOAD_MM_AUTHVAR_FTW_HEADER_WRITES_ALLOCATED,
		PAYLOAD_MM_AUTHVAR_FTW_HEADER_COMPLETE);
	erase(tx, g->spare_offset, g->spare_size);
}

static void finish_image(struct media_transaction *tx, uint32_t queue, const uint8_t *image)
{
	const struct payload_mm_authvar_fv_geometry *g = &tx->media->plan.geometry;

	replace_area(tx, g->variable_offset, g->variable_size, image, g->variable_size);
	marker(tx, queue + PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE,
		PAYLOAD_MM_AUTHVAR_FTW_RECORD_SPARE_COMPLETE,
		PAYLOAD_MM_AUTHVAR_FTW_RECORD_DESTINATION_COMPLETE);
	complete_transaction(tx, queue);
}

static void recover_once(struct media_transaction *tx)
{
	const struct payload_mm_authvar_ftw_plan *p = &tx->media->plan;
	const struct payload_mm_authvar_fv_geometry *g = &p->geometry;
	const uint32_t queue = g->working_offset + p->queue_offset;

	switch (p->action) {
	case PAYLOAD_MM_AUTHVAR_FTW_INITIALIZE_WORKSPACE:
	case PAYLOAD_MM_AUTHVAR_FTW_RECLAIM_WORKSPACE:
	case PAYLOAD_MM_AUTHVAR_FTW_RESTORE_WORKSPACE:
		recover_workspace(tx);
		break;
	case PAYLOAD_MM_AUTHVAR_FTW_DISCARD_UNCOMMITTED:
	case PAYLOAD_MM_AUTHVAR_FTW_CLEANUP_SPARE:
		if (p->workspace == PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_WORKING)
			erase(tx, g->working_offset, g->working_size);
		else
			erase(tx, g->spare_offset, g->spare_size);
		break;
	case PAYLOAD_MM_AUTHVAR_FTW_ABORT_OLD:
		if (tx->media->image[queue] == PAYLOAD_MM_AUTHVAR_FTW_HEADER_ALLOCATED) {
			marker(tx, queue, 0xfe, 0xfa);
		} else {
			erase(tx, g->spare_offset, g->spare_size);
			marker(tx, queue, 0xfc, 0xf8);
		}
		break;
	case PAYLOAD_MM_AUTHVAR_FTW_REPLAY_SPARE:
		finish_image(tx, queue, tx->media->image + g->spare_offset);
		break;
	case PAYLOAD_MM_AUTHVAR_FTW_COMPLETE_NEW:
		complete_transaction(tx, queue);
		break;
	default:
		tx->status = PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
	}
}

static void recover(struct media_transaction *tx, bool read_needed, bool initializing)
{
	struct authvar_media *media = tx->media;

	/* Each recovery either settles a queue entry or rebuilds its workspace. */
	for (unsigned int pass = 0; pass < 8 && !error(tx->status);
	     pass++, read_needed = true) {
		if (read_needed && !read_media(tx, 0, media->image, media->image_size))
			return;
		enum cb_err ret = payload_mm_authvar_ftw_plan(media->image, media->image_size,
			media->block_size, &media->plan);
		if (ret != CB_SUCCESS) {
			const struct payload_mm_authvar_ftw_plan *p = &media->plan;

			/* Like EDK2, start a new workspace when neither one is valid. Keep
			 * a spare that may hold the only complete store.
			 */
			if (!initializing || !media->tolerate_faults ||
			    p->action != PAYLOAD_MM_AUTHVAR_FTW_FAIL_CLOSED ||
			    !p->fv_header_size ||
			    !p->reinitializable)
				break;
			printk(BIOS_WARNING, "ASS: discarding unusable FTW workspace\n");
			media->plan.action = PAYLOAD_MM_AUTHVAR_FTW_INITIALIZE_WORKSPACE;
			media->plan.workspace = PAYLOAD_MM_AUTHVAR_FTW_WORKSPACE_WORKING;
			media->plan.queue_offset = 0;
			media->plan.queue_disposition = PAYLOAD_MM_AUTHVAR_FTW_QUEUE_NONE;
		} else if (media->plan.action == PAYLOAD_MM_AUTHVAR_FTW_CLEAN) {
			tx->status = PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
			return;
		}
		recover_once(tx);
	}
	if (!error(tx->status))
		tx->status = PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
}

static bool equal_step(const struct payload_mm_authvar_write_step *a,
	const struct payload_mm_authvar_write_step *b)
{
	return a->kind == b->kind && a->offset == b->offset && a->size == b->size &&
		a->expected_state == b->expected_state && a->new_state == b->new_state;
}

static bool validate_append(struct authvar_media *media, const uint8_t *store,
	const struct payload_mm_authvar_write_plan *plan, const uint8_t *record)
{
	const uint32_t at = plan->record_offset, length = plan->record_size;
	const uint32_t state = plan->steps[0].offset;
	const bool deleting = plan->action == PAYLOAD_MM_AUTHVAR_WRITE_DELETE;
	const bool replacing = plan->step_count == 5;
	const size_t size = media->store_size;
	uint8_t *expected = media->candidate + media->plan.fv_header_size;
	struct payload_mm_authvar_write_plan allowed = {
		.record_offset = at, .record_size = length,
	};

	if (!deleting && (plan->action != PAYLOAD_MM_AUTHVAR_WRITE_TAIL_APPEND || !record ||
	    at > size || length > size - at || length < PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE ||
	    record[2] != PAYLOAD_MM_AUTHVAR_STATE_ERASED))
		return false;
	if ((deleting || replacing) && (state < PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE + 2 ||
	    state >= (deleting ? size : at) ||
	    media->store[state] != PAYLOAD_MM_AUTHVAR_STATE_ADDED))
		return false;
	if (deleting) {
		allowed.steps[0] = (struct payload_mm_authvar_write_step) {
			.kind = PAYLOAD_MM_AUTHVAR_WRITE_STATE,
			.offset = state,
			.size = 1,
			.expected_state = PAYLOAD_MM_AUTHVAR_STATE_ADDED,
			.new_state = PAYLOAD_MM_AUTHVAR_STATE_ADDED_DELETED,
		};
		allowed.step_count = 1;
	} else {
		authvar_append_steps(&allowed, replacing ? state - 2 : 0,
			PAYLOAD_MM_AUTHVAR_STATE_ADDED);
	}
	if (plan->step_count != allowed.step_count)
		return false;
	memcpy(expected, media->store, size);
	for (size_t i = 0; i < allowed.step_count; i++) {
		const struct payload_mm_authvar_write_step *step = &allowed.steps[i];

		if (!equal_step(step, &plan->steps[i]))
			return false;
		if (step->kind == PAYLOAD_MM_AUTHVAR_WRITE_RECORD)
			memcpy(expected + step->offset, record, step->size);
		else
			expected[step->offset] = step->new_state;
	}
	return !memcmp(expected, store, size);
}

static void execute_append(struct media_transaction *tx, const uint8_t *store,
	const struct payload_mm_authvar_write_plan *plan, const uint8_t *record)
{
	struct authvar_media *media = tx->media;
	const uint32_t fv = media->plan.fv_header_size;

	if (plan->action == PAYLOAD_MM_AUTHVAR_WRITE_TAIL_APPEND)
		transfer(tx, fv + plan->record_offset, NULL, plan->record_size, false);
	for (size_t i = 0; !error(tx->status) && i < plan->step_count; i++) {
		const struct payload_mm_authvar_write_step *step = &plan->steps[i];
		const uint32_t offset = fv + step->offset;

		if (step->kind == PAYLOAD_MM_AUTHVAR_WRITE_STATE) {
			marker(tx, offset, step->expected_state, step->new_state);
		} else {
			/* A torn header must leave the body erased. */
			const size_t header = PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE;
			program(tx, offset, record, header);
			program(tx, offset + header, record + header, step->size - header);
		}
	}
	transfer(tx, fv, store, media->store_size, false);
	if (!error(tx->status))
		memcpy(media->store, store, media->store_size);
}

static void publish_image(struct media_transaction *tx)
{
	const struct authvar_media *media = tx->media;
	const struct payload_mm_authvar_fv_geometry *g = &media->plan.geometry;
	const uint32_t queue = g->working_offset + media->plan.queue_offset;
	const uint32_t header = PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE;
	const uint32_t record = PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE;
	uint8_t metadata[PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE +
		PAYLOAD_MM_AUTHVAR_FTW_WRITE_RECORD_SIZE];

	memset(metadata, 0xff, sizeof(metadata));
	memcpy(metadata + 4, payload_mm_authvar_ftw_coreboot_caller_guid, 16);
	write_le64(metadata + 24, 1);
	write_le64(metadata + 32, 0);
	write_le64(metadata + 48, 0);
	write_le64(metadata + 56, media->plan.fv_header_size);
	write_le64(metadata + 64, media->store_size);
	write_le64(metadata + 72, (uint64_t)-(int64_t)g->spare_offset);
	program(tx, queue + 1, metadata + 1, header - 1);
	marker(tx, queue, 0xff, PAYLOAD_MM_AUTHVAR_FTW_HEADER_ALLOCATED);
	marker(tx, queue, PAYLOAD_MM_AUTHVAR_FTW_HEADER_ALLOCATED,
		PAYLOAD_MM_AUTHVAR_FTW_HEADER_WRITES_ALLOCATED);
	program(tx, queue + header + 1, metadata + header + 1, record - 1);
	replace_area(tx, g->spare_offset, g->spare_size, media->candidate, g->variable_size);
	marker(tx, queue + header, 0xff, PAYLOAD_MM_AUTHVAR_FTW_RECORD_SPARE_COMPLETE);
	finish_image(tx, queue, media->candidate);
	recover(tx, true, false);
}

uint64_t authvar_media_commit(struct authvar_media *media,
	const struct authvar_media_io *io, const void *store, size_t size,
	const struct payload_mm_authvar_write_plan *append, const void *record)
{
	struct media_transaction tx = { .media = media, .io = io };

	if (!media || !io || !io->read || !io->write || !io->erase ||
	    !store || size != media->store_size)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	/* The owner reloads the store from flash after a failed write. */
	if (media->failed)
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	/* The engine owns admission; media refuses a stale source before mutation. */
	transfer(&tx, 0, media->image, media->image_size, false);
	if (error(tx.status))
		goto fail;
	/* The owner validates record bodies. Prevent a change to the store header. */
	if (memcmp(store, media->store, PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE))
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (append) {
		if (!validate_append(media, store, append, record))
			return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
		execute_append(&tx, store, append, record);
	} else {
		const uint32_t fv = media->plan.fv_header_size;

		/* A clean plan always has room for one complete entry. */
		memcpy(media->candidate, media->image, fv);
		memmove(media->candidate + fv, store, size);
		publish_image(&tx);
		if (!error(tx.status) &&
		    memcmp(media->image + media->plan.fv_header_size, store, size))
			tx.status = PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	}
	if (!error(tx.status))
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
fail:
	/* Settled by the owner's reload or on next boot, never published from RAM. */
	media->failed = true;
	return tx.status;
}

uint64_t authvar_media_reload(struct authvar_media *media,
	const struct authvar_media_io *io)
{
	struct media_transaction tx = { .media = media, .io = io };

	if (!media || !io || !io->read || !io->write || !io->erase || !media->tolerate_faults)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	recover(&tx, true, false);
	if (!error(tx.status))
		media->failed = false;
	return tx.status;
}

uint64_t authvar_media_initialize(struct authvar_media *media,
	const struct authvar_media_io *io)
{
	struct media_transaction tx = { .media = media, .io = io };
	bool read_needed = false;

	if (!media || !io || !io->read || !io->write || !io->erase ||
	    !media->image || !media->candidate || !media->verify || !media->workspace ||
	    !media->block_size || media->candidate_size < media->image_size)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (media->image_size > UINT32_MAX)
		return PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
	if (authvar_ranges_overlap(media->image, media->image_size,
				   media->candidate, media->image_size) ||
	    !authvar_default_store(media->candidate, media->image_size, media->block_size))
		return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
	if (!read_media(&tx, 0, media->image, media->image_size))
		return tx.status;
	if (efi_store_erased_subset(media->candidate, media->image, media->image_size) &&
	    memcmp(media->candidate, media->image, media->image_size)) {
		/* Bootstrap only proven erased/NOR-subset media, without erasing it.
		 * Write the headers alone, so that recovery sets up the workspace
		 * before the defaults are written through it.
		 */
		program(&tx, 0, media->candidate, PAYLOAD_MM_AUTHVAR_FV_PREFIX_SIZE);
		read_needed = true;
	}
	recover(&tx, read_needed, true);
	if (error(tx.status))
		return tx.status;
	media->store = media->image + media->plan.fv_header_size;
	media->store_size = media->plan.variable_store_size;
	/* A new or previously initialized FTW workspace can accompany an empty store. */
	const size_t header = PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE;

	if (authvar_bytes_are(media->store + header, media->store_size - header, 0xff)) {
		if (media->plan.fv_header_size != PAYLOAD_MM_AUTHVAR_FV_HEADER_SIZE)
			return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
		return authvar_media_commit(media, io,
			media->candidate + media->plan.fv_header_size,
			media->store_size, NULL, NULL);
	}
	return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
}
