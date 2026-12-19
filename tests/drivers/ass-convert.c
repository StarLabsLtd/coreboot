/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <drivers/efi/efivars.h>

#include "ass/flash.h"

#define NV_BS (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS)
#define RECORDS 100

/* What an EDK2 build with this block size writes. The headers are 100 bytes. */
static uint32_t block_size;
static bool authenticated;
static size_t used;

static const EFI_GUID guid = { 0x11223344, 0x5566, 0x7788, { 1, 2, 3, 4, 5, 6, 7, 8 } };

static void put_headers(uint8_t *store)
{
	static const uint8_t volume[] = {
		0x8d, 0x2b, 0xf1, 0xff, 0x96, 0x76, 0x8b, 0x4c,
		0xa9, 0x85, 0x27, 0x47, 0x07, 0x5b, 0x4f, 0x50,
	};
	static const uint8_t signed_store[] = {
		0x78, 0x2c, 0xf3, 0xaa, 0x7b, 0x94, 0x9a, 0x43,
		0xa1, 0x80, 0x2e, 0x14, 0x4e, 0xc3, 0x77, 0x92,
	};
	static const uint8_t plain_store[] = {
		0x16, 0x36, 0xcf, 0xdd, 0x75, 0x32, 0x64, 0x41,
		0x98, 0xb6, 0xfe, 0x85, 0x70, 0x7f, 0xfe, 0x7d,
	};
	uint16_t checksum = 0;

	memset(store, 0, 72);
	memcpy(store + 16, volume, sizeof(volume));
	write_le64(store + 32, FLASH_SIZE);
	memcpy(store + 40, "_FVH", 4);
	write_le32(store + 44, 0x4feff);
	write_le16(store + 48, 72);
	store[55] = 2;
	write_le32(store + 56, FLASH_SIZE / block_size);
	write_le32(store + 60, block_size);
	for (size_t i = 0; i < 72; i += 2)
		checksum += read_le16(store + i);
	write_le16(store + 50, -checksum);

	memcpy(store + 72, authenticated ? signed_store : plain_store, 16);
	write_le32(store + 88, ASS_BANK_SIZE - block_size - 72);
	store[92] = 0x5a;
	store[93] = 0xfe;
	memset(store + 94, 0, 6);
}

static void put(uint8_t *store, const void *vendor, const void *name, size_t name_size,
		const void *data, size_t data_size, uint32_t attributes, uint8_t state)
{
	const uint8_t time[16] = { 0xe8, 0x07, 1, 1 };
	const size_t header = authenticated ? 60 : 32;

	efi_record_format_header(store + used, authenticated, attributes, name_size, data_size,
				 vendor, authenticated ? time : NULL);
	store[used + 2] = state;
	memcpy(store + used + header, name, name_size);
	memcpy(store + used + header + name_size, data, data_size);
	used = ALIGN_UP(used + header + name_size + data_size, 4);
}

static void put_known(uint8_t *store, enum ass_known known, uint32_t attributes, uint8_t data)
{
	const struct ass_known_name *name = &ass_known_names[known];

	put(store, &name->guid, name->name, name->name_size, &data, 1, attributes, VAR_ADDED);
}

