/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_OWNER_H
#define ASS_OWNER_H

#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/bsd/cb_err.h>
#include <smmstore.h>
#include <types.h>

#include "ass_banks.h"
#include "ass_capsule.h"
#include "ass_store.h"
#include "ass_window.h"

/* Volatile variables never reach the flash, so give them twice the room EDK2 does */
#define ASS_TEMPORARY_SIZE \
	(ASS_BANK_SIZE < 128 * KiB ? ASS_BANK_SIZE : 128 * KiB)

#define ASS_POLICY_COUNT 128
#define ASS_POLICY_NAME_SIZE 512
#define ASS_POLICY_PACKED_MAX_SIZE \
	(sizeof(uint32_t) + ASS_POLICY_COUNT * \
	 (sizeof(struct ass_params_policy) + ASS_POLICY_NAME_SIZE))

/* A variable, or a whole vendor GUID, that stays read-only until the next boot. */
struct ass_policy {
	uint8_t guid[16];
	uint32_t name_size;		/* 0 covers every name */
	uint16_t name[ASS_POLICY_NAME_SIZE / sizeof(uint16_t)];
};

struct ass_policy_list {
	size_t count;
	struct ass_policy entries[ASS_POLICY_COUNT];
};

/* Add the policy that an ADD_POLICY request of this size describes. */
uint32_t ass_policy_add(struct ass_policy_list *list, const void *request, size_t size);
/* The list as the store keeps it for a replay. 0 if it does not fit. */
size_t ass_policy_pack(const struct ass_policy_list *list, uint8_t *buffer, size_t size);
/* Read the list that the last boot kept. False if there is none. */
bool ass_policy_load(struct ass_policy_list *list, const struct ass_store *store);
bool ass_policy_locks(const struct ass_policy_list *list, const void *guid, const uint16_t *name);

/* SMM's copy of the variables. Nothing else writes them once SMM is finalized */
struct ass_owner {
	struct region_device region;	/* All of SMMSTORE */
	struct ass_bank bank;
	struct ass_store stored;	/* The same bytes as the bank in use */
	struct ass_store temporary;	/* Variables that are not in flash */
	struct ass_store spare;		/* Where either of them is rewritten */

	/* PK, KEK, db and dbx from CBFS. Without a PK, only stored keys are used. */
	struct ass_span keys[ASS_DBX + 1];

	bool ready;			/* ReadyToBoot has passed */
	bool runtime;			/* The operating system has started */
	/* The flash refuses writes to the store until reset, so changes go to a window. */
	bool store_locked;
	bool closed;			/* The payload's driver writes the runtime window */
	uint32_t lock_status;		/* Phase retries must report the original failure. */
	struct ass_window windows[ASS_WINDOWS];
	/* A failed change may be in a window all the same, and stored lacks it. */
	bool unsure;
	bool replay;			/* Changes stay in RAM, for ass_owner_write_replay() */
	bool changed;			/* A replay changed a stored variable */
	/* A write to flash failed, so stored may differ from the bank. */
	bool failed;
	bool defer_writes;		/* Older persistent changes still await recovery */
	bool custom_mode;
	bool secure_boot;		/* Fixed once the operating system has started */

	uint8_t mor_lock;
	uint8_t mor_key[8];
	bool mor_absent;

	_Alignas(16) uint8_t stored_bytes[ASS_BANK_SIZE];
	_Alignas(16) uint8_t temporary_bytes[ASS_TEMPORARY_SIZE];
	union {
		_Alignas(16) uint8_t spare_bytes[ASS_BANK_SIZE];
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
		/* A block of the capsule image, and of the flash. */
		uint8_t capsule_blocks[2][ASS_CAPSULE_BLOCK_SIZE];
#endif
	};
	_Alignas(16) uint8_t value[ASS_MAX_DATA_SIZE];
};

/* Load the store that ramstage prepared. The caller has set region and zeroed the rest. */
uint32_t ass_owner_open(struct ass_owner *owner);
/* Make room at ReadyToBoot, as nothing is rewritten once the OS has started */
uint32_t ass_owner_ready(struct ass_owner *owner);
void ass_owner_enter_runtime(struct ass_owner *owner);
/* Leave the runtime window to the payload's driver. It must not hold a change yet. */
uint32_t ass_owner_close(struct ass_owner *owner);

/* Keep the list of locked variables, which the next replay needs. */
uint32_t ass_owner_keep_policy(struct ass_owner *owner, const struct ass_policy_list *policy,
			       uint8_t *buffer);

/* Publish the compacted store once, after replaying the windows. */
uint32_t ass_owner_write_replay(struct ass_owner *owner);
/* Run a SET_VARIABLE request from a window. */
uint32_t ass_replay_request(struct ass_owner *owner, const struct ass_policy_list *policy,
			    const void *request, size_t size);

uint32_t ass_owner_get(struct ass_owner *owner, const void *guid, const void *name,
		       size_t name_size, struct ass_var *var);
/* Find the variable after the one named, or the first if the name is empty. */
uint32_t ass_owner_next(struct ass_owner *owner, const void *guid, const void *name,
			size_t name_size, struct ass_var *var);
uint32_t ass_owner_query(struct ass_owner *owner, uint32_t attributes,
			 struct ass_params_query *result);
/* Write or delete a variable; firmware's own options can be written at any time */
uint32_t ass_owner_set(struct ass_owner *owner, const struct ass_var *request, bool firmware);

/* What ass_dispatch() needs to serve the capsule commands. */
struct ass_capsule_service {
	struct ass_capsule_transaction *transaction;
	const struct ass_capsule_platform *platform;
	uint8_t *image;
};

enum cb_err ass_option(struct ass_owner *owner, const struct ass_policy_list *policy,
	const char *name, uint32_t *value, bool write);

/*
 * Serve a request from its SMRAM copy, ASS_MAILBOX_SIZE bytes aligned for uint64_t.
 * Capsule commands are unsupported without a capsule service.
 */
uint32_t ass_dispatch(struct ass_owner *owner, struct ass_policy_list *policy,
	const struct ass_capsule_service *capsule, struct ass_mailbox *mailbox, void *copy);

#endif
