/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_AUTHVAR_OWNER_H
#define BOOT_AUTHVAR_OWNER_H

#include <boot/payload_mm_authvar_bundle.h>
#include <boot/payload_mm_authvar_certdb.h>
#include <boot/payload_mm_authvar_view.h>
#include <boot/payload_mm_authvar_writer.h>
#include <commonlib/helpers.h>
#include <payload_mm_cms.h>

#define AUTHVAR_OWNER_MAX_STORE_SIZE (512U * 1024U)

#define AUTHVAR_OWNER_BUFFER_COUNT 5
#define AUTHVAR_OWNER_RECORDS(size) \
	MIN_UNSAFE(((size) - PAYLOAD_MM_AUTHVAR_STORE_HEADER_SIZE) / \
		(PAYLOAD_MM_AUTHVAR_RECORD_HEADER_SIZE + 4U), \
		PAYLOAD_MM_AUTHVAR_STORE_DEFAULT_MAX_RECORDS)
#define AUTHVAR_OWNER_ENTRIES_OFFSET(size) \
	ALIGN_UP(AUTHVAR_OWNER_BUFFER_COUNT * (size), \
		_Alignof(struct payload_mm_authvar_store_entry))
#define AUTHVAR_OWNER_WORKSPACE_SIZE(size, records) \
	(AUTHVAR_OWNER_ENTRIES_OFFSET(size) + \
		4U * (records) * sizeof(struct payload_mm_authvar_store_entry))

typedef uint64_t authvar_owner_commit_fn(void *context, const void *store, size_t size,
	const struct payload_mm_authvar_write_plan *append, const void *record);

/* Settle the journal and return the store as flash holds it, or NULL. */
typedef const void *authvar_owner_reload_fn(void *context);

struct authvar_owner {
	struct payload_mm_crypto_owner crypto;
	struct payload_mm_authvar_store_index index;
	struct payload_mm_authvar_store_index volatile_index;
	struct payload_mm_authvar_store_limits limits;
	uint32_t maximum_data_size;
	uint8_t *storage;
	struct payload_mm_authvar_store_entry *entries;
	authvar_owner_commit_fn *commit;
	authvar_owner_reload_fn *reload;
	void *commit_context;
	uint8_t active, volatile_active, modes;
	bool end_of_dxe, ready, runtime, failed;
	/* Memory overwrite request keys stay in the retained owner. */
	uint8_t mor_key[8], mor_lock;
	bool mor_sealed, mor_absent;
	bool store_full;
};

/* Caller owns the allocation and serializes every operation, including reads. */
size_t authvar_owner_workspace_size(size_t store_size);
uint64_t authvar_owner_init(struct authvar_owner *owner,
	const void *store, size_t size, size_t maximum_data_size,
	authvar_owner_commit_fn *commit, authvar_owner_reload_fn *reload, void *context,
	void *storage, size_t storage_size);
uint64_t authvar_owner_get(struct authvar_owner *owner,
	const uint16_t *name, const void *guid, uint32_t *attributes,
	size_t *data_size, void *data);
uint64_t authvar_owner_next(struct authvar_owner *owner,
	size_t *name_size, uint16_t *name, void *guid);
/*
 * Inputs are borrowed for this call and must remain in SMM-owned memory or
 * immutable trusted firmware storage until it returns. The MM adapter copies
 * shared requests before dispatch. Fixed assets must match the owner policy.
 */
uint64_t authvar_owner_set(struct authvar_owner *owner,
	const uint16_t *name, const void *guid, uint32_t attributes, size_t data_size,
	const void *data, bool trusted_presence);
uint64_t authvar_owner_set_option(struct authvar_owner *owner, const uint16_t *name,
	uint32_t attributes, uint32_t value);
uint64_t authvar_owner_update_flag(struct authvar_owner *owner, const uint16_t *name,
	const void *guid, uint8_t value);
uint64_t authvar_owner_set_languages(struct authvar_owner *owner, const void *guid,
	bool iso, const void *data, size_t size, uint32_t attributes,
	const char *peer, size_t peer_length);
uint64_t authvar_owner_delete_pk(struct authvar_owner *owner);
/* Confirmed operation data obeys the same owned-input rule as SetVariable. */
uint64_t authvar_owner_confirmed_key(struct authvar_owner *owner,
	uint32_t key, uint32_t mutation, const void *data, size_t size);
uint64_t authvar_owner_query(struct authvar_owner *owner,
	uint32_t attributes, uint64_t *maximum_storage, uint64_t *remaining_storage,
	uint64_t *maximum_variable);
uint64_t authvar_owner_ready(struct authvar_owner *owner);
void authvar_owner_enter_runtime(struct authvar_owner *owner);
/* Borrowed view expires on mutation; consume or copy it under the owner's lock. */
uint64_t authvar_owner_view(struct authvar_owner *owner,
	struct payload_mm_authvar_view *view);

#endif
