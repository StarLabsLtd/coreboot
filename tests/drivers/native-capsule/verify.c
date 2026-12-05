/* SPDX-License-Identifier: GPL-2.0-only */

#include <assert.h>
#include <boot/authvar_owner.h>
#include <boot/payload_mm_authvar_service.h>
#include <commonlib/bsd/fmap_serialized.h>
#include <commonlib/endian.h>
#include <stdlib.h>
#include <string.h>

#include "native_capsule.h"
#include "native_capsule_source.h"

static struct ass_capsule_source source;

static struct authvar_owner owner;
static uint8_t block[ASS_CAPSULE_SOURCE_BLOCK];
static const char regions[][16] = { "TEST" };
static const struct ass_capsule_range range = { 4096, 4096 };
static const struct ass_capsule_range store = { 8192, 4096 };
static size_t preflights, writes;
static const struct ass_capsule_range bios = { 0, sizeof(block) };
static const struct ass_capsule_range *expected;

/* A capsule request: revision, command and transaction, then its payload. */
enum {
	REQUEST_REVISION = 0,
	REQUEST_COMMAND = 4,
	REQUEST_TRANSACTION = 8,
	REQUEST_ADDRESS = 12,
	REQUEST_BLOCK = 12,
	REQUEST_SIZE = 20,
	REQUEST_HEADER_SIZE = 24,
	REQUEST_CMS_SIZE = 28,
	REQUEST_CMS = 32,
	PROGRAM_REQUEST_SIZE = REQUEST_BLOCK + sizeof(uint32_t),
};

enum {
	HEADER_SIZE = 32,
	MAP_SIZE = sizeof(struct fmap) + 2 * sizeof(struct fmap_area),
	FIXTURE_SIZE = HEADER_SIZE + sizeof(block) + sizeof(regions) + 8 + sizeof(uint64_t),
};

uint64_t authvar_owner_get(struct authvar_owner *unused_owner, const uint16_t *name,
	const void *guid, uint32_t *attributes, size_t *data_size, void *data)
{
	(void)unused_owner;
	(void)name;
	(void)guid;
	(void)attributes;
	(void)data_size;
	(void)data;
	return PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND;
}

static uint8_t *make_fixture(void)
{
	uint8_t *image = calloc(1, FIXTURE_SIZE);
	assert(image);
	memcpy(image, "MSS1", 4);
	write_le32(image + 4, HEADER_SIZE);
	write_le32(image + 8, 1);
	struct fmap *map = (void *)(image + HEADER_SIZE);
	memcpy(map->signature, FMAP_SIGNATURE, sizeof(map->signature));
	map->ver_major = FMAP_VER_MAJOR;
	map->ver_minor = FMAP_VER_MINOR;
	write_le32(&map->size, sizeof(block));
	write_le16(&map->nareas, 2);
	write_le32(&map->areas[0].offset, range.offset);
	write_le32(&map->areas[0].size, range.size);
	memcpy(map->areas[0].name, regions[0], sizeof(regions[0]));
	write_le32(&map->areas[1].offset, store.offset);
	write_le32(&map->areas[1].size, store.size);
	memcpy(map->areas[1].name, "SMMSTORE", sizeof("SMMSTORE"));
	uint8_t *manifest = image + HEADER_SIZE + sizeof(block);
	memcpy(manifest, regions, sizeof(regions));
	memcpy(manifest + sizeof(regions), "RMAP\001\000\001\000", 8);
	return image;
}

static const void *map_source(uint64_t address, size_t size)
{
	assert(size == FIXTURE_SIZE);
	return (const void *)(uintptr_t)address;
}

static uint32_t program_block(uint32_t offset, const struct efi_capsule_range *ranges,
	uint32_t count, uint8_t *image, uint32_t preflight)
{
	assert(source.bound && !offset && count == 1);
	assert(ranges[0].offset == expected->offset && ranges[0].size == expected->size);
	assert(!memcmp(image, FMAP_SIGNATURE, sizeof(FMAP_SIGNATURE) - 1));
	if (preflight)
		preflights++;
	else
		writes++;
	return 0;
}

/* The payload sends a signature; ASS does not look at it. */
static const uint8_t signature[] = { 0xa5, 0xa5, 0xa5, 0xa5 };

static uint32_t send(struct ass_capsule_transaction *transaction,
	const struct ass_capsule_platform *platform, uint8_t *request, size_t request_size)
{
	size_t response_size = 0;

	return ass_native_capsule_dispatch(transaction, &source, &owner, platform, request,
					   request_size, block, &response_size);
}

