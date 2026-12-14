/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <boot/coreboot_tables.h>
#include <boot_device.h>
#include <cbmem.h>
#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/coreboot_tables.h>
#include <console/console.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/smm.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <fmap.h>
#include <smmstore.h>
#include <string.h>
#include <uuid.h>

#include "ass_handoff.h"

static uintptr_t mailbox;

static bool prepare_handoff(struct ass_handoff *handoff, uintptr_t address)
{
	struct region_device store_rdev;
	struct region store;
	size_t block_size = SMM_BLOCK_SIZE;
	uintptr_t smram_base;
	size_t smram_size;
	const uintptr_t ram_end = (uintptr_t)cbmem_top();

	smm_region(&smram_base, &smram_size);
	/* SMRR can only cover a naturally aligned power-of-two range. */
	if (!smram_size || !IS_POWER_OF_2(smram_size) || !IS_ALIGNED(smram_base, smram_size)) {
		printk(BIOS_ERR, "ASS: SMRR cannot cover SMRAM at 0x%lx, size 0x%zx\n",
		       smram_base, smram_size);
		return false;
	}
	if (ram_end <= 1 * MiB || ram_end > smram_base || ram_end > UINT32_MAX) {
		printk(BIOS_ERR, "ASS: RAM ends at 0x%lx, not between 1 MiB and SMRAM\n",
		       ram_end);
		return false;
	}
	if (fmap_locate_area("SMMSTORE", &store) ||
	    boot_device_rw_subregion(&store, &store_rdev) ||
	    region_offset(&store) > UINT32_MAX || region_sz(&store) > UINT32_MAX ||
	    !region_sz(&store) || !IS_ALIGNED(region_sz(&store), block_size) ||
	    !IS_ALIGNED(region_offset(&store), block_size)) {
		printk(BIOS_ERR, "ASS: no usable SMMSTORE region\n");
		return false;
	}
	if (efi_fv_store_block_size(&store_rdev, block_size, &block_size) != CB_SUCCESS) {
		printk(BIOS_ERR, "ASS: cannot read the block size of the store\n");
		return false;
	}
	*handoff = (struct ass_handoff) {
		.signature = ASS_HANDOFF_SIGNATURE,
		.mailbox = address,
		.store_offset = region_offset(&store),
		.store_size = region_sz(&store),
		.store_block_size = block_size,
		.capsule_ram_end = ram_end,
	};
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	/* CONFIG_DRIVERS_EFI_MAIN_FW_GUID is only defined with capsule updates. */
	if (parse_uuid(handoff->capsule_guid, CONFIG_DRIVERS_EFI_MAIN_FW_GUID))
		handoff->capsule_ram_end = 0;
#endif
	return true;
}

void ass_load(struct smm_runtime *runtime)
{
	uintptr_t base;
	size_t region_size;
	struct ass_handoff *handoff;
	const size_t size = ASS_MAILBOX_SIZE;
	const bool resume = acpi_is_wakeup_s3();
	struct ass_mailbox *header;
	const struct cbmem_entry *entry;

	header = cbmem_add(CBMEM_ID_ASS, size);
	entry = cbmem_entry_find(CBMEM_ID_ASS);
	if (!header || !entry || cbmem_entry_size(entry) != size ||
	    (uintptr_t)header > UINT32_MAX - (size - 1) ||
	    !IS_ALIGNED((uintptr_t)header, sizeof(uint64_t))) {
		printk(BIOS_ERR, "ASS: mailbox unavailable\n");
		return;
	}

	/* No request is pending. SMM never takes the address from the payload. */
	memset(header, 0, sizeof(*header));

	mailbox = (uintptr_t)header;
	runtime->ass_mailbox = mailbox;
	runtime->ass_mailbox_size = size;
	runtime->ass_s3_resume = resume;

	if (smm_subregion(SMM_SUBREGION_ASS, &base, &region_size) ||
	    !base || base > UINT32_MAX || region_size < ASS_HANDOFF_SIZE ||
	    region_size - 1 > UINT32_MAX - base) {
		printk(BIOS_ERR, "ASS: no SMRAM reserved for the service\n");
		return;
	}
	handoff = (void *)base;
	static_assert(sizeof(*handoff) <= ASS_HANDOFF_SIZE,
		"ASS metadata exceeds its reserved page");
	if (resume) {
		if (handoff->signature != ASS_HANDOFF_SIGNATURE ||
		    (handoff->capsule_ram_end &&
		     handoff->capsule_ram_end != (uintptr_t)cbmem_top()) ||
		    handoff->mailbox != mailbox) {
			handoff->signature = 0;
			printk(BIOS_ERR, "ASS: handoff is invalid after S3\n");
		}
	} else if (!prepare_handoff(handoff, mailbox)) {
		/* prepare_handoff() logged the reason. */
		handoff->signature = 0;
	}
}

void lb_efi_variable_service(struct lb_header *header)
{
	/* SMM answers every request with an error if the service did not start. */
	if (!mailbox || !mp_smm_is_ready())
		return;
	struct lb_efi_variable_service *record = (void *)lb_new_record(header);
	*record = (struct lb_efi_variable_service) {
		.tag = LB_TAG_EFI_VARIABLE_SERVICE,
		.size = sizeof(*record),
		.revision = ASS_REVISION,
		.apm_cmd = APM_CNT_EFI_VARIABLE_SERVICE,
		.mailbox = mailbox,
		.mailbox_size = ASS_MAILBOX_SIZE,
	};
}
