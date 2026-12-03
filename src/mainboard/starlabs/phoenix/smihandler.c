/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/smn.h>
#include <amdblocks/smu.h>
#include <arch/io.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <device/pci_def.h>
#include <device/pci_ids.h>
#include <device/pci_ops.h>
#include <soc/pci_devs.h>
#include <soc/smu.h>
#include <starlabs/smi.h>
#include <timer.h>
#include <usb4_apmc.h>

#define PCI_DID_AMD_PHX_GPP_BRIDGE_C	0x14eb
#define PCI_DID_AMD_PHX_USB4_NHI0	0x1668
#define USB4_PM_CAP			0x50
#define USB4_SLEEP_TIMEOUT_US		(100 * USECS_PER_MSEC)

/* index selects NHI0 or NHI1. The SMU counts the routers from 1. */
static bool usb4_sleep(unsigned int index)
{
	const pci_devfn_t bridge = SOC_PCIE_GPP_C_DEV;
	struct smu_payload payload = { .msg = { index + 1 } };
	pci_devfn_t nhi;
	u32 saved_index;
	u16 command;
	u16 pmcsr;
	u8 bus;
	bool success = false;

	/* Only the two integrated Phoenix NHIs; no caller-selected PCI address. */
	if (pci_read_config32(bridge, PCI_VENDOR_ID) !=
	    (PCI_DID_AMD_PHX_GPP_BRIDGE_C << 16 | PCI_VID_AMD))
		return false;

	bus = pci_read_config8(bridge, PCI_SECONDARY_BUS);
	if (!bus || bus == 0xff)
		return false;

	nhi = PCI_DEV(bus, USB4_ROUTER0_DEV, USB4_ROUTER0_FUNC + index);
	if (pci_read_config32(nhi, PCI_VENDOR_ID) !=
	    ((PCI_DID_AMD_PHX_USB4_NHI0 + index) << 16 | PCI_VID_AMD) ||
	    pci_read_config8(nhi, USB4_PM_CAP) != PCI_CAP_ID_PM)
		return false;

	pmcsr = pci_read_config16(nhi, USB4_PM_CAP + PCI_PM_CTRL);
	if (pmcsr == 0xffff ||
	    (pmcsr & PCI_PM_CTRL_STATE_MASK) != PCI_PM_CTRL_POWER_STATE_D3HOT)
		return false;

	/* SMI can interrupt an OS SMN index/data access. Restore its index. */
	saved_index = pci_read_config32(SOC_GNB_DEV, SMN_INDEX_ADDR);
	if (send_smu_message_timeout(SMC_MSG_USB4_SLEEP, &payload,
				     USB4_SLEEP_TIMEOUT_US) != CB_SUCCESS)
		goto out;

	/*
	 * The OS has saved PCI configuration before _PS3. Retained BME otherwise
	 * makes PCI restore skip the write needed to restart NHI DMA after D0.
	 * Clear only BME; leave memory decoding, PME and interrupt setup alone.
	 */
	command = pci_read_config16(nhi, PCI_COMMAND);
	if (command == 0xffff)
		goto out;
	pci_write_config16(nhi, PCI_COMMAND, command & ~PCI_COMMAND_MASTER);
	success = true;
out:
	pci_write_config32(SOC_GNB_DEV, SMN_INDEX_ADDR, saved_index);
	return success;
}

int variant_smi_apmc(u8 command)
{
	bool success;

	if (command != APM_CNT_USB4_NHI0_PS3 && command != APM_CNT_USB4_NHI1_PS3)
		return 0;

	success = usb4_sleep(command - APM_CNT_USB4_NHI0_PS3);
	outb(success ? 0 : 1, APM_STS);
	printk(success ? BIOS_DEBUG : BIOS_ERR, "USB4 NHI%u PS3 handoff %s\n",
	       command - APM_CNT_USB4_NHI0_PS3, success ? "complete" : "failed");
	return 1;
}
