/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/bsd/fmap_serialized.h>
#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <efi_variable_service.h>
#include <string.h>

#include "ass_owner.h"
#include "ass_store.h"
#include "ass_capsule.h"

#define CAPSULE_LAYOUT_MISMATCH (ASS_STATUS_ERROR_BIT | 25U)

struct capsule_signed_header {
	uint8_t signature[4];
	uint8_t header_size[4];
	uint8_t version[4];
	uint8_t floor[4];
	uint8_t image_guid[16];
};

struct capsule_manifest_footer {
	uint8_t signature[4];
	uint8_t revision[2];
	uint8_t count[2];
};

static bool read_fmap(const struct ass_capsule_geometry *geometry,
	struct ass_capsule_source *source, size_t offset, void *data, size_t size)
{
	if (source)
		return ass_capsule_source_read(source, sizeof(struct capsule_signed_header) +
			offset, data, size);
	memcpy(data, geometry->installed_fmap + offset, size);
	return true;
}

static size_t fmap_table_size(const struct fmap *map, size_t available, uint32_t flash_size)
{
	const uint16_t count = read_le16(&map->nareas);
	const size_t size = sizeof(*map) + count * sizeof(struct fmap_area);

	if (memcmp(map->signature, FMAP_SIGNATURE, sizeof(map->signature)) ||
	    map->ver_major != FMAP_VER_MAJOR || !count || size > available ||
	    read_le32(&map->size) != flash_size)
		return 0;
	for (size_t i = 0; i < sizeof(map->name); i++) {
		if (!map->name[i])
			return size;
		if (map->name[i] <= ' ' || map->name[i] > '~')
			break;
	}
	return 0;
}

static uint32_t find_fmap(struct ass_capsule_source *source,
	const struct ass_capsule_geometry *geometry, uint8_t *scratch, size_t size,
	struct ass_capsule_range *fmap)
{
	const size_t step = ASS_CAPSULE_BLOCK_SIZE - sizeof(struct fmap) + 1;

	/* Overlap reads so a header crossing a scratch boundary is still visible. */
	for (size_t offset = 0; offset + sizeof(struct fmap) <= size; offset += step) {
		const size_t remaining = size - offset;
		const size_t bytes = MIN(remaining, ASS_CAPSULE_BLOCK_SIZE);

		if (!read_fmap(geometry, source, offset, scratch, bytes))
			return ASS_STATUS_SECURITY_VIOLATION;
		for (size_t i = 0; i <= bytes - sizeof(struct fmap); i++) {
			const struct fmap *map = (const void *)(scratch + i);
			const size_t length = fmap_table_size(map,
				MIN(remaining - i, ASS_CAPSULE_BLOCK_SIZE),
				geometry->flash_size);

			if (length) {
				*fmap = (struct ass_capsule_range) { offset + i, length };
				return 0;
			}
		}
	}
	return ASS_STATUS_COMPROMISED_DATA;
}

static uint32_t find_fmap_range(const struct ass_capsule_geometry *geometry,
	struct ass_capsule_source *source, struct ass_capsule_range fmap, const char *name,
	struct ass_capsule_range *range)
{
	struct fmap map;

	if (!read_fmap(geometry, source, fmap.offset, &map, sizeof(map)))
		return ASS_STATUS_DEVICE_ERROR;
	const uint16_t count = read_le16(&map.nareas);
	if (fmap_table_size(&map, fmap.size, geometry->flash_size) != fmap.size)
		return ASS_STATUS_COMPROMISED_DATA;

	range->size = 0;
	for (size_t i = 0; i < count; i++) {
		struct fmap_area area;

		if (!read_fmap(geometry, source, fmap.offset + sizeof(map) + i * sizeof(area),
		    &area, sizeof(area)))
			return ASS_STATUS_DEVICE_ERROR;
		if (strncmp((const char *)area.name, name, sizeof(area.name)))
			continue;
		const uint64_t base = read_le64(&map.base);
		const uint32_t offset = read_le32(&area.offset);
		const uint32_t size = read_le32(&area.size);

		if (range->size || base >= geometry->flash_size ||
		    offset > geometry->flash_size - base || !size ||
		    size > geometry->flash_size - base - offset)
			return ASS_STATUS_COMPROMISED_DATA;
		*range = (struct ass_capsule_range) { base + offset, size };
	}
	return range->size ? 0 : ASS_STATUS_NOT_FOUND;
}

static uint32_t select_ranges(struct ass_capsule_plan *plan, struct ass_capsule_source *source,
	const struct ass_capsule_geometry *geometry, struct ass_capsule_range live_fmap,
	struct ass_capsule_range image_fmap, struct ass_capsule_range bios)
{
	struct capsule_manifest_footer footer;
	const size_t prefix = sizeof(struct capsule_signed_header);
	const size_t start = prefix + geometry->flash_size;
	const size_t manifest_size = source->size - start - sizeof(uint64_t);
	char names[ASS_CAPSULE_MAX_RANGES][17];
	bool layout_changed = false;

