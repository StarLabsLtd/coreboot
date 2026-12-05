/* SPDX-License-Identifier: GPL-2.0-only */

#include <assert.h>
#include <boot/authvar_owner.h>
#include <boot/payload_mm_authvar_service.h>
#include <commonlib/bsd/fmap_serialized.h>
#include <commonlib/endian.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto.h"
#include "native_capsule.h"
#include "native_capsule_source.h"

static struct payload_mm_crypto_owner crypto;
static struct ass_capsule_source source;

static struct authvar_owner owner;
static uint8_t block[ASS_CAPSULE_SOURCE_BLOCK];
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

static void make_fixture(const char *path)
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
	FILE *file = fopen(path, "wb");
	assert(file && fwrite(image, 1, FIXTURE_SIZE, file) == FIXTURE_SIZE);
	assert(!fclose(file));
	free(image);
}

static const void *map_source(uint64_t address, size_t size)
{
	assert(size == FIXTURE_SIZE);
	return (const void *)(uintptr_t)address;
}

static uint32_t program_block(uint32_t offset, const struct efi_capsule_range *ranges,
	uint32_t count, uint8_t *image, uint32_t preflight)
{
	assert(source.authorized && !offset && count == 1);
	assert(ranges[0].offset == expected->offset && ranges[0].size == expected->size);
	assert(!memcmp(image, FMAP_SIGNATURE, sizeof(FMAP_SIGNATURE) - 1));
	if (preflight)
		preflights++;
	else
		writes++;
	return 0;
}

static void verify_dispatch(const struct payload_mm_crypto_span *cms,
	const struct payload_mm_crypto_span *anchor, uint8_t *image, size_t size, bool valid,
	bool fallback)
{
	uint8_t live[MAP_SIZE + 8] = { 0 };
	memcpy(live + 8, image + HEADER_SIZE, MAP_SIZE);
	if (fallback)
		live[8 + offsetof(struct fmap, areas[0].name)] = 'X';
	const struct ass_capsule_platform platform = {
		.geometry = { .flash_size = sizeof(block), .block_size = sizeof(block),
			      .installed_fmap = live },
		.installed_fmap_size = sizeof(live), .store = store, .bios = bios,
		.root = anchor, .map_source = map_source, .program = program_block,
	};
	expected = fallback ? &bios : &range;
	preflights = writes = 0;
	struct ass_capsule_transaction transaction = { 0 };
	size_t response_size = 0;
	const size_t request_size = 32 + cms->size;
	uint8_t *request = calloc(1, request_size);
	assert(request && size == FIXTURE_SIZE);
	write_le32(request, 1);
	write_le32(request + 4, ASS_CAPSULE_BEGIN);
	write_le64(request + 12, (uintptr_t)image);
	write_le32(request + 20, size);
	write_le32(request + 24, HEADER_SIZE);
	write_le32(request + 28, cms->size);
	memcpy(request + 32, cms->data, cms->size);

	if (valid)
		image[size - 1] ^= 1;
	assert(ass_native_capsule_dispatch(&transaction, &source, &owner, &crypto,
		&platform, request, request_size, block, &response_size) == 0x8000001a);
	assert(!read_le32(request + 8) && !transaction.active && !source.authorized);
	assert(!preflights && !writes);
	if (!valid) {
		free(request);
		return;
	}
	image[size - 1] ^= 1;
	assert(!ass_native_capsule_dispatch(&transaction, &source, &owner, &crypto,
		&platform, request, request_size, block, &response_size));
	assert(preflights == 1 && !writes && source.authorized);
	assert(transaction.active && read_le32(request + 8) == transaction.active);

	write_le32(request + 4, ASS_CAPSULE_PROGRAM);
	write_le32(request + 12, 0);
	assert(!ass_native_capsule_dispatch(&transaction, &source, &owner, &crypto,
		&platform, request, 16, block, &response_size));
	assert(preflights == 1 && writes == 1);
	ass_native_capsule_close(&transaction, &source);
	assert(!transaction.active && !source.authorized);
	free(request);
}

static size_t load(const char *path, uint8_t **data)
{
	FILE *file = fopen(path, "rb");
	assert(file && !fseek(file, 0, SEEK_END));
	const long length = ftell(file);
	assert(length > 0 && !fseek(file, 0, SEEK_SET));
	const size_t size = length;
	*data = malloc(size);
	assert(*data && fread(*data, 1, size, file) == size);
	fclose(file);
	return size;
}

int main(int argc, char **argv)
{
	assert(argc == 3 || argc == 4 || (argc == 5 && !strcmp(argv[4], "reject")));
	if (argc == 3) {
		if (!strcmp(argv[1], "fixture")) {
			make_fixture(argv[2]);
		} else {
			uint8_t *certificate;

			assert(!strcmp(argv[1], "reject-anchor"));
			const size_t size = load(argv[2], &certificate);
			const struct payload_mm_crypto_span anchor = { certificate, size };

			assert(!payload_mm_capsule_anchor_valid(&crypto, &anchor));
			free(certificate);
		}
		return 0;
	}

	uint8_t *image, *signature, *certificate;
	const size_t size = load(argv[1], &image);
	const size_t signature_size = load(argv[2], &signature);
	const size_t certificate_size = load(argv[3], &certificate);
	const struct payload_mm_crypto_span cms = { signature, signature_size };
	const struct payload_mm_crypto_span anchor = { certificate, certificate_size };

	assert(payload_mm_capsule_anchor_valid(&crypto, &anchor));
	verify_dispatch(&cms, &anchor, image, size, argc == 4, false);
	if (argc == 4)
		verify_dispatch(&cms, &anchor, image, size, true, true);
	free(certificate);
	free(signature);
	free(image);
	return 0;
}
