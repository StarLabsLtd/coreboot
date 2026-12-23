/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <bootstate.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <device/device.h>
#include <device/pci.h>
#include <smm_call.h>

#include "opal_secure.h"

static void seal_resources(void *unused)
{
	const unsigned long flags = IORESOURCE_MEM | IORESOURCE_ASSIGNED | IORESOURCE_STORED;
	struct opal_nvme_bars bars = { 0 };

	if (acpi_is_wakeup_s3())
		return;

	for (const struct device *dev = all_devices; dev; dev = dev->next) {
		const struct resource *res;

		if (!dev->enabled || !is_pci(dev) || dev->class != OPAL_NVME_CLASS)
			continue;

		res = probe_resource(dev, PCI_BASE_ADDRESS_0);
		if (!res || (res->flags & flags) != flags || PCI_DEV2SEG(PCI_BDF(dev)) ||
		    res->base > UINT32_MAX || res->size > UINT32_MAX - res->base)
			continue;

		if (bars.count == ARRAY_SIZE(bars.bar)) {
			printk(BIOS_WARNING, "OPAL: Too many NVMe drives for S3 unlock\n");
			break;
		}
		bars.bar[bars.count++] = (struct opal_nvme_bar) {
			.dev = PCI_BDF(dev),
			.id = dev->vendor | (u32)dev->device << 16,
			.base = res->base,
			.size = res->size,
		};
	}

	if (call_smm(APM_CNT_OPAL_SVC, OPAL_SMM_SUBCMD_SEAL_RESOURCES, &bars))
		printk(BIOS_WARNING, "OPAL: Failed to seal NVMe BARs\n");
}

BOOT_STATE_INIT_ENTRY(BS_DEV_RESOURCES, BS_ON_EXIT, seal_resources, NULL);
