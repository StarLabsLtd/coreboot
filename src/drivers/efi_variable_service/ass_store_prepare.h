/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_STORE_PREPARE_H
#define ASS_STORE_PREPARE_H

#include <commonlib/region.h>
#include <fmap_config.h>

#include "ass_banks.h"
#include "ass_store.h"

/* What ramstage has in RAM while it prepares the store. */
struct ass_workspace {
	const struct region_device *region;	/* All of SMMSTORE */
	struct ass_bank bank;
	struct ass_store store;		/* The store as it is */
	struct ass_store next;		/* The store that replaces it */

	_Alignas(16) uint8_t banks[2][ASS_BANK_SIZE];
};

/* Leave region with one valid bank and no interrupted write; ws need not be initialised */
enum cb_err ass_open(const struct region_device *region, struct ass_workspace *ws);

#endif
