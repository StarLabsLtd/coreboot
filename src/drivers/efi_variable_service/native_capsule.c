/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/authvar_owner.h>
#include <boot/payload_mm_authvar_service.h>
#include <commonlib/bsd/fmap_serialized.h>
#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <string.h>

#include "native_capsule.h"
#include "native_capsule_source.h"

struct capsule_geometry_reply {
	uint32_t flash_size;
	uint32_t block_size;
	uint32_t floor;
} __packed;

#define CAPSULE_LAYOUT_MISMATCH (PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT | 25U)

struct ass_capsule_wire_request {
	uint32_t revision;
	uint32_t command;
	uint32_t transaction;
};

static bool capsule_wire_payload(void *message, size_t size,
	struct ass_capsule_wire_request *request, uint8_t **payload, size_t *payload_size)
{
	const uint8_t *bytes = message;

	if (!message || size < sizeof(*request))
		return false;
	request->revision = read_le32(bytes);
	request->command = read_le32(bytes + 4);
	request->transaction = read_le32(bytes + 8);
	if (request->revision != 1)
		return false;
	*payload = (uint8_t *)message + sizeof(*request);
	*payload_size = size - sizeof(*request);
	return true;
}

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

static uint64_t find_fmap(struct ass_capsule_source *source,
	const struct ass_capsule_geometry *geometry, uint8_t *scratch, size_t size,
	struct ass_capsule_range *fmap)
{
	const size_t step = ASS_CAPSULE_SOURCE_BLOCK - sizeof(struct fmap) + 1;

	/* Overlap reads so a header crossing a scratch boundary is still visible. */
	for (size_t offset = 0; offset + sizeof(struct fmap) <= size; offset += step) {
		const size_t remaining = size - offset;
		const size_t bytes = MIN(remaining, ASS_CAPSULE_SOURCE_BLOCK);

		if (!read_fmap(geometry, source, offset, scratch, bytes))
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		for (size_t i = 0; i <= bytes - sizeof(struct fmap); i++) {
			const struct fmap *map = (const void *)(scratch + i);
			const size_t length = fmap_table_size(map,
				MIN(remaining - i, ASS_CAPSULE_SOURCE_BLOCK), geometry->flash_size);

			if (length) {
				*fmap = (struct ass_capsule_range) { offset + i, length };
				return 0;
			}
		}
	}
	return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
}

static uint64_t find_fmap_range(const struct ass_capsule_geometry *geometry,
	struct ass_capsule_source *source, struct ass_capsule_range fmap, const char *name,
	struct ass_capsule_range *range)
{
	struct fmap map;

	if (!read_fmap(geometry, source, fmap.offset, &map, sizeof(map)))
		return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
	const uint16_t count = read_le16(&map.nareas);
	if (fmap_table_size(&map, fmap.size, geometry->flash_size) != fmap.size)
		return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;

	range->size = 0;
	for (size_t i = 0; i < count; i++) {
		struct fmap_area area;

		if (!read_fmap(geometry, source, fmap.offset + sizeof(map) + i * sizeof(area),
		    &area, sizeof(area)))
			return PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		if (strncmp((const char *)area.name, name, sizeof(area.name)))
			continue;
		const uint64_t base = read_le64(&map.base);
		const uint32_t offset = read_le32(&area.offset);
		const uint32_t size = read_le32(&area.size);

		if (range->size || base >= geometry->flash_size ||
		    offset > geometry->flash_size - base || !size ||
		    size > geometry->flash_size - base - offset)
			return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
		*range = (struct ass_capsule_range) { base + offset, size };
	}
	return range->size ? 0 : PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
}

