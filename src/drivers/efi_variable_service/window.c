/* SPDX-License-Identifier: GPL-2.0-only */

/* The changes that wait in flash for the next boot. ass_window.h describes the format. */

#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/helpers.h>
#include <crc_byte.h>
#include <drivers/efi/efivars.h>
#include <smmstore.h>
#include <string.h>

#include "ass_window.h"

#define ERASED UINT32_MAX
#define MAX_TRIES 3
#define WRITE_TRIES 3
#define SLOTS ((SMM_BLOCK_SIZE - sizeof(struct ass_window_header)) / \
	       sizeof(struct ass_window_record))

/* The payload's driver writes the same format. */
_Static_assert(sizeof(struct ass_window_header) == 8 &&
	       sizeof(struct ass_window_record) == 20 &&
	       offsetof(struct ass_window_record, header_crc) == 12 &&
	       offsetof(struct ass_window_record, commit) == 16, "ASS window format");

/* Each request grows by this many bytes when it becomes a bank record. */
#define EXPANSION (sizeof(AUTHENTICATED_VARIABLE_HEADER) - sizeof(struct ass_params_variable))
_Static_assert(EXPANSION == 32, "ASS window format");

static size_t slot_offset(size_t index)
{
	return sizeof(struct ass_window_header) + index * sizeof(struct ass_window_record);
}

static uint32_t checksum(uint32_t crc, const void *data, size_t size)
{
	const uint8_t *bytes = data;

	while (size--)
		crc = crc32_byte(crc, *bytes++);
	return crc;
}

static enum cb_err read_header(const struct region_device *region,
			       struct ass_window_header *header)
{
	return rdev_readat(region, header, 0, sizeof(*header)) == sizeof(*header) ?
		CB_SUCCESS : CB_EFI_ACCESS_ERROR;
}

static enum cb_err check_blank(const struct region_device *region, size_t offset, size_t size,
			       bool *blank)
{
	uint8_t bytes[64];

	*blank = false;
	while (size) {
		const size_t chunk = MIN(size, sizeof(bytes));

		if (rdev_readat(region, bytes, offset, chunk) != chunk)
			return CB_EFI_ACCESS_ERROR;
		if (!ass_bytes_are(bytes, chunk, 0xff))
			return CB_SUCCESS;
		offset += chunk;
		size -= chunk;
	}
	*blank = true;
	return CB_SUCCESS;
}

bool ass_window_prepare(struct ass_window *window)
{
	const size_t size = region_device_sz(&window->region);
	struct ass_window_header header;
	bool blank;

	window->cursor = (struct ass_window_cursor) { .end = SMM_BLOCK_SIZE };
	return size > SMM_BLOCK_SIZE &&
		read_header(&window->region, &header) == CB_SUCCESS &&
		header.magic == ASS_WINDOW_MAGIC && header.tries == ERASED &&
		check_blank(&window->region, sizeof(header), size - sizeof(header), &blank) ==
			CB_SUCCESS && blank;
}

/*
 * The descriptor block counts towards the bank reserve but no descriptor is copied there.
 * Once expansion exceeds that block, subtract the excess from the space left for requests.
 */
static size_t request_space(size_t size, const struct ass_window_cursor *cursor)
{
	const size_t expansion = (cursor->index + 1) * EXPANSION;
	const size_t extra = expansion > SMM_BLOCK_SIZE ? expansion - SMM_BLOCK_SIZE : 0;

	if (cursor->index >= SLOTS || cursor->end > size || extra > size - cursor->end)
		return 0;
	return size - cursor->end - extra;
}

/* QueryVariableInfo counts bytes in the bank, including the authenticated header. */
size_t ass_window_free(const struct ass_window *window)
{
	const size_t free = request_space(region_device_sz(&window->region), &window->cursor);

	return window->ready && free >= sizeof(struct ass_params_variable) + 4 ?
		free + EXPANSION : 0;
}

uint32_t ass_window_add(struct ass_window *window, const struct ass_var *var)
{
	struct ass_window_cursor *cursor = &window->cursor;
	struct ass_params_variable params = {
		.attributes = var->attributes, .name_size = var->name_size,
		.data_size = var->data_size,
	};
	struct ass_window_record record = { .offset = cursor->end, .commit = ERASED };
	const struct ass_span parts[] = {
		{ (const uint8_t *)&params, sizeof(params) },
		{ var->name, var->name_size },
		{ var->data, var->data_size },
	};
	const uint32_t commit = 0;
	enum cb_err written;
	const size_t slot = slot_offset(cursor->index);
	size_t size;

	if (!window->ready)
		return ASS_STATUS_WRITE_PROTECTED;
	if (!efi_variable_record_bounds(sizeof(params), var->name_size, var->data_size, &size) ||
	    size > request_space(region_device_sz(&window->region), cursor))
		return ASS_STATUS_OUT_OF_RESOURCES;

	memcpy(params.guid, var->guid, sizeof(params.guid));
	record.size = sizeof(params) + var->name_size + var->data_size;
	for (size_t i = 0; i < ARRAY_SIZE(parts); i++)
		record.crc = checksum(record.crc, parts[i].data, parts[i].size);
	record.header_crc = CRC(&record, offsetof(struct ass_window_record, header_crc),
				crc32_byte);

	/* The operating system's own flash driver can disturb a cycle, so try again. */
	for (unsigned int i = 0; i < WRITE_TRIES; i++) {
		size_t offset = record.offset, part;

		if (efi_region_write(&window->region, slot, &record, sizeof(record)) !=
		    CB_SUCCESS)
			continue;
		for (part = 0; part < ARRAY_SIZE(parts); part++) {
			if (parts[part].size &&
			    efi_region_write(&window->region, offset, parts[part].data,
					     parts[part].size) != CB_SUCCESS)
				break;
			offset += parts[part].size;
		}
		if (part < ARRAY_SIZE(parts))
			continue;
		/* Once this may have reached the flash, only this can be tried again. */
		for (unsigned int j = 0; j < WRITE_TRIES; j++) {
			written = efi_region_write(&window->region,
				slot + offsetof(struct ass_window_record, commit),
				&commit, sizeof(commit));
			if (written == CB_SUCCESS)
				break;
		}
		if (written != CB_SUCCESS)
			break;
		cursor->end += size;
		cursor->index++;
		return ASS_STATUS_SUCCESS;
	}
	window->ready = false;
	return ASS_STATUS_DEVICE_ERROR;
}

