/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_BLOCK_SMN_H
#define AMD_BLOCK_SMN_H

#include <types.h>
#include <device/pci_type.h>

/* Explicit root endpoint, usable before PCI device enumeration. */
uint32_t smn_read32_at(pci_devfn_t dev, uint32_t reg);
uint64_t smn_read64_at(pci_devfn_t dev, uint32_t reg);
void smn_write32_at(pci_devfn_t dev, uint32_t reg, uint32_t val);

static inline void smn_clrsetbits32_at(pci_devfn_t dev, uint32_t reg,
				     uint32_t clear, uint32_t set)
{
	smn_write32_at(dev, reg, (smn_read32_at(dev, reg) & ~clear) | set);
}

/* SMN registers accessed indirectly using an index/data pair in D0F00 config space */
#define SMN_INDEX_ADDR		0xb8 /* 32 bit */
#define SMN_DATA_ADDR		0xbc /* 32 bit */

uint32_t smn_read32(uint32_t reg);
uint64_t smn_read64(uint32_t reg);
void smn_write32(uint32_t reg, uint32_t val);

static inline void smn_clrsetbits32(uint32_t reg, uint32_t clear, uint32_t set)
{
	smn_write32(reg, (smn_read32(reg) & ~clear) | set);
}

#endif /* AMD_BLOCK_SMN_H */
