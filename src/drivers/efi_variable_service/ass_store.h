/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_STORE_H
#define ASS_STORE_H

#include <commonlib/helpers.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <types.h>

#include "ass_service.h"

#define ASS_STORE_HEADER_SIZE 28U
#define ASS_RECORD_HEADER_SIZE 60U
#define ASS_STATE_ERASED 0xffU
#define ASS_STATE_IN_DELETED_TRANSITION 0xfeU
#define ASS_STATE_DELETED 0xfdU
#define ASS_STATE_HEADER_VALID_ONLY 0x7fU
#define ASS_STATE_ADDED 0x3fU
#define ASS_STATE_ADDED_IN_DELETED_TRANSITION \
	(ASS_STATE_ADDED & \
	 ASS_STATE_IN_DELETED_TRANSITION)
#define ASS_STATE_ADDED_DELETED \
	(ASS_STATE_ADDED & ASS_STATE_DELETED)
#define ASS_STATE_TRANSITION_DELETED \
	(ASS_STATE_ADDED_IN_DELETED_TRANSITION & \
	 ASS_STATE_DELETED)
#define ASS_STORE_DEFAULT_MAX_SIZE (16U * 1024U * 1024U)
/* Fixed MM allowed names within its 64 KiB variable record limit. */
#define ASS_STORE_DEFAULT_MAX_NAME_SIZE 0x10000U
#define ASS_STORE_DEFAULT_MAX_DATA_SIZE (1024U * 1024U)
#define ASS_STORE_DEFAULT_MAX_RECORDS 4096U

struct ass_store_limits {
	uint32_t maximum_store_size;
	uint32_t maximum_name_size;
	uint32_t maximum_data_size;
	uint32_t maximum_records;
};

struct ass_store_entry {
	uint32_t record_offset;
	uint32_t name_offset;
	uint32_t name_size;
	uint32_t data_offset;
	uint32_t data_size;
	uint32_t attributes;
	uint8_t vendor_guid[16];
};

/* Views borrow an index and its backing bank until the owner mutates the bank. */
struct ass_store_index {
	const uint8_t *store;
	uint32_t store_size;
	uint32_t used_size;
	uint32_t dirty_tail_offset;
	uint32_t record_count;
	uint32_t entry_count;
	struct ass_store_entry *entries;
	uint32_t entry_capacity;
	uint32_t maximum_name_size;
	uint32_t maximum_data_size;
	uint32_t maximum_records;
};

/* The caller supplies aligned entries, separate from the image and index. */
enum cb_err ass_store_scan(
	struct ass_store_index *index, const void *store,
	size_t buffer_size, const struct ass_store_limits *limits);
/* Check policy limits on an index populated by the scanner. */
bool ass_store_index_valid(
	const struct ass_store_index *index);
const struct ass_store_entry *ass_store_find(
	const struct ass_store_index *index,
	const uint8_t vendor_guid[16], const void *name, size_t name_size);
/* The entry, when present, comes from this scanned bank. */
static inline const void *ass_store_data(
	const struct ass_store_index *index,
	const struct ass_store_entry *entry)
{
	return entry ? index->store + entry->data_offset : NULL;
}

enum ass_format_result {
	ASS_FORMAT_OK = 0,
	ASS_FORMAT_DONE = 1,
	ASS_FORMAT_MALFORMED = 2,
};

struct ass_auth2_view {
	uint8_t timestamp[16];
	uint16_t certificate_revision;
	uint16_t certificate_type;
	uint8_t certificate_guid[16];
	struct ass_span pkcs7;
	struct ass_span payload;
};

/*
 * Decode only the bounded EFI_VARIABLE_AUTHENTICATION_2 envelope. EDK2 does
 * not require a particular WIN_CERTIFICATE revision, so neither does this
 * parser. No digest, signature, trust or replay decision is made here.
 */
enum ass_format_result ass_auth2_parse(
	const void *data, size_t size, struct ass_auth2_view *view);

/* Match EDK2's signed-path reserved-field and certificate metadata checks. */
bool ass_auth2_metadata_valid(
	const struct ass_auth2_view *view);

/*
 * Accept a calendar timestamp or the all-zero initialization timestamp.
 * Check this before writing a record the store scanner will read.
 */
bool ass_timestamp_valid(const uint8_t timestamp[16]);

struct ass_signature_list_cursor {
	const uint8_t *next;
	size_t remaining;
};

struct ass_signature_list_view {
	uint8_t type_guid[16];
	struct ass_span header;
	struct ass_span signatures;
	uint32_t signature_size;
	uint32_t signature_count;
};

bool ass_signature_list_begin(
	struct ass_signature_list_cursor *cursor,
	const void *data, size_t size);
enum ass_format_result ass_signature_list_next(
	struct ass_signature_list_cursor *cursor,
	struct ass_signature_list_view *view);

uint32_t ass_find_stale(const struct ass_store_index *index,
	const struct ass_store_entry *winner, uint8_t *candidate);

#endif
