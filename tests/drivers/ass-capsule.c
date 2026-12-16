/* SPDX-License-Identifier: GPL-2.0-only */

#include "ass_owner.h"
#include "ass_service.h"
#include <commonlib/bsd/fmap_serialized.h>
#include <commonlib/endian.h>
#include <stdlib.h>
#include <string.h>
#include <tests/test.h>

#include "ass_capsule.h"

static struct ass_capsule_source source;

static struct ass_owner owner;
static uint8_t block[ASS_CAPSULE_BLOCK_SIZE];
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
	INFO_REQUEST_SIZE = 20,
	CLOSE_REQUEST_SIZE = REQUEST_TRANSACTION + sizeof(uint32_t),
	PROGRAM_REQUEST_SIZE = REQUEST_BLOCK + sizeof(uint32_t),
};

enum {
	HEADER_SIZE = 32,
	MAP_SIZE = sizeof(struct fmap) + 2 * sizeof(struct fmap_area),
	FIXTURE_SIZE = HEADER_SIZE + sizeof(block) + sizeof(regions) + 8 + sizeof(uint64_t),
};

uint64_t ass_owner_get(struct ass_owner *unused_owner, const uint16_t *name,
	const void *guid, uint32_t *attributes, size_t *data_size, void *data)
{
	(void)unused_owner;
	(void)name;
	(void)guid;
	(void)attributes;
	(void)data_size;
	(void)data;
	return ASS_STATUS_NOT_FOUND;
}