	if (!manifest_size)
		return ASS_STATUS_NOT_FOUND;
	if (manifest_size < sizeof(footer))
		return ASS_STATUS_COMPROMISED_DATA;
	if (!ass_capsule_source_read(source, source->size - sizeof(uint64_t) - sizeof(footer),
	    &footer, sizeof(footer)))
		return ASS_STATUS_SECURITY_VIOLATION;
	const size_t entries = read_le16(footer.count);
	if (memcmp(footer.signature, "RMAP", sizeof(footer.signature)) ||
	    read_le16(footer.revision) != 1 || !entries || entries > ARRAY_SIZE(names) ||
	    entries * 16 != manifest_size - sizeof(footer))
		return ASS_STATUS_COMPROMISED_DATA;
	for (size_t i = 0; i < entries; i++) {
		char *name = names[i];
		struct ass_capsule_range incoming, installed;

		if (!ass_capsule_source_read(source, start + i * 16, name, 16))
			return ASS_STATUS_SECURITY_VIOLATION;
		name[16] = '\0';
		const size_t length = strlen(name);

		if (!length)
			return ASS_STATUS_COMPROMISED_DATA;
		for (size_t j = 0; j < 16; j++)
			if (j < length ? name[j] <= ' ' || name[j] > '~' : name[j])
				return ASS_STATUS_COMPROMISED_DATA;
		for (size_t j = 0; j < i; j++)
			if (!strcmp(names[j], name))
				return ASS_STATUS_COMPROMISED_DATA;

		if (find_fmap_range(geometry, source, image_fmap, name, &incoming))
			return ASS_STATUS_COMPROMISED_DATA;
		uint32_t status = 0;
		if (!strcmp(name, "BIOS"))
			installed = bios;
		else
			status = find_fmap_range(geometry, NULL, live_fmap, name, &installed);
		if (status && status != ASS_STATUS_NOT_FOUND)
			return status;
		if (status || installed.offset != incoming.offset ||
		    installed.size != incoming.size)
			layout_changed = true;
		plan->ranges[i] = (struct ass_capsule_range) { incoming.offset, incoming.size };
	}
	if (layout_changed)
		return CAPSULE_LAYOUT_MISMATCH;

	plan->count = entries;
	return 0;
}

static uint32_t ass_capsule_target(struct ass_capsule_source *source,
	const struct ass_capsule_geometry *geometry, uint32_t image_offset)
{
	struct capsule_signed_header header;

	if (!source || !geometry || !geometry->flash_size ||
	    source->size < geometry->flash_size ||
	    source->size - geometry->flash_size < sizeof(header) + sizeof(uint64_t) ||
	    source->size - geometry->flash_size > ASS_CAPSULE_BLOCK_SIZE ||
	    !ass_capsule_source_read(source, 0, &header, sizeof(header)))
		return ASS_STATUS_SECURITY_VIOLATION;
	if (memcmp(header.signature, "MSS1", sizeof(header.signature)) ||
	    read_le32(header.header_size) != sizeof(header) || image_offset != sizeof(header))
		return ASS_STATUS_COMPROMISED_DATA;
	/* The payload checks the version before PROGRAM. */
	if (memcmp(header.image_guid, geometry->image_guid, sizeof(header.image_guid)))
		return ASS_STATUS_SECURITY_VIOLATION;
	return ASS_STATUS_SUCCESS;
}

static uint32_t process_block(const struct ass_capsule_plan *plan,
	struct ass_capsule_source *source, uint32_t block, uint8_t *image,
	bool preflight)
{
	const size_t offset = (size_t)block * ASS_CAPSULE_BLOCK_SIZE;

	for (size_t i = 0; i < plan->count; i++) {
		const struct ass_capsule_range *range = &plan->ranges[i];

		if (offset >= range->offset + range->size ||
		    range->offset >= offset + ASS_CAPSULE_BLOCK_SIZE)
			continue;
		if (!ass_capsule_source_read(source, sizeof(struct capsule_signed_header) +
		    offset, image, ASS_CAPSULE_BLOCK_SIZE))
			return ASS_STATUS_SECURITY_VIOLATION;
		return ass_capsule_write(offset, plan->ranges, plan->count, image, preflight) ?
			ASS_STATUS_DEVICE_ERROR :
			ASS_STATUS_SUCCESS;
	}
	return ASS_STATUS_SUCCESS;
}

