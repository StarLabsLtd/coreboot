/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/amd_pci_util.h>
#include <amdblocks/smn.h>
#include <console/console.h>
#include <device/pci_def.h>
#include <soc/opensil.h>
#include <string.h>
#include <types.h>

#define SMN_DEVICE_REMAP_BASE_ADDR		0x13b100b8
#define SMN_PCI_INTERRUPT_ROUTING_BASE_ADDR	0x14300040

union iohc_nb_prog_device_remap {
	struct {
		uint32_t fn_num	  :  3; /* [ 2.. 0] */
		uint32_t dev_num  :  5; /* [ 7.. 3] */
		uint32_t          : 24; /* [31.. 8] */
	};
	uint32_t raw;
};

union ioapic_br_irq_routing {
	struct {
		uint32_t intr_grp  :  3; /* [ 2.. 0] */
		uint32_t           :  1; /* [ 3.. 3] */
		uint32_t intr_swz  :  2; /* [ 5.. 4] */
		uint32_t           : 10; /* [15.. 6] */
		uint32_t intr_map  :  5; /* [20..16] */
		uint32_t           : 11; /* [31..21] */
	};
	uint32_t raw;
};

const struct pci_routing_info *get_pci_routing_table(size_t *entries)
{
	/* openSIL indexes the bridge remap by logical bridge ID. */
	static const uint8_t logical_devfn[MAX_BRIDGES] = {
		PCI_DEVFN(1, 1), PCI_DEVFN(1, 2), PCI_DEVFN(1, 3),
		PCI_DEVFN(1, 4), PCI_DEVFN(1, 5), PCI_DEVFN(1, 6),
		PCI_DEVFN(2, 1), PCI_DEVFN(2, 2), PCI_DEVFN(2, 3),
		PCI_DEVFN(2, 4), PCI_DEVFN(2, 5), PCI_DEVFN(2, 6),
		PCI_DEVFN(3, 1), PCI_DEVFN(3, 2), PCI_DEVFN(3, 3), PCI_DEVFN(3, 4),
		PCI_DEVFN(4, 1),
		PCI_DEVFN(8, 1), PCI_DEVFN(8, 2), PCI_DEVFN(8, 3),
	};
	static bool table_initialized;
	static struct pci_routing_info routing_table[MAX_BRIDGES];

	union iohc_nb_prog_device_remap dev_remap;
	union ioapic_br_irq_routing ioapic_routing;

	if (table_initialized) {
		*entries = MAX_BRIDGES;
		return routing_table;
	}

	*entries = 0;
	if (CONFIG(SOC_AMD_OPENSIL_STUB) || !CONFIG(SOC_AMD_OPENSIL_PHOENIX_POC))
		return NULL;

	const uint8_t *remap = opensil_get_bridge_id_remap();
	if (!remap)
		return NULL;

	uint8_t bridge_id[MAX_BRIDGES];
	for (size_t i = 0; i < MAX_BRIDGES; ++i) {
		dev_remap.raw = smn_read32(SMN_DEVICE_REMAP_BASE_ADDR
			+ sizeof(uint32_t) * i);
		uint8_t devfn = (dev_remap.dev_num << 3) | dev_remap.fn_num;
		const uint8_t *bridge = memchr(logical_devfn, devfn, sizeof(logical_devfn));

		if (!bridge || memchr(bridge_id, bridge - logical_devfn, i)) {
			printk(BIOS_ERR, "Invalid or duplicate Phoenix bridge devfn %#x\n", devfn);
			return NULL;
		}
		bridge_id[i] = bridge - logical_devfn;
		routing_table[i].devfn = devfn;
	}

	for (size_t i = 0; i < MAX_BRIDGES; ++i) {
		ioapic_routing.raw = smn_read32(SMN_PCI_INTERRUPT_ROUTING_BASE_ADDR
			+ sizeof(uint32_t) * remap[bridge_id[i]]);
		routing_table[i].group = ioapic_routing.intr_grp;
		routing_table[i].swizzle = ioapic_routing.intr_swz;
		routing_table[i].bridge_irq = ioapic_routing.intr_map;
		printk(BIOS_DEBUG, "%02x.%x: group: %u, swizzle: %u, irq: %u\n",
		       PCI_SLOT(routing_table[i].devfn),
		       PCI_FUNC(routing_table[i].devfn),
		       routing_table[i].group,
		       routing_table[i].swizzle,
		       routing_table[i].bridge_irq);
	}
	table_initialized = true;

	*entries = MAX_BRIDGES;
	return routing_table;
}