static void dispatch(uint8_t *image, bool fallback, bool change_after_begin)
{
	uint8_t live[MAP_SIZE + 8] = { 0 };
	memcpy(live + 8, image + HEADER_SIZE, MAP_SIZE);
	if (fallback)
		live[8 + offsetof(struct fmap, areas[0].name)] = 'X';
	const struct ass_capsule_platform platform = {
		.geometry = { .flash_size = sizeof(block), .block_size = sizeof(block),
			      .installed_fmap = live },
		.installed_fmap_size = sizeof(live), .store = store, .bios = bios,
		.map_source = map_source, .program = program_block,
	};
	expected = fallback ? &bios : &range;
	preflights = writes = 0;
	struct ass_capsule_transaction transaction = { 0 };
	const size_t request_size = REQUEST_CMS + sizeof(signature);
	uint8_t *request = calloc(1, request_size);
	assert(request);
	write_le32(request + REQUEST_REVISION, 1);
	write_le32(request + REQUEST_COMMAND, ASS_CAPSULE_BEGIN);
	write_le64(request + REQUEST_ADDRESS, (uintptr_t)image);
	write_le32(request + REQUEST_SIZE, FIXTURE_SIZE);
	write_le32(request + REQUEST_HEADER_SIZE, HEADER_SIZE);
	write_le32(request + REQUEST_CMS_SIZE, sizeof(signature));
	memcpy(request + REQUEST_CMS, signature, sizeof(signature));

	assert(!send(&transaction, &platform, request, request_size));
	assert(preflights == 1 && !writes && source.bound);
	assert(transaction.active &&
	       read_le32(request + REQUEST_TRANSACTION) == transaction.active);
	if (change_after_begin)
		image[HEADER_SIZE + range.offset] ^= 1;

	write_le32(request + REQUEST_COMMAND, ASS_CAPSULE_PROGRAM);
	write_le32(request + REQUEST_BLOCK, 0);
	if (change_after_begin) {
		assert(send(&transaction, &platform, request, PROGRAM_REQUEST_SIZE));
		assert(!writes && !source.bound);
	} else {
		assert(!send(&transaction, &platform, request, PROGRAM_REQUEST_SIZE));
		assert(preflights == 1 && writes == 1);
	}
	ass_native_capsule_close(&transaction, &source);
	assert(!transaction.active && !source.bound);
	free(request);
}

/* After ReadyToBoot, an open capsule cannot be programmed or begun again. */
static void refuse_after_ready_to_boot(uint8_t *image)
{
	const struct ass_capsule_platform platform = {
		.geometry = { .flash_size = sizeof(block), .block_size = sizeof(block) },
		.map_source = map_source, .program = program_block,
	};
	struct ass_capsule_transaction transaction = { .active = 1 };
	uint8_t request[REQUEST_CMS + sizeof(signature)] = { 0 };

	const uint64_t denied = PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED;

	write_le32(request + REQUEST_REVISION, 1);
	owner.ready = true;
	writes = 0;
	const uint32_t commands[] = { ASS_CAPSULE_PROGRAM, ASS_CAPSULE_CLOSE };

	for (size_t i = 0; i < sizeof(commands) / sizeof(*commands); i++) {
		transaction.active = 1;
		write_le32(request + REQUEST_TRANSACTION, 1);
		write_le32(request + REQUEST_COMMAND, commands[i]);
		assert(send(&transaction, &platform, request, PROGRAM_REQUEST_SIZE) ==
		       ((uint32_t)denied | (uint32_t)(denied >> 32 & (1U << 31))));
		assert(!writes && !transaction.active);
	}
	write_le32(request + REQUEST_TRANSACTION, 0);
	write_le32(request + REQUEST_COMMAND, ASS_CAPSULE_BEGIN);
	write_le64(request + REQUEST_ADDRESS, (uintptr_t)image);
	write_le32(request + REQUEST_SIZE, FIXTURE_SIZE);
	write_le32(request + REQUEST_HEADER_SIZE, HEADER_SIZE);
	write_le32(request + REQUEST_CMS_SIZE, sizeof(signature));
	memcpy(request + REQUEST_CMS, signature, sizeof(signature));
	assert(send(&transaction, &platform, request, sizeof(request)) ==
	       ((uint32_t)denied | (uint32_t)(denied >> 32 & (1U << 31))));
	assert(!transaction.active && !source.bound);
	owner.ready = false;
}

int main(void)
{
	uint8_t *image = make_fixture();

	dispatch(image, false, false);
	dispatch(image, true, false);
	dispatch(image, false, true);
	refuse_after_ready_to_boot(image);
	free(image);
	return 0;
}
