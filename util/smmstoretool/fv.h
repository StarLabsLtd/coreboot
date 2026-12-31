/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef SMMSTORETOOL__FV_H__
#define SMMSTORETOOL__FV_H__

#include <stdbool.h>

#include "utils.h"

// Firmware volume is what's stored in SMMSTORE region of CBFS.  It wraps
// variable store.

bool fv_init(struct mem_range_t fv);

// The Authorised Store Service keeps a firmware volume in each half of the
// region.  Narrows the range to the one in use, or leaves it as it is if neither
// is valid.
void fv_select_bank(struct mem_range_t *region);

bool fv_parse(struct mem_range_t fv,
	      struct mem_range_t *var_store,
	      bool *is_auth_var_store);

#endif // SMMSTORETOOL__FV_H__