/* A store with a variable of every kind, and RECORDS more numbered from first */
static void put_store(uint8_t *store, uint8_t first)
{
	static const EFI_GUID cert_db = { 0xd9bee56e, 0x75dc, 0x49d9,
		{ 0xb4, 0xd7, 0xb5, 0x34, 0x21, 0x0f, 0x63, 0x7a } };

	memset(store, 0xff, ASS_BANK_SIZE - block_size);
	put_headers(store);
	used = EFI_FV_PREFIX_SIZE;
	if (authenticated) {
		put_known(store, ASS_PK, ASS_KEY_ATTRIBUTES, 0x11);
		put_known(store, ASS_DB, ASS_KEY_ATTRIBUTES, 0x22);
	}
	put_known(store, ASS_CUSTOM_MODE, NV_BS, 1);
	put_known(store, ASS_VENDOR_KEYS, NV_BS, 1);
	put_known(store, ASS_SECURE_BOOT_ENABLE, NV_BS, 0);
	put(store, &cert_db, u"certdb", sizeof(u"certdb"), "", 1, NV_BS, VAR_ADDED);

	/* Replaced, being replaced with and without its new value, unfinished, and deleted. */
	put(store, &guid, u"One", sizeof(u"One"), "\x01", 1, NV_BS,
	    VAR_ADDED & VAR_IN_DELETED_TRANSITION & VAR_DELETED);
	put(store, &guid, u"One", sizeof(u"One"), "\x02", 1, NV_BS,
	    VAR_ADDED & VAR_IN_DELETED_TRANSITION);
	put(store, &guid, u"One", sizeof(u"One"), "\x03", 1, NV_BS, VAR_ADDED);
	/* Of two interrupted copies, the later value survives. */
	put(store, &guid, u"Two", sizeof(u"Two"), "\x07", 1, NV_BS,
	    VAR_ADDED & VAR_IN_DELETED_TRANSITION);
	put(store, &guid, u"Two", sizeof(u"Two"), "\x04", 1, NV_BS,
	    VAR_ADDED & VAR_IN_DELETED_TRANSITION);
	/* An unsupported signed record must not hide the last usable copy. */
	put(store, &guid, u"Two", sizeof(u"Two"), "\x08", 1,
	    NV_BS | EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS,
	    VAR_ADDED & VAR_IN_DELETED_TRANSITION);
	put(store, &guid, u"Two", sizeof(u"Two"), "\x05", 1, NV_BS, VAR_HEADER_VALID_ONLY);
	put(store, &guid, u"Three", sizeof(u"Three"), "\x06", 1, NV_BS,
	    VAR_ADDED & VAR_DELETED);

	for (unsigned int i = 0; i < RECORDS; i++) {
		const uint16_t name[] = { 'N', 'A' + i / 26, 'A' + i % 26, 0 };
		uint8_t data[40];

		memset(data, first + i, sizeof(data));
		put(store, &guid, name, sizeof(name), data, sizeof(data), NV_BS, VAR_ADDED);
	}
}

static int find(const void *vendor, const void *name, size_t name_size)
{
	struct ass_var var;

	if (!ass_store_find(&owner.stored, vendor, name, name_size, &var))
		return -1;
	return *(const uint8_t *)var.data;
}

static int find_known(enum ass_known known)
{
	const struct ass_known_name *name = &ass_known_names[known];

	return find(&name->guid, name->name, name->name_size);
}

static void assert_converted(uint8_t first)
{
	struct ass_var var;
	size_t offset = 0;
	unsigned int count = 0;

	if (authenticated) {
		assert_int_equal(find_known(ASS_PK), 0x11);
		assert_int_equal(find_known(ASS_DB), 0x22);
		assert_true(ass_store_find_known(&owner.stored, ASS_DB, &var));
		assert_int_equal(var.timestamp[0], 0xe8);
		assert_int_equal(var.attributes, ASS_KEY_ATTRIBUTES);
	}
	assert_int_equal(find_known(ASS_SECURE_BOOT_ENABLE), 0);
	assert_int_equal(find(&guid, u"One", sizeof(u"One")), 3);
	assert_int_equal(find(&guid, u"Two", sizeof(u"Two")), 4);
	for (unsigned int i = 0; i < RECORDS; i++) {
		const uint16_t name[] = { 'N', 'A' + i / 26, 'A' + i % 26, 0 };

		assert_int_equal(find(&guid, name, sizeof(name)), (uint8_t)(first + i));
	}
	/* No other variables */
	while (ass_store_next(&owner.stored, &offset, &var))
		count++;
	assert_int_equal(count, RECORDS + 3 + (authenticated ? 2 : 0));
}

/*
 * Boot once cleanly, then cut power in each flash cycle of that boot, and three times in
 * random cycles of its recovery.
 */
static void convert_with_cuts(uint8_t first)
{
	static uint8_t before[FLASH_SIZE];
	size_t last;

	memcpy(before, flash, sizeof(flash));
	power_on(0);
	assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
	last = cycles;
	boot();
	assert_converted(first);

	for (size_t cut = 1; cut <= last; cut++) {
		memcpy(flash, before, sizeof(flash));
		power_on(cut);
		ass_open(&region, &workspace);
		assert_true(powered_off);
		for (unsigned int again = 0; again < 3; again++) {
			power_on(1 + random32() % last);
			ass_open(&region, &workspace);
		}
		boot();
		assert_converted(first);
	}
}

