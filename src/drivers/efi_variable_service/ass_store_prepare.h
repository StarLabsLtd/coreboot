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
#if CONFIG(ASS_CONVERT_EDK2_VS)
	uint8_t spare[ASS_BANK_SIZE];	/* The second half of an EDK2 store */
#endif
};

/* Leave region with one valid bank and no interrupted write; ws need not be initialised */
enum cb_err ass_open(const struct region_device *region, struct ass_workspace *ws);

/* Fill next from an EDK2 store. CB_EFI_FVH_INVALID means that the region holds none. */
enum cb_err ass_convert(struct ass_workspace *ws);

#endif
