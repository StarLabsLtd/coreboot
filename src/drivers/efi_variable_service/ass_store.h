/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_STORE_H
#define ASS_STORE_H

#include <commonlib/helpers.h>
#include <limits.h>
#include <types.h>
#include <Uefi/UefiBaseType.h>
#include <Uefi/UefiMultiPhase.h>
#include <Guid/ImageAuthentication.h>
#include <Guid/VariableFormat.h>

/*
 * The words this driver uses:
 *
 * store      An EDK2 authenticated variable store. One is in flash, and a
 *            second in SMRAM holds the volatile variables.
 * record     One variable in a store: header, name and data.
 * bank       One of two SMRAM copies of a store. One is active; a change
 *            is built in the other and then becomes the active one.
 * index      The records found by scanning a bank, one entry per variable.
 * candidate  The inactive bank while a change is built in it.
 * owner      The state of both stores: banks, indexes and modes.
 * view       What a reader may see of both stores in the current phase.
 * workspace  In ftw.c and media.c, the flash block holding EDK2's
 *            fault-tolerant write queue. In owner.c, the SMRAM the banks
 *            and index entries are laid out in.
 * phase      How far boot has gone: boot, ReadyToBoot or runtime.
 */

/* EFI_STATUS values as the mailbox returns them: 32 bits, bit 31 marks an error. */
#define ASS_STATUS_ERROR_BIT (1U << 31)
#define ASS_STATUS_SUCCESS 0U
#define ASS_STATUS_INVALID_PARAMETER (ASS_STATUS_ERROR_BIT | 2U)
#define ASS_STATUS_UNSUPPORTED (ASS_STATUS_ERROR_BIT | 3U)
#define ASS_STATUS_BUFFER_TOO_SMALL (ASS_STATUS_ERROR_BIT | 5U)
#define ASS_STATUS_DEVICE_ERROR (ASS_STATUS_ERROR_BIT | 7U)
#define ASS_STATUS_WRITE_PROTECTED (ASS_STATUS_ERROR_BIT | 8U)
#define ASS_STATUS_OUT_OF_RESOURCES (ASS_STATUS_ERROR_BIT | 9U)
#define ASS_STATUS_VOLUME_CORRUPTED (ASS_STATUS_ERROR_BIT | 10U)
#define ASS_STATUS_NOT_FOUND (ASS_STATUS_ERROR_BIT | 14U)
#define ASS_STATUS_ACCESS_DENIED (ASS_STATUS_ERROR_BIT | 15U)
#define ASS_STATUS_ALREADY_STARTED (ASS_STATUS_ERROR_BIT | 20U)
#define ASS_STATUS_SECURITY_VIOLATION (ASS_STATUS_ERROR_BIT | 26U)
#define ASS_STATUS_COMPROMISED_DATA (ASS_STATUS_ERROR_BIT | 33U)

/* The attributes a variable may be stored with. */
#define ASS_ATTR_SUPPORTED \
	(EFI_VARIABLE_NON_VOLATILE | \
	 EFI_VARIABLE_BOOTSERVICE_ACCESS | \
	 EFI_VARIABLE_RUNTIME_ACCESS | \
	 EFI_VARIABLE_HARDWARE_ERROR_RECORD | \
	 EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS | \
	 EFI_VARIABLE_APPEND_WRITE)

static inline bool ass_status_error(uint32_t status)
{
	return (status & ASS_STATUS_ERROR_BIT) != 0;
}

static inline bool ass_range_valid(const void *data, size_t size)
{
	return size == 0U ||
		(data && (uintptr_t)data <= UINTPTR_MAX - size);
}

static inline bool ass_bytes_are(const uint8_t *bytes, size_t size, uint8_t value)
{
	while (size--)
		if (*bytes++ != value)
			return false;
	return true;
}

