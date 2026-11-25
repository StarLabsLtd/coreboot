/* SPDX-License-Identifier: GPL-2.0-only */

#define __SIMPLE_DEVICE__

#include <device/pci_ops.h>
#include <intelblocks/cse.h>
#include <intelblocks/me.h>
#include <soc/pci_devs.h>

bool cse_is_hfs1_com_soft_temp_disable(void)
{
	union me_hfsts1 hfs1;

	if (!PCH_DEV_CSE)
		return false;

	hfs1.data = pci_read_config32(PCH_DEV_CSE, PCI_ME_HFSTS1);
	return hfs1.fields.operation_mode == ME_HFS1_COM_SOFT_TEMP_DISABLE;
}