static uint64_t select_ranges(struct ass_capsule_plan *plan, struct ass_capsule_source *source,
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
		return PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
	if (manifest_size < sizeof(footer))
		return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
	if (!ass_capsule_source_read(source, source->size - sizeof(uint64_t) - sizeof(footer),
	    &footer, sizeof(footer)))
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	const size_t entries = read_le16(footer.count);
	if (memcmp(footer.signature, "RMAP", sizeof(footer.signature)) ||
	    read_le16(footer.revision) != 1 || !entries || entries > ARRAY_SIZE(names) ||
	    entries * 16 != manifest_size - sizeof(footer))
		return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
	for (size_t i = 0; i < entries; i++) {
		char *name = names[i];
		struct ass_capsule_range incoming, installed;

		if (!ass_capsule_source_read(source, start + i * 16, name, 16))
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		name[16] = '\0';
		const size_t length = strlen(name);

		if (!length)
			return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
		for (size_t j = 0; j < 16; j++)
			if (j < length ? name[j] <= ' ' || name[j] > '~' : name[j])
				return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
		for (size_t j = 0; j < i; j++)
			if (!strcmp(names[j], name))
				return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;

		if (find_fmap_range(geometry, source, image_fmap, name, &incoming))
			return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
		uint64_t status = 0;
		if (!strcmp(name, "BIOS"))
			installed = bios;
		else
			status = find_fmap_range(geometry, NULL, live_fmap, name, &installed);
		if (status && status != PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND)
			return status;
		if (status || installed.offset != incoming.offset || installed.size != incoming.size)
			layout_changed = true;
		plan->ranges[i] = (struct efi_capsule_range) { incoming.offset, incoming.size };
	}
	if (layout_changed)
		return CAPSULE_LAYOUT_MISMATCH;

	plan->count = entries;
	return 0;
}

static uint64_t ass_native_capsule_target(struct ass_capsule_source *source,
	const struct ass_capsule_geometry *geometry, uint32_t image_offset, uint32_t floor)
{
	struct capsule_signed_header header;

	if (!source || !geometry || !geometry->flash_size ||
	    source->size < geometry->flash_size ||
	    source->size - geometry->flash_size < sizeof(header) + sizeof(uint64_t) ||
	    source->size - geometry->flash_size > ASS_CAPSULE_SOURCE_BLOCK ||
	    !ass_capsule_source_read(source, 0, &header, sizeof(header)))
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	if (memcmp(header.signature, "MSS1", sizeof(header.signature)) ||
	    read_le32(header.header_size) != sizeof(header) || image_offset != sizeof(header))
		return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
	if (memcmp(header.image_guid, geometry->image_guid, sizeof(header.image_guid)))
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	const uint32_t version = read_le32(header.version);
	if (version < MAX(floor, geometry->compiled_floor) || read_le32(header.floor) > version)
		return PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT | 25U; /* EFI_INCOMPATIBLE_VERSION */
	return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
}

static uint64_t process_block(const struct ass_capsule_plan *plan,
	struct ass_capsule_source *source, uint32_t block, uint8_t *image,
	ass_capsule_program_fn *program, bool preflight)
{
	const size_t offset = (size_t)block * ASS_CAPSULE_SOURCE_BLOCK;

	for (size_t i = 0; i < plan->count; i++) {
		const struct efi_capsule_range *range = &plan->ranges[i];

		if (offset >= range->offset + range->size ||
		    range->offset >= offset + ASS_CAPSULE_SOURCE_BLOCK)
			continue;
		if (!ass_capsule_source_read(source, sizeof(struct capsule_signed_header) + offset,
		    image, ASS_CAPSULE_SOURCE_BLOCK))
			return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
		return program(offset, plan->ranges, plan->count, image, preflight) ?
			PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR : PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	}
	return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
}

static uint64_t check_bios_range(struct ass_capsule_source *source, uint32_t flash_size,
	struct ass_capsule_range bios)
{
	const size_t prefix = sizeof(struct capsule_signed_header);
	uint8_t descriptor[8], region[4];

	if (!bios.size || bios.offset >= flash_size || bios.size > flash_size - bios.offset)
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	if (!ass_capsule_source_read(source, prefix + 0x10, descriptor, sizeof(descriptor)))
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	if (read_le32(descriptor) != 0x0ff0a55a)
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;

