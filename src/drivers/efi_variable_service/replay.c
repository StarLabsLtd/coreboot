/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Bring the changes that wait in the windows into the store. The operating system can put
 * anything there, so each one passes the same checks as a request to the running service.
 * They are made in RAM and written as one new store. That keeps the time bounded, and power
 * may fail at any point.
 */

#include <commonlib/bsd/ass_mailbox.h>
#include <console/console.h>
#include <drivers/efi/efivars.h>
#include <string.h>

#include "ass_replay.h"

static bool replay_window(const struct region_device *window, struct ass_replay_workspace *ws,
			  const char *name, enum ass_replay_result *result)
{
	struct ass_window_cursor cursor = { 0 };
	enum ass_window_result ret;
	unsigned int done = 0, refused = 0;
	size_t size;

	while ((ret = ass_window_next(window, &cursor, ws->request, sizeof(ws->request),
				      &size)) == ASS_WINDOW_OK) {
		const struct ass_params_variable *params = (const void *)ws->request;

		ws->owner.changed = false;
		if (ass_replay_request(&ws->owner, &ws->policy, ws->request, size))
			refused++;
		else
			done++;
		if (!ws->owner.changed)
			continue;
		if (!memcmp(params->guid, &efi_coreboot_nv_data_guid, sizeof(params->guid)))
			*result = ASS_REPLAY_OPTIONS;
		else
			*result = MAX(*result, ASS_REPLAY_CHANGED);
	}
	if (done || refused)
		printk(BIOS_INFO, "ASS: replayed %u changes from the %s window, refused %u\n",
		       done, name, refused);
	return ret == ASS_WINDOW_END;
}

/* False if the windows must stay for another try. */
static bool replay(const struct region_device *store,
		   const struct region_device windows[ASS_WINDOWS],
		   struct ass_replay_workspace *ws, enum ass_replay_result *result)
{
	static const char *const names[ASS_WINDOWS] = { "boot", "runtime", "option" };
	struct ass_owner *owner = &ws->owner;
	bool pending = false, dropped[ASS_WINDOWS] = { false };
	size_t size;

	for (size_t i = 0; i < ASS_WINDOWS; i++) {
		struct ass_window_cursor cursor = { 0 };
		enum ass_window_result ret;

		ret = ass_window_next(&windows[i], &cursor, ws->request, sizeof(ws->request),
				      &size);
		if (ret == ASS_WINDOW_IO_ERROR)
			return false;
		if (ret == ASS_WINDOW_END)
			continue;
		/* A window that keeps the machine from starting must not do so for ever. */
		ret = ass_window_try(&windows[i]);
		if (ret == ASS_WINDOW_IO_ERROR)
			return false;
		if (ret == ASS_WINDOW_EXHAUSTED) {
			printk(BIOS_ERR, "ASS: dropped the changes in the %s window\n", names[i]);
			dropped[i] = true;
			continue;
		}
		pending = true;
	}
	if (!pending)
		return true;

	memset(ws, 0, offsetof(struct ass_replay_workspace, request));
	owner->region = *store;
	owner->ready = true;
	owner->replay = true;
	if (ass_owner_open(owner)) {
		printk(BIOS_ERR, "ASS: cannot read the variable store\n");
		return false;
	}
	/* Without the list of locked variables, nothing can be allowed. */
	if (!ass_policy_load(&ws->policy, &owner->stored)) {
		printk(BIOS_ERR, "ASS: dropped changes, as the locked variables are unknown\n");
		return true;
	}
	for (size_t i = 0; i < ASS_WINDOWS; i++) {
		owner->runtime = i != ASS_BOOT_WINDOW;
		if (!dropped[i] && !replay_window(&windows[i], ws, names[i], result))
			return false;
	}
	if (*result && ass_owner_write_replay(owner)) {
		printk(BIOS_ERR, "ASS: cannot store the changes from the windows\n");
		return false;
	}
	return true;
}

enum ass_replay_result ass_replay(const struct region_device *store,
				  const struct region_device windows[ASS_WINDOWS],
				  struct ass_replay_workspace *ws)
{
	enum ass_replay_result result = ASS_REPLAY_NOTHING;

	ws->recovered = false;
	if (!replay(store, windows, ws, &result)) {
		printk(BIOS_ERR, "ASS: keeping the windows for another try\n");
		return ASS_REPLAY_NOTHING;
	}
	/*
	 * In this order, power that fails in between leaves the later changes to replay again,
	 * not the earlier ones.
	 */
	for (size_t i = 0; i < ASS_WINDOWS; i++) {
		if (ass_window_reset(&windows[i]) != CB_SUCCESS) {
			printk(BIOS_ERR, "ASS: cannot clear a window\n");
			return result;
		}
	}
	ws->recovered = true;
	return result;
}
