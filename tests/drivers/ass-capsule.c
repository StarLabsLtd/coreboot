/* SPDX-License-Identifier: GPL-2.0-only */

#include "ass_owner.h"
#include <commonlib/bsd/fmap_serialized.h>
#include <commonlib/endian.h>
#include <efi_variable_service.h>
#include <stdlib.h>
#include <string.h>
#include <tests/test.h>

#include "ass_capsule.h"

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

bool ass_soc_image_bios_region(const uint8_t *image, struct region *bios)
{
	/* The fixture has no flash descriptor. */
	return false;
}

uint32_t ass_capsule_write(uint32_t offset, const struct ass_capsule_range *ranges,
	uint32_t count, uint8_t *image, bool preflight)
{
	assert_true(!offset && count == 1);
	assert_true(ranges[0].offset == expected->offset && ranges[0].size == expected->size);
	assert_true(!memcmp(image, FMAP_SIGNATURE, sizeof(FMAP_SIGNATURE) - 1));
	if (preflight)
		preflights++;
	else
		writes++;
	return 0;
}

static uint32_t send(struct ass_capsule_transaction *transaction,
	const struct ass_capsule_platform *platform, uint32_t command, void *params,
	size_t size)
{
	size_t response = 0;

	return ass_capsule_dispatch(transaction, &owner, platform, command, params, size,
				    block, &response);
}

/* A BEGIN request for the fixture. */
static struct ass_params_capsule_begin begin_request(const uint8_t *image)
{
	return (struct ass_params_capsule_begin) {
		.address = (uintptr_t)image, .size = FIXTURE_SIZE, .header_size = HEADER_SIZE,
	};
}

static void dispatch(uint8_t *image, const struct ass_capsule_range *target)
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
	struct ass_params_capsule_begin begin = begin_request(image);

	if (target == &store) {
		uint8_t *manifest = image + HEADER_SIZE + sizeof(block);

		memcpy(manifest, "SMMSTORE", sizeof("SMMSTORE"));
		uint32_t status = send(&transaction, &platform, ASS_CMD_CAPSULE_BEGIN, &begin,
				       sizeof(begin));

		memcpy(manifest, regions, sizeof(regions));
		assert_int_equal(status, ASS_STATUS_WRITE_PROTECTED);
		assert_true(!transaction.active && !preflights && !writes);
		return;
	}
	assert_true(!send(&transaction, &platform, ASS_CMD_CAPSULE_BEGIN, &begin,
			  sizeof(begin)));
	assert_true(preflights == 1 && !writes);
	assert_true(transaction.active && begin.transaction == transaction.active);

	struct ass_params_capsule_program program = { .transaction = transaction.active };

	assert_true(!send(&transaction, &platform, ASS_CMD_CAPSULE_PROGRAM, &program,
			  sizeof(program)));
	assert_true(preflights == 1 && writes == 1);

	struct ass_params_capsule_close close = { .transaction = transaction.active };

	assert_true(!send(&transaction, &platform, ASS_CMD_CAPSULE_CLOSE, &close,
			  sizeof(close)));
	assert_true(!transaction.active);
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
	struct ass_params_capsule_begin begin = begin_request(image);
	struct ass_params_capsule_info info = { 0 };

	owner.ready = true;
	writes = 0;
	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_PROGRAM, &program,
			      sizeof(program)), ASS_STATUS_ACCESS_DENIED);
	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_CLOSE, &close,
			      sizeof(close)), ASS_STATUS_ACCESS_DENIED);
	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_BEGIN, &begin,
			      sizeof(begin)), ASS_STATUS_ACCESS_DENIED);
	assert_true(!writes);

	assert_int_equal(send(&transaction, &platform, ASS_CMD_CAPSULE_INFO, &info,
			      sizeof(info)), 0);
	assert_int_equal(info.flash_size, platform.geometry.flash_size);
	assert_int_equal(info.block_size, platform.geometry.block_size);
	owner.ready = false;
}

static uint8_t *image;

static void refuse_store_only(void **unused)
{
	dispatch(image, &store);
}

static void program_fallback(void **unused)
{
	dispatch(image, &bios);
}

static void program_region(void **unused)
{
	dispatch(image, &range);
}

static void after_ready_to_boot(void **unused)
{
	refuse_after_ready_to_boot(image);
}

/* A block is written whole, so whatever lies beside the selected range has to survive. */
static void program_block(void **unused)
{
	static uint8_t flash[2 * sizeof(block)], old[sizeof(flash)], readback[sizeof(block)];
	static struct mem_region_device device;
	const struct ass_capsule_range part = { sizeof(block) / 2, sizeof(block) };
	const size_t half = sizeof(block) / 2;

	mem_region_device_rw_init(&device, flash, sizeof(flash));
	memset(flash, 0x11, sizeof(flash));
	memcpy(old, flash, sizeof(flash));

	memset(block, 0x22, sizeof(block));
	assert_int_equal(ass_capsule_program_block(&device.rdev, sizeof(block),
		&part, 1, block, readback, false), CB_ERR);
	assert_memory_equal(flash, old, sizeof(flash));

	memset(block, 0x22, sizeof(block));
	assert_int_equal(ass_capsule_program_block(&device.rdev, sizeof(block),
		&part, 1, block, readback, true), CB_SUCCESS);
	memset(old + sizeof(block), 0x22, half);
	assert_memory_equal(flash, old, sizeof(flash));

	/* The range already holds the data, so this needs no erase. */
	memset(block, 0x22, sizeof(block));
	assert_int_equal(ass_capsule_program_block(&device.rdev, sizeof(block),
		&part, 1, block, readback, false), CB_SUCCESS);
	assert_memory_equal(flash, old, sizeof(flash));
}

static void capsule_address(void **unused)
{
	const struct {
		uint64_t address;
		size_t size;
		bool allowed;
	} cases[] = {
		{ 1 * MiB, 1 * MiB, true },
		{ 1 * MiB, 0, false },
		{ 1 * MiB - 1, 1 * MiB, false },
		{ 7 * MiB, 1 * MiB, true },
		{ 7 * MiB, 1 * MiB + 1, false },
		{ 8 * MiB, 1, false },
		{ 3 * MiB, 1 * MiB, true },
		{ 3 * MiB, 1 * MiB + 1, false },
		{ 4 * MiB, 1, false },
		{ 5 * MiB - 1, 1, false },
		{ 5 * MiB, 1, true },
		{ 4ULL * GiB + 1 * MiB, 1, false },
		{ UINT64_MAX, 2, false },
	};

	/* RAM from 1 to 8 MiB with the mailbox from 4 to 5 MiB. */
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++)
		assert_int_equal(ass_capsule_source_in_ram(cases[i].address, cases[i].size,
			1 * MiB, 8 * MiB, 4 * MiB, 1 * MiB), cases[i].allowed);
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
		cmocka_unit_test(program_fallback),
		cmocka_unit_test(refuse_store_only),
		cmocka_unit_test(program_region),
		cmocka_unit_test(program_block),
		cmocka_unit_test(capsule_address),
		cmocka_unit_test(after_ready_to_boot),
	};

	return cb_run_group_tests(tests, setup, teardown);
}
