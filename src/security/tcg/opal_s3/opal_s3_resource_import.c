/* SPDX-License-Identifier: GPL-2.0-only */

#include <security/tcg/opal_s3.h>
#include <string.h>

static struct opal_s3_pci_resources imported;
static bool consumed;

const struct opal_s3_pci_resources *opal_s3_get_pci_resources(void)
{
	return imported.ready ? &imported : NULL;
}

bool opal_s3_request_in_ram(uintptr_t address, size_t length)
{
	if (!imported.ready || !length)
		return false;
	for (size_t i = 0; i < ARRAY_SIZE(imported.ram); i++) {
		if (address >= imported.ram[i].start && address < imported.ram[i].end &&
		    length <= imported.ram[i].end - address)
			return true;
	}
	return false;
}

int opal_s3_import_pci_resources(const volatile struct smm_runtime *runtime)
{
	const struct opal_s3_pci_resources *pending = runtime->opal_resources_pending;

	/* Consume the fixed ramstage source before checking it; never reimport it. */
	if (consumed)
		return -1;
	consumed = true;
	if (runtime->s3_resume)
		return 0;
	if (!pending || smm_points_to_smram(pending, sizeof(*pending)) || !pending->ready)
		return -1;

	memcpy(imported.routes, pending->routes, sizeof(imported.routes));
	memcpy(imported.ram, pending->ram, sizeof(imported.ram));
	memcpy(imported.slots, pending->slots, sizeof(imported.slots));
	/* OPAL only inspects the inline resources and never follows ramstage links. */
	for (size_t i = 0; i < ARRAY_SIZE(imported.slots); i++)
		for (size_t j = 0; j < ARRAY_SIZE(imported.slots[i].resources); j++)
			imported.slots[i].resources[j].next = NULL;
	imported.ready = true;
	return 0;
}
