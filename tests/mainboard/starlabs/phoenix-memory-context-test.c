/* SPDX-License-Identifier: GPL-2.0-only */

#include <tests/test.h>
#define main coreboot_main
#include <mainboard/starlabs/phoenix/memory_context.c>
#undef main

struct memory_record {
	struct apob_base_header header;
	uint8_t entry[264];
};

static void init_record(struct memory_record *record, size_t entry_size)
{
	memset(record, 0, sizeof(*record));
	record->header.signature = APOB_SIGNATURE;
	record->header.size = sizeof(record->header) + entry_size;
	record->header.offset_of_first_entry = sizeof(record->header);
	write_le32(record->entry, 1);
	write_le32(record->entry + 4, 16);
	write_le32(record->entry + 12, entry_size);
	write_le32(record->entry + 48, 0x60);
}

static void normal_records(void **state)
{
	struct memory_record record;
	init_record(&record, 168);
	assert_true(valid_apob(&record.header, sizeof(record), sizeof(record)));
	init_record(&record, 264);
	assert_true(valid_apob(&record.header, sizeof(record), sizeof(record) + sizeof(uint64_t)));
}

static void rejected_records(void **state)
{
	struct memory_record record;
	init_record(&record, 168);
	assert_false(valid_apob(&record.header, sizeof(record), record.header.size));
	record.entry[168 - 20] = 1; /* DIMM change */
	assert_false(valid_apob(&record.header, sizeof(record), sizeof(record)));
	record.entry[168 - 20] = 0;
	record.entry[168 - 19] = 1; /* Recovery */
	assert_false(valid_apob(&record.header, sizeof(record), sizeof(record)));
	record.entry[168 - 19] = 0;
	write_le32(record.entry + 12, 264); /* Truncated declared entry */
	assert_false(valid_apob(&record.header, sizeof(record), sizeof(record)));
	init_record(&record, 168);
	assert_false(valid_apob(&record.header, record.header.size - 1, sizeof(record)));
}

static void saved_cache(void **state)
{
	struct memory_record record;
	uint8_t cache[sizeof(record) + 64 + sizeof(uint64_t)] = {0};

	init_record(&record, 264);
	memcpy(cache, &record, sizeof(record));
	write_le64(cache + sizeof(cache) - sizeof(uint64_t), xxh64(&record, record.header.size, 0));
	assert_true(saved_context_matches(&record.header, cache, sizeof(cache)));
	cache[0] ^= 1;
	assert_false(saved_context_matches(&record.header, cache, sizeof(cache)));
	cache[0] ^= 1;
	cache[sizeof(cache) - 1] ^= 1;
	assert_false(saved_context_matches(&record.header, cache, sizeof(cache)));
}

static void cmos_flags(void **state)
{
	assert_int_equal(saved_context_flags(0x91), 0x94);
	assert_int_equal(saved_context_flags(0xff), 0xfe);
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(normal_records),
		cmocka_unit_test(rejected_records),
		cmocka_unit_test(saved_cache),
		cmocka_unit_test(cmos_flags),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
