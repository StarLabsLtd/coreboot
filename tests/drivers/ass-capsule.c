/* SPDX-License-Identifier: GPL-2.0-only */

#include "ass_owner.h"
#include <commonlib/bsd/fmap_serialized.h>
#include <commonlib/endian.h>
#include <efi_variable_service.h>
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

enum {
	HEADER_SIZE = 32,
	MAP_SIZE = sizeof(struct fmap) + 2 * sizeof(struct fmap_area),
	FIXTURE_SIZE = HEADER_SIZE + sizeof(block) + sizeof(regions) + 8 + sizeof(uint64_t),
};

uint32_t ass_owner_get(struct ass_owner *unused_owner, const uint16_t *name,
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

bool efi_variable_service_soc_image_bios_region(const uint8_t *image, size_t size,
						struct region *bios)
{
	/* The fixture has no flash descriptor. */
	return false;
}

uint32_t ass_capsule_write(uint32_t offset, const struct ass_capsule_range *ranges,
	uint32_t count, uint8_t *image, bool preflight)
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
	const struct ass_capsule_platform *platform, uint32_t command, void *params,
	size_t size)
{
	size_t response = 0;

	return ass_capsule_dispatch(transaction, &source, &owner, platform, command, params,
				    size, block, &response);
}

/* A BEGIN request for the fixture, with its signature after the parameters. */
struct begin_request {
	struct ass_params_capsule_begin params;
	uint8_t signature[sizeof(signature)];
};

static struct begin_request begin_request(const uint8_t *image)
{
	struct begin_request request = {
		.params = {
			.address = (uintptr_t)image, .size = FIXTURE_SIZE,
			.header_size = HEADER_SIZE, .signature_size = sizeof(signature),
		},
	};

	memcpy(request.signature, signature, sizeof(signature));
	return request;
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
	struct begin_request begin = begin_request(image);

	if (target == &store) {
		uint8_t *manifest = image + HEADER_SIZE + sizeof(block);

		memcpy(manifest, "SMMSTORE", sizeof("SMMSTORE"));
		uint32_t status = send(&transaction, &platform, ASS_CMD_CAPSULE_BEGIN, &begin,
				       sizeof(begin));

		memcpy(manifest, regions, sizeof(regions));
		assert_int_equal(status, ASS_STATUS_WRITE_PROTECTED);
		assert_true(!transaction.active && !source.bound && !preflights && !writes);
		return;
	}
	assert_true(!send(&transaction, &platform, ASS_CMD_CAPSULE_BEGIN, &begin,
			  sizeof(begin)));
	assert_true(preflights == 1 && !writes && source.bound);
	assert_true(transaction.active && begin.params.transaction == transaction.active);
	if (change_after_begin)
		image[HEADER_SIZE + range.offset] ^= 1;

	struct ass_params_capsule_program program = { .transaction = transaction.active };

	if (change_after_begin) {
		assert_true(send(&transaction, &platform, ASS_CMD_CAPSULE_PROGRAM, &program,
				 sizeof(program)));
		assert_true(!writes && !source.bound);
	} else {
		assert_true(!send(&transaction, &platform, ASS_CMD_CAPSULE_PROGRAM, &program,
				  sizeof(program)));
		assert_true(preflights == 1 && writes == 1);
	}
	ass_capsule_close(&transaction, &source);
	assert_true(!transaction.active && !source.bound);
}

/* After ReadyToBoot, an open capsule cannot be programmed or begun again. */
static void refuse_after_ready_to_boot(uint8_t *image)
{
	const struct ass_capsule_platform platform = {
		.geometry = { .flash_size = 2 * sizeof(block), .block_size = sizeof(block) },
	};
	struct ass_capsule_transaction transaction = { .active = 1 };
	struct ass_params_capsule_program program = { .transaction = 1 };
	struct ass_params_capsule_close close = { .transaction = 1 };
	struct begin_request begin = begin_request(image);
	struct ass_params_capsule_info info = { 0 };

	owner.ready = true;
	writes = 0;
	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_PROGRAM, &program,
			      sizeof(program)), ASS_STATUS_ACCESS_DENIED);
	assert_true(!writes && !transaction.active);
	transaction.active = 1;
	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_CLOSE, &close,
			      sizeof(close)), ASS_STATUS_ACCESS_DENIED);
	assert_true(!writes && !transaction.active);
	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_BEGIN, &begin,
			      sizeof(begin)), ASS_STATUS_ACCESS_DENIED);
	assert_true(!transaction.active && !source.bound);

	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_INFO, &info,
			      sizeof(info)), 0);
	assert_int_equal(info.flash_size, platform.geometry.flash_size);
	assert_int_equal(info.block_size, platform.geometry.block_size);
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