/* Refuse a flash image that declares another BIOS region than the installed one. */
static uint32_t check_bios_range(struct ass_capsule_source *source, uint32_t flash_size,
	struct ass_capsule_range bios, uint8_t *image)
{
	struct region declared;

	if (!bios.size || bios.offset >= flash_size || bios.size > flash_size - bios.offset)
		return ASS_STATUS_SECURITY_VIOLATION;
	if (!ass_capsule_source_read(source, sizeof(struct capsule_signed_header), image,
	    ASS_CAPSULE_BLOCK_SIZE))
		return ASS_STATUS_SECURITY_VIOLATION;
	/* Without usable descriptor geometry, use the installed BIOS window. */
	if (!efi_variable_service_soc_image_bios_region(image, ASS_CAPSULE_BLOCK_SIZE,
	    &declared) || region_last(&declared) >= flash_size)
		return ASS_STATUS_SUCCESS;
	if (region_offset(&declared) != bios.offset || region_sz(&declared) != bios.size)
		return CAPSULE_LAYOUT_MISMATCH;
	return ASS_STATUS_SUCCESS;
}

/* The writer skips whole SMMSTORE blocks, even on a BIOS update. */
static bool targets_only_store(const struct ass_capsule_plan *plan,
			       struct ass_capsule_range store)
{
	for (size_t i = 0; i < plan->count; i++) {
		const struct ass_capsule_range *range = &plan->ranges[i];

		if (range->offset < store.offset ||
		    range->offset + range->size > store.offset + store.size)
			return false;
	}
	return true;
}

static uint32_t ass_capsule_begin(struct ass_capsule_plan *plan,
	struct ass_capsule_source *source,
	const struct ass_capsule_geometry *geometry, size_t installed_size,
	struct ass_capsule_range store, struct ass_capsule_range bios,
	uint8_t *image)
{
	const size_t prefix = sizeof(struct capsule_signed_header);
	struct ass_capsule_plan candidate = { 0 };
	struct ass_capsule_range installed, incoming;

	if (!plan || !source || !source->bound || !geometry || !geometry->installed_fmap ||
	    !image || geometry->block_size != ASS_CAPSULE_BLOCK_SIZE ||
	    geometry->flash_size % geometry->block_size)
		return ASS_STATUS_INVALID_PARAMETER;
	uint32_t status = ass_capsule_target(source, geometry, prefix);
	if (status)
		return status;
	struct ass_capsule_range installed_fmap, candidate_fmap;
	status = find_fmap(NULL, geometry, image, installed_size, &installed_fmap);
	if (status)
		return status;
	status = find_fmap(source, geometry, image, geometry->flash_size, &candidate_fmap);
	if (status)
		return status;
	status = find_fmap_range(geometry, NULL, installed_fmap, "SMMSTORE", &installed);
	if (status || installed.offset != store.offset || installed.size != store.size)
		return ASS_STATUS_COMPROMISED_DATA;
	status = find_fmap_range(geometry, source, candidate_fmap, "SMMSTORE", &incoming);
	if (status || incoming.offset != store.offset || incoming.size != store.size)
		return CAPSULE_LAYOUT_MISMATCH;

	status = select_ranges(&candidate, source, geometry, installed_fmap, candidate_fmap,
		bios);
	if (status == ASS_STATUS_NOT_FOUND ||
	    status == CAPSULE_LAYOUT_MISMATCH) {
		status = check_bios_range(source, geometry->flash_size, bios, image);
		if (status)
			return status;
		candidate.ranges[0] = (struct ass_capsule_range) { bios.offset, bios.size };
		candidate.count = 1;
	} else if (status) {
		return status;
	}

	if (targets_only_store(&candidate, store))
		return ASS_STATUS_WRITE_PROTECTED;

	candidate.blocks = geometry->flash_size / geometry->block_size;
	for (uint32_t block = 0; block < candidate.blocks; block++) {
		status = process_block(&candidate, source, block, image, true);
		if (status)
			return status;
	}
	*plan = candidate;
	return ASS_STATUS_SUCCESS;
}

static uint32_t ass_capsule_program(struct ass_capsule_plan *plan,
	struct ass_capsule_source *source, uint32_t block, uint8_t *image)
{
	if (!plan || !source || !source->bound || !image ||
	    block != plan->next || block >= plan->blocks)
		return ASS_STATUS_ACCESS_DENIED;
	uint32_t status = process_block(plan, source, block, image, false);
	if (status) {
		plan->blocks = 0;
		ass_capsule_source_close(source);
	} else {
		plan->next++;
	}
	return status;
}

static uint32_t ass_capsule_activate(struct ass_capsule_transaction *transaction)
{
	if (transaction->active || !transaction->plan.blocks)
		return 0;
	if (++transaction->last == 0)
		transaction->last++;
	transaction->active = transaction->last;
	return transaction->active;
}