	/* FLMAP0 points to a 16-byte-aligned region table. BIOS is entry one. */
	const size_t offset = ((read_le32(descriptor + 4) >> 16) & 0xff) * 16 + 4;
	if (!ass_capsule_source_read(source, prefix + offset, region, sizeof(region)))
		return PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION;
	const uint32_t flreg = read_le32(region);
	const uint32_t base = flreg & 0x7fff;
	const uint32_t limit = (flreg >> 16) & 0x7fff;
	const uint32_t start = base << 12;
	const uint32_t end = (limit + 1) << 12;

	/* Without usable descriptor geometry, use the installed BIOS window. */
	if (base == 0x7fff || !limit || limit < base || end > flash_size)
		return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	if (start != bios.offset || end - start != bios.size)
		return CAPSULE_LAYOUT_MISMATCH;
	return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
}

uint64_t ass_native_capsule_begin(struct ass_capsule_plan *plan,
	struct ass_capsule_source *source,
	const struct ass_capsule_geometry *geometry, size_t installed_size,
	struct ass_capsule_range store, struct ass_capsule_range bios, uint32_t floor,
	uint8_t *image, ass_capsule_program_fn *program)
{
	const size_t prefix = sizeof(struct capsule_signed_header);
	struct ass_capsule_plan candidate = { 0 };
	struct ass_capsule_range installed, incoming;

	if (!plan || !source || !source->authorized || !geometry || !geometry->installed_fmap ||
	    !image || !program ||
	    geometry->block_size != ASS_CAPSULE_SOURCE_BLOCK ||
	    geometry->flash_size % geometry->block_size)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	uint64_t status = ass_native_capsule_target(source, geometry, prefix, floor);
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
		return PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA;
	status = find_fmap_range(geometry, source, candidate_fmap, "SMMSTORE", &incoming);
	if (status || incoming.offset != store.offset || incoming.size != store.size)
		return CAPSULE_LAYOUT_MISMATCH;

	status = select_ranges(&candidate, source, geometry, installed_fmap, candidate_fmap, bios);
	if (status == PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND || status == CAPSULE_LAYOUT_MISMATCH) {
		status = check_bios_range(source, geometry->flash_size, bios);
		if (status)
			return status;
		candidate.ranges[0] = (struct efi_capsule_range) { bios.offset, bios.size };
		candidate.count = 1;
	} else if (status) {
		return status;
	}

	candidate.blocks = geometry->flash_size / geometry->block_size;
	for (uint32_t block = 0; block < candidate.blocks; block++) {
		status = process_block(&candidate, source, block, image, program, true);
		if (status)
			return status;
	}
	*plan = candidate;
	return PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
}

uint64_t ass_native_capsule_program(struct ass_capsule_plan *plan,
	struct ass_capsule_source *source, uint32_t block, uint8_t *image,
	ass_capsule_program_fn *program)
{
	if (!plan || !source || !source->authorized || !image || !program ||
	    block != plan->next || block >= plan->blocks)
		return PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED;
	uint64_t status = process_block(plan, source, block, image, program, false);
	if (status) {
		plan->blocks = 0;
		ass_capsule_source_close(source);
	} else {
		plan->next++;
	}
	return status;
}

uint32_t ass_native_capsule_activate(struct ass_capsule_transaction *transaction)
{
	if (transaction->active || !transaction->plan.blocks)
		return 0;
	if (++transaction->last == 0)
		transaction->last++;
	transaction->active = transaction->last;
	return transaction->active;
}

void ass_native_capsule_close(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source)
{
	ass_capsule_source_close(source);
	transaction->plan.blocks = 0;
	transaction->active = 0;
}

static uint32_t capsule_result(uint64_t status)
{
	return (uint32_t)status | ((status >> 32) & (1U << 31));
}

