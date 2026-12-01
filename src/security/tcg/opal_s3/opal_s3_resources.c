/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <bootmem.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <device/device.h>
#include <device/pci.h>
#include <security/tcg/opal_s3.h>

#include "opal_secure.h"

static struct opal_s3_pci_resources pending;

void opal_s3_prepare_pci_resources(struct smm_runtime *runtime)
{
	runtime->opal_resources_pending = &pending;
}

static bool store_ram(const struct range_entry *range, void *arg)
{
	size_t *count = arg;

	if (range_entry_tag(range) != BM_MEM_RAM)
		return true;
	if (*count == ARRAY_SIZE(pending.ram))
		return false;
	pending.ram[*count].start = range_entry_base(range);
	pending.ram[*count].end = range_entry_end(range);
	(*count)++;
	return true;
}

static bool store_pci_route(struct opal_s3_pci_route *route, const struct device *dev)
{
	for (const struct bus *bus = dev->upstream;
	     bus && bus->dev && is_pci(bus->dev); bus = bus->dev->upstream) {
		if (route->count == ARRAY_SIZE(route->bridges))
			return false;
		route->bridges[route->count++] = PCI_BDF(bus->dev);
	}
	return true;
}

static void store_pci_resources(void *unused)
{
	struct smm_pci_resource_info *slots = pending.slots;
	size_t slot = 0, count = 0;

	if (acpi_is_wakeup_s3())
		return;
	for (const struct device *dev = all_devices; dev; dev = dev->next) {
		if (!dev->enabled || !is_pci(dev) || dev->class != OPAL_NVME_CLASS)
			continue;

		if (slot == ARRAY_SIZE(pending.slots)) {
			printk(BIOS_ERR, "OPAL: no trusted PCI resource slot for %s\n", dev_path(dev));
			return;
		}
		/* Reuse the normal enumerator's identity and assigned resources. */
		if (!smm_pci_resource_store_fill_resources(&slots[slot], 1, &dev, 1))
			return;
		if (!store_pci_route(&pending.routes[slot], dev)) {
			printk(BIOS_ERR, "OPAL: PCI route too deep for %s\n", dev_path(dev));
			return;
		}
		slot++;
	}
	if (bootmem_walk_os_mem(store_ram, &count)) {
		printk(BIOS_ERR, "OPAL: too many payload RAM ranges\n");
		return;
	}
	pending.ready = true;
}

/* The published memory map is available before the payload-load finalize SMI. */
BOOT_STATE_INIT_ENTRY(BS_WRITE_TABLES, BS_ON_EXIT, store_pci_resources, NULL);