static uint8_t *make_fixture(void)
{
	uint8_t *image = calloc(1, FIXTURE_SIZE);
	assert_true(image);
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

const void *ass_capsule_map(uint64_t address, size_t size)
{
	assert_true(size == FIXTURE_SIZE);
	return (const void *)(uintptr_t)address;
}

uint32_t ass_capsule_write(uint32_t offset, const struct ass_capsule_range *ranges,
	uint32_t count, uint8_t *image, uint32_t preflight)
{
	assert_true(source.bound && !offset && count == 1);
	assert_true(ranges[0].offset == expected->offset && ranges[0].size == expected->size);
	assert_true(!memcmp(image, FMAP_SIGNATURE, sizeof(FMAP_SIGNATURE) - 1));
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

	return ass_capsule_dispatch(transaction, &source, &owner, platform, request,
					   request_size, block, &response_size);
}

static void dispatch(uint8_t *image, const struct ass_capsule_range *target,
		     bool change_after_begin)
{
	uint8_t live[MAP_SIZE + 8] = { 0 };
	memcpy(live + 8, image + HEADER_SIZE, MAP_SIZE);
	if (target == &bios)
		live[8 + offsetof(struct fmap, areas[0].name)] = 'X';
	const struct ass_capsule_platform platform = {
		.geometry = { .flash_size = sizeof(block), .block_size = sizeof(block),
			      .installed_fmap = live },
		.installed_fmap_size = sizeof(live), .store = store, .bios = bios,
	};
	expected = target;
	preflights = writes = 0;
	struct ass_capsule_transaction transaction = { 0 };
	const size_t request_size = REQUEST_CMS + sizeof(signature);
	uint8_t *request = calloc(1, request_size);
	assert_true(request);
	write_le32(request + REQUEST_REVISION, 1);
	write_le32(request + REQUEST_COMMAND, ASS_CAPSULE_BEGIN);
	write_le64(request + REQUEST_ADDRESS, (uintptr_t)image);
	write_le32(request + REQUEST_SIZE, FIXTURE_SIZE);
	write_le32(request + REQUEST_HEADER_SIZE, HEADER_SIZE);
	write_le32(request + REQUEST_CMS_SIZE, sizeof(signature));
	memcpy(request + REQUEST_CMS, signature, sizeof(signature));

	if (target == &store) {
		uint8_t *manifest = image + HEADER_SIZE + sizeof(block);

		memcpy(manifest, "SMMSTORE", sizeof("SMMSTORE"));
		uint32_t status = send(&transaction, &platform, request, request_size);

		memcpy(manifest, regions, sizeof(regions));
		free(request);
		assert_int_equal(status, ass_wire_status(ASS_STATUS_WRITE_PROTECTED));
		assert_true(!transaction.active && !source.bound && !preflights && !writes);
		return;
	}
	assert_true(!send(&transaction, &platform, request, request_size));
	assert_true(preflights == 1 && !writes && source.bound);
	assert_true(transaction.active &&
	       read_le32(request + REQUEST_TRANSACTION) == transaction.active);
	if (change_after_begin)
		image[HEADER_SIZE + range.offset] ^= 1;

	write_le32(request + REQUEST_COMMAND, ASS_CAPSULE_PROGRAM);
	write_le32(request + REQUEST_BLOCK, 0);
	if (change_after_begin) {
		assert_true(send(&transaction, &platform, request, PROGRAM_REQUEST_SIZE));
		assert_true(!writes && !source.bound);
	} else {
		assert_true(!send(&transaction, &platform, request, PROGRAM_REQUEST_SIZE));
		assert_true(preflights == 1 && writes == 1);
	}
	ass_capsule_close(&transaction, &source);
	assert_true(!transaction.active && !source.bound);
	free(request);
}

/* After ReadyToBoot, an open capsule cannot be programmed or begun again. */
static void refuse_after_ready_to_boot(uint8_t *image)
{
	const struct ass_capsule_platform platform = {
		.geometry = { .flash_size = 2 * sizeof(block), .block_size = sizeof(block) },
	};
	struct ass_capsule_transaction transaction = { .active = 1 };
	uint8_t request[REQUEST_CMS + sizeof(signature)] = { 0 };

	const uint64_t denied = ASS_STATUS_ACCESS_DENIED;

	write_le32(request + REQUEST_REVISION, 1);
	owner.ready = true;
	writes = 0;
	const uint32_t commands[] = { ASS_CAPSULE_PROGRAM, ASS_CAPSULE_CLOSE };

	for (size_t i = 0; i < sizeof(commands) / sizeof(*commands); i++) {
		const size_t size = commands[i] == ASS_CAPSULE_CLOSE ?
			CLOSE_REQUEST_SIZE : PROGRAM_REQUEST_SIZE;

		transaction.active = 1;
		write_le32(request + REQUEST_TRANSACTION, 1);
		write_le32(request + REQUEST_COMMAND, commands[i]);
		assert_true(send(&transaction, &platform, request, size) ==
		       ((uint32_t)denied | (uint32_t)(denied >> 32 & (1U << 31))));
		assert_true(!writes && !transaction.active);
	}
	write_le32(request + REQUEST_TRANSACTION, 0);
	write_le32(request + REQUEST_COMMAND, ASS_CAPSULE_BEGIN);
	write_le64(request + REQUEST_ADDRESS, (uintptr_t)image);
	write_le32(request + REQUEST_SIZE, FIXTURE_SIZE);
	write_le32(request + REQUEST_HEADER_SIZE, HEADER_SIZE);
	write_le32(request + REQUEST_CMS_SIZE, sizeof(signature));
	memcpy(request + REQUEST_CMS, signature, sizeof(signature));
	assert_true(send(&transaction, &platform, request, sizeof(request)) ==
	       ((uint32_t)denied | (uint32_t)(denied >> 32 & (1U << 31))));
	assert_true(!transaction.active && !source.bound);

	memset(request, 0, INFO_REQUEST_SIZE);
	write_le32(request + REQUEST_REVISION, 1);
	write_le32(request + REQUEST_COMMAND, ASS_CAPSULE_INFO);
	assert_int_equal(send(&transaction, &platform, request, INFO_REQUEST_SIZE), 0);
	assert_int_equal(read_le32(request + 12), platform.geometry.flash_size);
	assert_int_equal(read_le32(request + 16), platform.geometry.block_size);
	owner.ready = false;
}

static uint8_t *image;

static void program(void **unused)
{
	dispatch(image, &range, false);
}

static void refuse_store_only(void **unused)
{
	dispatch(image, &store, false);
}

static void program_fallback(void **unused)
{
	dispatch(image, &bios, false);
}

static void source_changes_after_begin(void **unused)
{
	dispatch(image, &range, true);
}

static void after_ready_to_boot(void **unused)
{
	refuse_after_ready_to_boot(image);
}

static int setup(void **unused)
{
	image = make_fixture();
	return 0;
}

static int teardown(void **unused)
{
	free(image);
	return 0;
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(program),
		cmocka_unit_test(program_fallback),
		cmocka_unit_test(refuse_store_only),
		cmocka_unit_test(source_changes_after_begin),
		cmocka_unit_test(after_ready_to_boot),
	};

	return cb_run_group_tests(tests, setup, teardown);
}
