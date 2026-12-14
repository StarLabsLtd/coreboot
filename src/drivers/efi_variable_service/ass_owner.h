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