void ass_capsule_close(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source)
{
	ass_capsule_source_close(source);
	transaction->plan.blocks = 0;
	transaction->active = 0;
}

/* PROGRAM and CLOSE both start with the token that BEGIN returned. */
static uint32_t ass_capsule_continue(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, uint32_t command, const void *data, size_t size,
	uint8_t *image)
{
	const struct ass_params_capsule_program *program = data;
	const struct ass_params_capsule_close *close = data;

	if (size < sizeof(*close))
		return ASS_STATUS_INVALID_PARAMETER;
	if (!close->transaction || close->transaction != transaction->active)
		return ASS_STATUS_ACCESS_DENIED;
	if (command == ASS_CMD_CAPSULE_CLOSE && size == sizeof(*close)) {
		ass_capsule_close(transaction, source);
		return ASS_STATUS_SUCCESS;
	}
	if (command == ASS_CMD_CAPSULE_PROGRAM && size == sizeof(*program))
		return ass_capsule_program(&transaction->plan, source, program->block, image);
	return ASS_STATUS_INVALID_PARAMETER;
}

static uint32_t ass_capsule_info(const struct ass_capsule_geometry *geometry, void *data,
	size_t size, size_t *response)
{
	struct ass_params_capsule_info *params = data;

	if (size != sizeof(*params) || !geometry->block_size || !geometry->flash_size ||
	    geometry->flash_size % geometry->block_size)
		return ASS_STATUS_INVALID_PARAMETER;
	params->flash_size = geometry->flash_size;
	params->block_size = geometry->block_size;
	*response = sizeof(*params);
	return ASS_STATUS_SUCCESS;
}

bool ass_capsule_source_in_ram(uint64_t address, size_t size, uintptr_t ram_start,
	uintptr_t ram_end, uintptr_t mailbox, size_t mailbox_size)
{
	if (!ram_start || !size || address < ram_start || address >= ram_end ||
	    size > ram_end - address || !mailbox || !mailbox_size ||
	    mailbox_size > UINTPTR_MAX - mailbox)
		return false;
	return address + size <= mailbox || address >= mailbox + mailbox_size;
}

static uint32_t ass_capsule_accept(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, const struct ass_capsule_platform *platform,
	void *data, size_t size, uint8_t *image, size_t *response)
{
	struct ass_params_capsule_begin *params = data;

	if (size <= sizeof(*params) || params->signature_size != size - sizeof(*params))
		return ASS_STATUS_INVALID_PARAMETER;
	if (transaction->active)
		return ASS_STATUS_ACCESS_DENIED;
	if (params->header_size != sizeof(struct capsule_signed_header) ||
	    params->size <= platform->geometry.flash_size ||
	    params->size - platform->geometry.flash_size > ASS_CAPSULE_BLOCK_SIZE)
		return ASS_STATUS_INVALID_PARAMETER;
	const void *external = ass_capsule_map(params->address, params->size);
	if (!external)
		return ASS_STATUS_ACCESS_DENIED;
	/* The payload authenticates before BEGIN. Bind only the signed data. */
	if (!ass_capsule_source_bind(source, external, params->size))
		return ASS_STATUS_SECURITY_VIOLATION;
	const uint32_t status = ass_capsule_begin(&transaction->plan, source,
		&platform->geometry, platform->installed_fmap_size, platform->store,
		platform->bios, image);
	if (status) {
		ass_capsule_source_close(source);
		return status;
	}
	params->transaction = ass_capsule_activate(transaction);
	/* The answer leaves the signature out. */
	*response = sizeof(*params);
	return ASS_STATUS_SUCCESS;
}

uint32_t ass_capsule_dispatch(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, struct ass_owner *owner,
	const struct ass_capsule_platform *platform, uint32_t command,
	void *data, size_t size, uint8_t *image, size_t *response)
{
	if (!transaction || !source || !owner || !platform)
		return ASS_STATUS_INVALID_PARAMETER;
	if (command == ASS_CMD_CAPSULE_INFO)
		return ass_capsule_info(&platform->geometry, data, size, response);
	/* Refuse programming once ReadyToBoot has been delivered. */
	if (owner->ready || owner->runtime) {
		ass_capsule_close(transaction, source);
		return ASS_STATUS_ACCESS_DENIED;
	}
	switch (command) {
	case ASS_CMD_CAPSULE_BEGIN:
		return ass_capsule_accept(transaction, source, platform, data, size, image,
			response);
	case ASS_CMD_CAPSULE_PROGRAM:
	case ASS_CMD_CAPSULE_CLOSE:
		return ass_capsule_continue(transaction, source, command, data, size, image);
	default:
		return ASS_STATUS_UNSUPPORTED;
	}
}
