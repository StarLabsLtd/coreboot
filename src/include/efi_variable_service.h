/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_H
#define EFI_VARIABLE_SERVICE_H

#include <commonlib/bsd/cb_err.h>

struct region_device;

/*
 * Narrow a region that holds two banks to the one in use. Without a valid bank, return
 * CB_EFI_FVH_INVALID and leave the region as it was.
 */
enum cb_err ass_bank_select(const struct region_device *region, struct region_device *bank);

#endif