uint32_t ass_native_capsule_continue(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, void *message, size_t size, uint8_t *image,
	ass_capsule_program_fn *program)
{
	struct ass_capsule_wire_request request;
	uint8_t *payload;
	size_t payload_size;
	uint64_t status;

	if (!transaction || !source ||
	    !capsule_wire_payload(message, size, &request, &payload, &payload_size))
		return 0x80000002U;
	if (!request.transaction || request.transaction != transaction->active) {
		status = PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED;
	} else if (request.command == ASS_CAPSULE_CLOSE && !payload_size) {
		ass_native_capsule_close(transaction, source);
		status = PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS;
	} else if (request.command == ASS_CAPSULE_PROGRAM && payload_size == sizeof(uint32_t)) {
		status = ass_native_capsule_program(&transaction->plan, source, read_le32(payload),
			image, program);
	} else {
		status = PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	}
	return capsule_result(status);
}

static uint64_t legacy_floor(struct authvar_owner *owner,
	const uint8_t image_guid[16], uint32_t compiled_floor, uint32_t *floor)
{
	const uint16_t name[] = u"FmpLsv";
	uint8_t value[sizeof(uint32_t)];
	size_t size = sizeof(value);
	uint32_t attributes;
	uint64_t status = authvar_owner_get(owner, name, image_guid, &attributes, &size, value);

	if (status == PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND) {
		*floor = compiled_floor;
		return 0;
	}
	if (status)
		return status;
	if (!(attributes & PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE) || size != sizeof(value))
		return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;
	*floor = MAX(compiled_floor, read_le32(value));
	return 0;
}

static uint64_t capsule_floor(struct authvar_owner *owner, const uint8_t image_guid[16],
	uint32_t compiled_floor, uint32_t *floor, bool repair_metadata)
{
	/* FMP controller state persists as four validity bytes and four LE32 values. */
	uint8_t state[20];
	size_t size = sizeof(state);
	uint32_t stored_floor = compiled_floor;
	uint32_t attributes;

	if (!owner || !image_guid || !floor)
		return PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	if (owner->runtime)
		return PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED;
	uint64_t status = authvar_owner_get(owner, u"FmpState", image_guid,
		&attributes, &size, state);
	if (!status) {
		const bool valid_record = (attributes & PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE) &&
			size == sizeof(state);

		if (valid_record && state[1])
			stored_floor = MAX(stored_floor, read_le32(state + 8));
		if (valid_record && state[0] <= 1 && state[1] <= 1 &&
		    state[2] <= 1 && state[3] <= 1) {
			*floor = stored_floor;
			return 0;
		}
		if (!repair_metadata)
			return PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED;
	} else if (status != PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND &&
		   !(repair_metadata && status == PAYLOAD_MM_AUTHVAR_STATUS_BUFFER_TOO_SMALL)) {
		return status;
	}

	status = legacy_floor(owner, image_guid, stored_floor, floor);
	if (repair_metadata && (status == PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED ||
	    status == PAYLOAD_MM_AUTHVAR_STATUS_BUFFER_TOO_SMALL)) {
		*floor = stored_floor;
		return 0;
	}
	return status;
}

uint64_t ass_native_capsule_floor(struct authvar_owner *owner,
	const uint8_t image_guid[16], uint32_t compiled_floor, uint32_t *floor)
{
	return capsule_floor(owner, image_guid, compiled_floor, floor, false);
}

uint64_t ass_native_capsule_boot_floor(struct authvar_owner *owner,
	const uint8_t image_guid[16], uint32_t compiled_floor, uint32_t *floor, bool repair_metadata)
{
	/* EDK2 repairs FMP metadata after SMM starts. Capsule admission still requires
	 * valid metadata, and must never drop a recoverable floor observed at boot. */
	return capsule_floor(owner, image_guid, compiled_floor, floor, repair_metadata);
}

