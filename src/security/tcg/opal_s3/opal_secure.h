/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef SECURITY_TCG_OPAL_S3_OPAL_SECURE_H
#define SECURITY_TCG_OPAL_S3_OPAL_SECURE_H

#include <stddef.h>
#include <types.h>

/* PCI NVM storage class, NVM Express programming interface. */
#define OPAL_NVME_CLASS 0x010802

/* Ramstage hands SMM the NVMe BARs it assigned, before the payload runs. */
#define OPAL_SMM_SUBCMD_SEAL_RESOURCES 0x03
#define OPAL_NVME_MAX_BARS 8

struct opal_nvme_bar {
	u32 dev;	/* PCI_DEV() address */
	u32 id;		/* Vendor and device ID */
	u32 base;
	u32 size;
};

struct opal_nvme_bars {
	u32 count;
	struct opal_nvme_bar bar[OPAL_NVME_MAX_BARS];
};

static inline void opal_explicit_bzero(void *ptr, size_t len)
{
	volatile u8 *p = (volatile u8 *)ptr;

	if (!ptr || !len)
		return;

	while (len--)
		*p++ = 0;

	/* Prevent the compiler from optimizing the stores away. */
	__asm__ __volatile__("" : : "r"(ptr) : "memory");
}

#endif
