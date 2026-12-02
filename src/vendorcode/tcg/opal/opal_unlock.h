/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef VENDORCODE_TCG_OPAL_UNLOCK_H
#define VENDORCODE_TCG_OPAL_UNLOCK_H

#include <device/pci_type.h>
#include <stddef.h>
#include <types.h>

enum opal_unlock_result {
	OPAL_UNLOCK_SUCCESS = 0,
	OPAL_UNLOCK_RETRY = 1,
	OPAL_UNLOCK_INVALID_SCRATCH = 2,
	OPAL_UNLOCK_FAILED = 3,
	OPAL_UNLOCK_INVALID_PASSWORD = 4,
	OPAL_UNLOCK_INVALID_RANGE = 5,
	OPAL_UNLOCK_DMA_UNSAFE = 6,
};

u32 opal_nvme_opal_unlock(pci_devfn_t dev, u16 base_comid, const u8 *password,
			  u8 password_len, void *scratch, size_t scratch_size,
			  u64 mmio_base, size_t mmio_size);

#endif
