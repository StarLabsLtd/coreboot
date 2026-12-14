/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_OWNER_H
#define ASS_OWNER_H

#include <commonlib/bsd/cb_err.h>
#include <commonlib/helpers.h>
#include <commonlib/region.h>
#include <stddef.h>
#include <stdint.h>
#include <types.h>

#include "ass_verify.h"

struct ass_owner;

#define ASS_OWNER_MAX_STORE_SIZE (512U * 1024U)

#define ASS_OWNER_BUFFER_COUNT 5
#define ASS_OWNER_RECORDS(size) \
	MIN_UNSAFE(((size) - ASS_STORE_HEADER_SIZE) / \
		(ASS_RECORD_HEADER_SIZE + 4U), \
		ASS_STORE_DEFAULT_MAX_RECORDS)
#define ASS_OWNER_ENTRIES_OFFSET(size) \
	ALIGN_UP(ASS_OWNER_BUFFER_COUNT * (size), \
		_Alignof(struct ass_store_entry))
#define ASS_OWNER_WORKSPACE_SIZE(size, records) \
	(ASS_OWNER_ENTRIES_OFFSET(size) + \
		4U * (records) * sizeof(struct ass_store_entry))

struct ass_flash;

struct ass_owner {
	struct ass_crypto_owner crypto;
	struct ass_store_index index;
	struct ass_store_index volatile_index;
	struct ass_store_limits limits;
	uint32_t maximum_data_size;
	uint8_t *storage;
	struct ass_store_entry *entries;
	struct ass_flash *flash;
	uint8_t active, volatile_active, modes;
	bool end_of_dxe, ready, runtime, failed;
	/* Memory overwrite request keys stay in the retained owner. */
	uint8_t mor_key[8], mor_lock;
	bool mor_sealed, mor_absent;
	bool store_full;
};

/* Caller owns the allocation and serializes every operation, including reads. */
uint64_t ass_owner_init(struct ass_owner *owner,
	const void *store, size_t size, size_t maximum_data_size,
	struct ass_flash *flash, void *storage, size_t storage_size);
/* Open the flash store and initialize the owner from it. */
uint64_t ass_owner_open(struct ass_owner *owner, struct ass_flash *flash,
	const struct region_device *region, void *workspace, size_t workspace_size,
	size_t maximum_data_size);
uint64_t ass_owner_get_firmware(struct ass_owner *owner, const uint16_t *name,
	const void *guid, uint32_t *attributes, size_t *data_size, void *data);
uint64_t ass_owner_get(struct ass_owner *owner,
	const uint16_t *name, const void *guid, uint32_t *attributes,
	size_t *data_size, void *data);
uint64_t ass_owner_next(struct ass_owner *owner,
	size_t *name_size, uint16_t *name, void *guid);
/*
 * Inputs are borrowed for this call and must remain in SMM-owned memory or
 * immutable trusted firmware storage until it returns. The MM adapter copies
 * shared requests before dispatch. Fixed assets must match the owner policy.
 */
uint64_t ass_owner_set(struct ass_owner *owner,
	const uint16_t *name, const void *guid, uint32_t attributes, size_t data_size,
	const void *data, bool trusted_presence);
uint64_t ass_owner_set_option(struct ass_owner *owner, const uint16_t *name,
	uint32_t attributes, uint32_t value);
uint64_t ass_owner_update_flag(struct ass_owner *owner, const uint16_t *name,
	const void *guid, uint8_t value);
uint64_t ass_owner_set_languages(struct ass_owner *owner, const void *guid,
	bool iso, const void *data, size_t size, uint32_t attributes,
	const char *peer, size_t peer_length);
uint64_t ass_owner_query(struct ass_owner *owner,
	uint32_t attributes, uint64_t *maximum_storage, uint64_t *remaining_storage,
	uint64_t *maximum_variable);
uint64_t ass_owner_ready(struct ass_owner *owner);
void ass_owner_enter_runtime(struct ass_owner *owner);
/* Borrowed view expires on mutation; consume or copy it under the owner's lock. */
uint64_t ass_owner_view(struct ass_owner *owner,
	struct ass_view *view);

enum { ASS_MODE_INVALID = -2, ASS_MODE_ABSENT = -1 };

int ass_mode_byte(const struct ass_store_index *index,
	enum ass_mode_key key);
bool ass_modes_read(const struct ass_store_index *index,
	bool sealed, uint8_t *modes);

/* Bind sealed mode bits to a scanned candidate before publishing the bank. */
bool ass_modes_valid(const struct ass_store_index *source,
	const struct ass_store_index *next, uint8_t old_modes, uint8_t new_modes,
	bool runtime);

enum ass_set_kind {
	ASS_SET_ORDINARY_WRITE = 1,
	ASS_SET_ORDINARY_DELETE,
	ASS_SET_NOOP,
	ASS_SET_AUTH2,
};

struct ass_set {
	const struct ass_policy_request *request;
	/* The owner selects the immutable bank and looks up the request key once. */
	const struct ass_store_index *index;
	const struct ass_store_entry *existing;
	bool at_runtime;
	bool firmware_option;
	/* The snapshot indexes the owner's RAM bank, not its NOR-backed store. */
	bool volatile_store;
	bool allow_factory_defaults;
	bool trusted_physical_presence;
	enum ass_set_kind kind;
	uint64_t post_auth_status;
	struct ass_auth2_view auth2;
};

uint64_t ass_set_preflight(struct ass_set *set);

#endif