static uint32_t ass_native_capsule_info(struct authvar_owner *owner,
	const struct ass_capsule_geometry *geometry, void *message, size_t size)
{
	struct ass_capsule_wire_request request;
	uint8_t *payload;
	size_t payload_size;
	uint64_t status = PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER;
	uint32_t floor;

	if (!owner || !geometry || !message || size < sizeof(request))
		return 0x80000002U;
	const uint32_t revision = read_le32(message);
	if (revision != 1)
		return 0x80000003U;
	if (!capsule_wire_payload(message, size, &request, &payload, &payload_size))
		return 0x80000002U;
	if (request.command != ASS_CAPSULE_INFO) {
		status = PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED;
	} else if (!request.transaction && payload_size == sizeof(struct capsule_geometry_reply) &&
		   geometry->block_size && geometry->flash_size &&
		   !(geometry->flash_size % geometry->block_size)) {
		status = ass_native_capsule_floor(owner, geometry->image_guid,
			geometry->compiled_floor, &floor);
		if (status == PAYLOAD_MM_AUTHVAR_STATUS_SUCCESS) {
			write_le32(payload, geometry->flash_size);
			write_le32(payload + 4, geometry->block_size);
			write_le32(payload + 8, floor);
		}
	}
	return capsule_result(status);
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

uint32_t ass_native_capsule_dispatch(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, struct authvar_owner *owner,
	struct payload_mm_crypto_owner *crypto, const struct ass_capsule_platform *platform,
	void *message, size_t size, uint8_t *image, size_t *response_size)
{
	struct ass_capsule_wire_request request;
	uint8_t *payload;
	size_t payload_size;
	uint32_t floor;

	if (!transaction || !source || !owner || !platform ||
	    !capsule_wire_payload(message, size, &request, &payload, &payload_size))
		return 0x80000002U;
	if (request.command == ASS_CAPSULE_BEGIN) {
		if (payload_size <= 20 || read_le32(payload + 16) != payload_size - 20 ||
		    request.transaction)
			return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER);
		/* A compact reply with no token lets the caller release its source. */
		*response_size = payload - (uint8_t *)message + 20;
	}
	if (request.command == ASS_CAPSULE_INFO || request.command == ASS_CAPSULE_BEGIN) {
		const uint64_t status = ass_native_capsule_floor(owner,
			platform->geometry.image_guid, platform->geometry.compiled_floor, &floor);
		if (status)
			return capsule_result(status);
		transaction->floor = MAX(transaction->floor, floor);
	}
	if (request.command == ASS_CAPSULE_INFO) {
		struct ass_capsule_geometry geometry = platform->geometry;

		geometry.compiled_floor = transaction->floor;
		return ass_native_capsule_info(owner, &geometry, message, size);
	}
	if (request.command == ASS_CAPSULE_CLOSE)
		return ass_native_capsule_continue(transaction, source, message, size,
			image, platform->program);
	if (owner->runtime)
		return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED);
	if (request.command == ASS_CAPSULE_PROGRAM)
		return ass_native_capsule_continue(transaction, source, message, size,
			image, platform->program);
	if (request.command != ASS_CAPSULE_BEGIN)
		return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_UNSUPPORTED);
	if (transaction->active)
		return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED);
	if (read_le32(payload + 12) != sizeof(struct capsule_signed_header) ||
	    !platform->map_source)
		return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER);

	const uint32_t signed_size = read_le32(payload + 8);
	if (signed_size <= platform->geometry.flash_size ||
	    signed_size - platform->geometry.flash_size > ASS_CAPSULE_SOURCE_BLOCK)
		return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_INVALID_PARAMETER);
	const void *external = platform->map_source(read_le64(payload), signed_size);
	if (!external)
		return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED);
	const struct payload_mm_crypto_span cms = {
		.data = payload + 20, .size = payload_size - 20,
	};
	if (ass_capsule_source_verify(source, crypto, external, signed_size, &cms, platform->root)
	    != PAYLOAD_MM_VERIFY_OK)
		return capsule_result(PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION);
	uint64_t status = ass_native_capsule_begin(&transaction->plan, source, &platform->geometry,
		platform->installed_fmap_size, platform->store, platform->bios, transaction->floor, image,
		platform->program);
	if (status)
		ass_capsule_source_close(source);
	else
		write_le32((uint8_t *)message + 8, ass_native_capsule_activate(transaction));
	return capsule_result(status);
}
