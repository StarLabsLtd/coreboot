/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/coreboot_tables.h>
#include <console/console.h>
#include <stdint.h>
#include <string.h>
#include <uuid.h>

#include "fw_version.h"

void efi_fw_versions(uint32_t *version, uint32_t *lowest_supported_version)
{
	efi_resolve_fw_versions(version, lowest_supported_version);
}

void lb_efi_fw_info(struct lb_header *header)
{
	uint8_t guid[16];
	struct lb_efi_fw_info *fw_info;
	uint32_t fw_version;
	uint32_t lsv;

	if (parse_uuid(guid, EFI_MAIN_FW_GUID)) {
		printk(BIOS_ERR, "%s(): failed to parse firmware's GUID: '%s'\n", __func__,
		       EFI_MAIN_FW_GUID);
		return;
	}

	fw_info = (struct lb_efi_fw_info *)lb_new_record(header);
	fw_info->tag = LB_TAG_EFI_FW_INFO;
	fw_info->size = sizeof(*fw_info);

	memcpy(fw_info->guid, guid, sizeof(guid));

	efi_fw_versions(&fw_version, &lsv);
	if (!CONFIG_DRIVERS_EFI_MAIN_FW_VERSION && fw_version)
		printk(BIOS_DEBUG,
		       "EFI FW version derived from CONFIG_LOCALVERSION '%s': 0x%08x\n",
		       CONFIG_LOCALVERSION, fw_version);

	fw_info->version = fw_version;
	fw_info->lowest_supported_version = lsv;
	fw_info->fw_size = CONFIG_ROM_SIZE;
}