/* Also accepts the empty UTF-16 string on GET and enumeration input. */
static inline bool ass_name_valid(const void *name, size_t size)
{
	const uint8_t *bytes = name;

	if (!ass_range_valid(name, size) || size < 2 || size > UINT32_MAX ||
	    (size & 1) || bytes[size - 2] || bytes[size - 1])
		return false;
	for (size_t i = 0; i < size - 2; i += 2)
		if (!bytes[i] && !bytes[i + 1])
			return false;
	return true;
}

struct ass_span {
	const uint8_t *data;
	size_t size;
};

#define ASS_STORE_HEADER_SIZE 28U
#define ASS_RECORD_HEADER_SIZE 60U
#define ASS_STATE_ERASED 0xffU
/* EDK2 clears state bits one step at a time, so these values also occur. */
#define ASS_STATE_ADDED_IN_DELETED_TRANSITION \
	(VAR_ADDED & \
	 VAR_IN_DELETED_TRANSITION)
#define ASS_STATE_ADDED_DELETED \
	(VAR_ADDED & VAR_DELETED)
#define ASS_STATE_TRANSITION_DELETED \
	(ASS_STATE_ADDED_IN_DELETED_TRANSITION & \
	 VAR_DELETED)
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
	/* The bank holds records that only a repack removes. */
	bool repack;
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

/* The timestamp of an authenticated record follows its 16-byte header prefix. */
static inline const uint8_t *ass_store_timestamp(const struct ass_store_index *index,
	const struct ass_store_entry *entry)
{
	return index->store + entry->record_offset + 16;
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

struct ass_record_descriptor {
	u8 vendor_guid[16];
	const void *name;
	size_t name_size;
	u32 attributes;
	u8 timestamp[16];
};

#define ASS_WRITE_MAX_STEPS 6U

enum ass_write_action {
	ASS_WRITE_NOOP,
	ASS_WRITE_DELETE,
	ASS_WRITE_TAIL_APPEND,
	ASS_WRITE_RECLAIM,
};

enum ass_write_step_kind {
	ASS_WRITE_STATE,
	ASS_WRITE_RECORD,
};

struct ass_write_step {
	enum ass_write_step_kind kind;
	/* Offset from the start of the variable store. */
	uint32_t offset;
	uint32_t size;
	uint8_t expected_state;
	uint8_t new_state;
};

struct ass_write_plan {
	enum ass_write_action action;
	/* Offset from the start of the variable store. */
	uint32_t record_offset;
	uint32_t record_size;
	uint32_t step_count;
	struct ass_write_step steps[ASS_WRITE_MAX_STEPS];
};

struct ass_policy_request {
	uint32_t attributes;
	uint8_t vendor_guid[16];
	const void *name;
	size_t name_size;
	const void *data;
	size_t data_size;
};

/* Bind an internal request to one of the existing fixed mode-key identities. */
bool ass_mode_request(uint32_t key,
	struct ass_policy_request *request);

extern const uint8_t ass_global_guid[16];
extern const uint8_t ass_image_guid[16];

/* The variables ASS knows by name. Both enums index the one table in names.c. */
enum ass_target {
	ASS_TARGET_PRIVATE,
	ASS_TARGET_PK,
	ASS_TARGET_KEK,
	ASS_TARGET_DB,
	ASS_TARGET_DBX,
	ASS_TARGET_DBT,
};

enum ass_mode_key {
	ASS_MODE_KEY_PK = ASS_TARGET_PK,
	ASS_MODE_KEY_SECURE_BOOT_ENABLE = ASS_TARGET_DBT + 1,
	ASS_MODE_KEY_VENDOR_KEYS_NV,
	ASS_MODE_KEY_CUSTOM_MODE,
};

enum ass_target ass_route_key_target(
	const uint8_t vendor_guid[16], const void *name, size_t name_size);
const struct ass_store_entry *ass_key_find(
	const struct ass_store_index *index, uint32_t key);

/* Initialized from an immutable scanner index for the lifetime of one owner call. */
struct ass_view {
	const struct ass_store_index *persistent, *ram;
	uint8_t volatile_modes;
	bool at_runtime;
};

/* A borrowed immutable variable value. */
struct ass_view_value {
	const uint8_t *vendor_guid;
	const void *name;
	const void *data;
	uint32_t name_size;
	uint32_t data_size;
	uint32_t attributes;
};

struct ass_query_result {
	uint64_t maximum_storage;
	uint64_t remaining_storage;
	uint64_t maximum_variable;
};

enum cb_err ass_view_init(struct ass_view *view,
	const struct ass_store_index *persistent,
	uint8_t volatile_modes, bool at_runtime);
/* Owner supplies checked keys and private result storage. */
bool ass_view_get(const struct ass_view *view,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	struct ass_view_value *value);
uint32_t ass_view_get_next(const struct ass_view *view,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	struct ass_view_value *value);
uint32_t ass_view_query(const struct ass_view *view,
	uint32_t attributes,
	struct ass_query_result *result);

/* Shared with SET policy so the synthetic identities cannot drift. */
bool ass_view_key_reserved(const uint8_t vendor_guid[16],
	const void *name, size_t name_size);

#define ASS_CERTDB_ATTRIBUTES (EFI_VARIABLE_NON_VOLATILE | \
	EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS | \
	EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS)

