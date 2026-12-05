/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <device/device.h>
#include <device/pci.h>
#include <security/tcg/opal_s3.h>
#include <smm_call.h>

#include "opal_secure.h"

void opal_s3_store_pci_resources(struct smm_pci_resource_info *slots, size_t count)
{
	for (const struct device *dev = all_devices; dev; dev = dev->next) {
		if (!dev->enabled || !is_pci(dev) || dev->class != OPAL_NVME_CLASS)
			continue;

		size_t slot;
		for (slot = 0; slot < count; slot++) {
			if (!slots[slot].vendor_id || slots[slot].pci_addr == PCI_BDF(dev))
				break;
		}
		if (slot == count) {
			printk(BIOS_ERR, "OPAL: no trusted PCI resource slot for %s\n", dev_path(dev));
			continue;
		}
		/* Reuse the normal enumerator's identity and assigned resources. */
		smm_pci_resource_store_fill_resources(&slots[slot], 1, &dev, 1);
	}
}

#if CONFIG(ASS)
static u32 add_resource(pci_devfn_t dev, u32 base, u32 size)
{
	const u32 bdf = dev >> 12;
	u32 eax = (bdf << 16) | (OPAL_SMM_SUBCMD_ADD_RESOURCE << 8) | APM_CNT_OPAL_SVC;

	/* Send the allocation in saved registers, without a shared memory pointer. */
	__asm__ volatile ("outb %%al, %%dx"
			  : "+a" (eax)
			  : "b" (base), "c" (size), "d" (pm_acpi_smi_cmd_port())
			  : "memory");
	return eax;
}

static void publish_resources(void *unused)
{
	if (acpi_is_wakeup_s3())
		return;

	for (const struct device *dev = all_devices; dev; dev = dev->next) {
		if (!dev->enabled || !is_pci(dev) || dev->class != OPAL_NVME_CLASS)
			continue;

		const struct resource *bar = probe_resource(dev, PCI_BASE_ADDRESS_0);
		const unsigned long flags = IORESOURCE_MEM | IORESOURCE_ASSIGNED | IORESOURCE_STORED;
		const pci_devfn_t addr = PCI_BDF(dev);

		if (!bar || (bar->flags & flags) != flags || PCI_DEV2SEG(addr) ||
		    bar->base > UINT32_MAX || bar->size > UINT32_MAX - bar->base)
			continue;

		if (add_resource(addr, bar->base, bar->size))
			printk(BIOS_WARNING, "OPAL: Failed to record assigned BAR for %s\n",
			       dev_path(dev));
	}

	if (call_smm(APM_CNT_OPAL_SVC, OPAL_SMM_SUBCMD_SEAL_RESOURCES, NULL))
		printk(BIOS_WARNING, "OPAL: Failed to seal PCI resources\n");
}

BOOT_STATE_INIT_ENTRY(BS_DEV_RESOURCES, BS_ON_EXIT, publish_resources, NULL);
#endif