static const uint32_t block_sizes[] = { 4 * KiB, 64 * KiB };

static void ordinary_store(void **unused)
{
	for (unsigned int i = 0; i < 4; i++) {
		block_size = block_sizes[i / 2];
		authenticated = i % 2;
		blank_flash(NULL);
		put_store(flash, 1);
		convert_with_cuts(1);
	}
}

/* Put the queue entry for a write of the whole store after the store. */
static uint8_t *put_queue(uint8_t state)
{
	static const uint8_t queue_guid[] = {
		0x2b, 0x29, 0x58, 0x9e, 0x68, 0x7c, 0x7d, 0x49,
		0xa0, 0xce, 0x65, 0x00, 0xfd, 0x9f, 0x1b, 0x95,
	};
	uint8_t *queue = flash + ASS_BANK_SIZE - block_size;

	memcpy(queue, queue_guid, sizeof(queue_guid));
	queue[20] = 0xfe;
	/* An earlier write that finished. */
	memset(queue + 32, 0, 80);
	queue[32] = 0xf8;
	write_le64(queue + 32 + 24, 1);
	queue[72] = 0xf9;
	queue += 112;
	memset(queue, 0, 80);
	queue[0] = 0xfc;
	write_le64(queue + 24, 1);
	queue[40] = state;
	write_le64(queue + 40 + 16, 72);
	write_le64(queue + 40 + 24, ASS_BANK_SIZE - block_size - 72);
	return queue + 40;
}

/* EDK2 was replacing the whole store when it lost power. */
static void interrupted_store(void **unused)
{
	for (size_t i = 0; i < ARRAY_SIZE(block_sizes); i++) {
		block_size = block_sizes[i];
		authenticated = true;

		/* The new store is not complete, so the old one counts. */
		blank_flash(NULL);
		put_store(flash, 1);
		put_store(flash + ASS_BANK_SIZE, 50);
		memset(flash + ASS_BANK_SIZE + 4000, 0xff, 1000);
		put_queue(0xff);
		convert_with_cuts(1);

		/* The new store is complete, and the old one is partly overwritten. */
		blank_flash(NULL);
		put_store(flash, 1);
		put_store(flash + ASS_BANK_SIZE, 50);
		memset(flash, 0xff, 4000);
		put_queue(0xfd);
		convert_with_cuts(50);

		/* All of it was copied, and only the queue does not say so. */
		blank_flash(NULL);
		put_store(flash, 50);
		put_store(flash + ASS_BANK_SIZE, 50);
		put_queue(0xfd);
		convert_with_cuts(50);

		/* The copy is done, and variables were written since. */
		blank_flash(NULL);
		put_store(flash, 1);
		put_store(flash + ASS_BANK_SIZE, 50);
		put_queue(0xf9);
		convert_with_cuts(1);
	}
}

/* Damage anywhere must not lead outside the store. */
static void damaged_store(void **unused)
{
	static uint8_t before[FLASH_SIZE];

	block_size = 4 * KiB;
	authenticated = true;
	blank_flash(NULL);
	put_store(flash, 1);
	put_store(flash + ASS_BANK_SIZE, 50);
	put_queue(0xfd);
	memcpy(before, flash, sizeof(flash));
	for (unsigned int i = 0; i < 5000; i++) {
		memcpy(flash, before, sizeof(flash));
		for (unsigned int j = 0; j <= i % 3; j++) {
			const size_t where = random32() % 1200;

			flash[where < 1000 ? where : ASS_BANK_SIZE - block_size + where - 1000] =
				random32();
			flash[ASS_BANK_SIZE + random32() % 1000] = random32();
		}
		power_on(0);
		if (ass_open(&region, &workspace) == CB_SUCCESS)
			assert_int_equal(start_owner(), ASS_STATUS_SUCCESS);
		else
			assert_true(CONFIG(SECURITY_FAIL_CLOSED));
	}
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(ordinary_store),
		cmocka_unit_test(interrupted_store),
		cmocka_unit_test(damaged_store),
	};

	return cb_run_group_tests(tests, NULL, NULL);
}