extern const uint8_t ass_certdb_guid[16];
extern const uint16_t ass_certdb_name[sizeof(u"certdb") / sizeof(uint16_t)];

enum ass_certdb_result {
	ASS_CERTDB_OK = 0,
	ASS_CERTDB_INVALID,
	ASS_CERTDB_MALFORMED,
	ASS_CERTDB_NOT_FOUND,
	ASS_CERTDB_EXISTS,
	ASS_CERTDB_NO_SPACE,
};

enum ass_certdb_operation {
	ASS_CERTDB_ADD = 0,
	ASS_CERTDB_REMOVE,
};

/* Rebuild a validated certdb, retaining only bindings with live time-auth variables. */
enum ass_certdb_result ass_certdb_prune(
	const struct ass_store_index *index, const void *source,
	size_t source_size, void *output, size_t output_capacity, size_t *output_size);

/*
 * Find the signer binding for a variable in a certdb in the format of EDK2
 * SecurityPkg/Library/AuthVariableLib/AuthService.c. name is UTF-16LE without
 * the trailing NUL. Nothing is written on failure.
 */
enum ass_certdb_result ass_certdb_find(
	const void *source, size_t source_size, const uint8_t vendor_guid[16],
	const void *name, size_t name_size,
	struct ass_span *binding);

/* Build a certdb with one binding added or removed. Nothing is written on failure. */
enum ass_certdb_result ass_certdb_compose(
	const void *source, size_t source_size,
	enum ass_certdb_operation operation,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	const void *binding, size_t binding_size,
	void *output, size_t output_capacity, size_t *output_size);

uint32_t ass_find_stale(const struct ass_store_index *index,
	const struct ass_store_entry *winner, uint8_t *candidate);

/* Offsets in the scanner index include the format's checked record bounds. */
static inline size_t ass_entry_record_size(
	const struct ass_store_entry *entry)
{
	return ALIGN_UP((size_t)entry->data_offset + entry->data_size, 4) -
		entry->record_offset;
}

bool ass_mode_key_matches(const uint8_t vendor_guid[16],
	const void *name, size_t name_size, enum ass_mode_key key);

#define ASS_MODE_SETUP		(1U << 0)
#define ASS_MODE_SECURE_BOOT	(1U << 1)
#define ASS_MODE_VENDOR_KEYS	(1U << 2)

static inline uint32_t ass_mode_attributes(enum ass_mode_key key)
{
	return EFI_VARIABLE_NON_VOLATILE |
		EFI_VARIABLE_BOOTSERVICE_ACCESS |
		(key == ASS_MODE_KEY_VENDOR_KEYS_NV ?
		 EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS : 0);
}

bool ass_bundle_key_reserved(const uint8_t vendor_guid[16],
	const void *name, size_t name_size, bool permit_factory_defaults);

#endif
