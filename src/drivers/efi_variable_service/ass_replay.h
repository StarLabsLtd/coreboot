/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_REPLAY_H
#define ASS_REPLAY_H

#include "ass_owner.h"

struct ass_replay_workspace {
	struct ass_owner owner;
	struct ass_policy_list policy;
	bool recovered;
	_Alignas(16) uint8_t request[64 * KiB];
};

enum ass_replay_result {
	ASS_REPLAY_NOTHING,	/* The store is as it was. */
	ASS_REPLAY_CHANGED,
	ASS_REPLAY_OPTIONS,	/* coreboot's own options changed too. */
};

/*
 * Apply the changes that wait in the windows to the store, all of them or none, and leave
 * both windows empty on success. recovered reports whether both windows were cleared,
 * independently of changes to the bank. Call after ass_open().
 */
enum ass_replay_result ass_replay(const struct region_device *store,
				  const struct region_device windows[ASS_WINDOWS],
				  struct ass_replay_workspace *ws);

#endif