enum ass_window_result ass_window_next(const struct region_device *region,
	struct ass_window_cursor *cursor, void *buffer, size_t buffer_size, size_t *size)
{
	struct ass_window_header header;
	struct ass_window_record record;

	if (!cursor->index) {
		if (read_header(region, &header) != CB_SUCCESS)
			return ASS_WINDOW_IO_ERROR;
		if (header.magic != ASS_WINDOW_MAGIC)
			return ASS_WINDOW_END;
		cursor->end = SMM_BLOCK_SIZE;
	}
	while (cursor->index < SLOTS) {
		const size_t space = request_space(region_device_sz(region), cursor);
		const size_t slot = slot_offset(cursor->index++);

		if (rdev_readat(region, &record, slot, sizeof(record)) != sizeof(record))
			return ASS_WINDOW_IO_ERROR;
		if (record.commit || record.header_crc !=
		    CRC(&record, offsetof(struct ass_window_record, header_crc), crc32_byte) ||
		    !IS_ALIGNED(record.offset, HEADER_ALIGNMENT) ||
		    record.size < sizeof(struct ass_params_variable) ||
		    record.size > buffer_size || record.size > space ||
		    record.offset < cursor->end ||
		    record.offset - cursor->end > space - record.size)
			continue;
		/* Even a bad body is read at most once per scan. */
		cursor->end = record.offset + ALIGN_UP(record.size, HEADER_ALIGNMENT);
		if (rdev_readat(region, buffer, record.offset, record.size) != record.size)
			return ASS_WINDOW_IO_ERROR;
		if (CRC(buffer, record.size, crc32_byte) != record.crc)
			continue;
		*size = record.size;
		return ASS_WINDOW_OK;
	}
	return ASS_WINDOW_END;
}

enum ass_window_result ass_window_try(const struct region_device *region)
{
	struct ass_window_header header;

	if (read_header(region, &header) != CB_SUCCESS || header.magic != ASS_WINDOW_MAGIC)
		return ASS_WINDOW_IO_ERROR;
	if (!(header.tries & ((1U << MAX_TRIES) - 1)))
		return ASS_WINDOW_EXHAUSTED;
	header.tries &= header.tries - 1;
	return efi_region_write(region, offsetof(struct ass_window_header, tries),
				&header.tries, sizeof(header.tries)) == CB_SUCCESS ?
		ASS_WINDOW_OK : ASS_WINDOW_IO_ERROR;
}

enum cb_err ass_window_reset(const struct region_device *region)
{
	const struct ass_window_header dead = { 0 };
	const struct ass_window_header new = { .magic = ASS_WINDOW_MAGIC, .tries = ERASED };
	const size_t size = region_device_sz(region);
	struct ass_window_header header;
	bool blank;

	if (size % SMM_BLOCK_SIZE || size <= SMM_BLOCK_SIZE ||
	    read_header(region, &header) != CB_SUCCESS)
		return CB_ERR;
	if (header.magic == ASS_WINDOW_MAGIC) {
		if (header.tries == ERASED) {
			if (check_blank(region, sizeof(header), size - sizeof(header), &blank))
				return CB_ERR;
			if (blank)
				return CB_SUCCESS;
		}
		if (efi_region_write(region, 0, &dead, sizeof(dead)) != CB_SUCCESS)
			return CB_ERR;
	}
	/* Erase the descriptors last. Only a fully erased window gets a new ready mark. */
	for (size_t offset = size; offset;) {
		offset -= SMM_BLOCK_SIZE;
		if (check_blank(region, offset, SMM_BLOCK_SIZE, &blank))
			return CB_ERR;
		if (blank)
			continue;
		if (rdev_eraseat(region, offset, SMM_BLOCK_SIZE) != SMM_BLOCK_SIZE ||
		    check_blank(region, offset, SMM_BLOCK_SIZE, &blank) || !blank)
			return CB_ERR;
	}
	return efi_region_write(region, 0, &new, sizeof(new));
}
