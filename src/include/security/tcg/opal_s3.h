/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef SECURITY_TCG_OPAL_S3_H
#define SECURITY_TCG_OPAL_S3_H

#include <cpu/x86/smm.h>
#include <security/tcg/opal_s3_wire.h>
#include <stddef.h>
#include <types.h>

struct opal_s3_pci_route {
	pci_devfn_t bridges[8];
	uint8_t count;
};

struct opal_s3_pci_resources {
	struct smm_pci_resource_info slots[CONFIG_SMM_PCI_RESOURCE_STORE_NUM_SLOTS];
	struct opal_s3_pci_route routes[CONFIG_SMM_PCI_RESOURCE_STORE_NUM_SLOTS];
	/* OS-visible RAM available for payload request buffers. */
	struct {
		uint64_t start;
		uint64_t end;
	} ram[32];
	bool ready;
};

bool opal_s3_request_in_ram(uintptr_t address, size_t length);
void opal_s3_prepare_pci_resources(struct smm_runtime *runtime);
int opal_s3_import_pci_resources(const volatile struct smm_runtime *runtime);
const struct opal_s3_pci_resources *opal_s3_get_pci_resources(void);

#endif
