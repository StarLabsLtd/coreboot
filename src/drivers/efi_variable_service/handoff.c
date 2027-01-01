/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <ass_flash_layout.h>
#include <boot/coreboot_tables.h>
#include <cbfs.h>
#include <cbmem.h>
#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/coreboot_tables.h>
#include <console/console.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/smm.h>
#include <efi_variable_service.h>
#include <fmap.h>
#include <fmap_config.h>
#include <smmstore.h>
#include <string.h>
#include <uuid.h>

#include "ass_handoff.h"

static uintptr_t mailbox;

static void load_keys(struct ass_handoff *handoff)
{
	static const char *const names[] = {
		"secureboot/PK", "secureboot/KEK", "secureboot/db", "secureboot/dbx",
	};
	size_t used = 0;

	static_assert(ARRAY_SIZE(names) == ARRAY_SIZE(handoff->key_size), "one name a key");
	for (size_t i = 0; i < ARRAY_SIZE(names); i++) {
		handoff->key_size[i] = cbfs_load(names[i], handoff->keys + used,
						 sizeof(handoff->keys) - used);
		used += handoff->key_size[i];
		/* Only the PK must be there, the rest can be empty */
		if (!handoff->key_size[i])
			printk(i ? BIOS_INFO : BIOS_ERR,
			       "ASS: %s did not load from CBFS\n", names[i]);
	}
}

static bool prepare_handoff(struct ass_handoff *handoff, uintptr_t address)
{
	struct region store;
	uintptr_t smram_base;
	size_t smram_size;
	uintptr_t ram_end = (uintptr_t)cbmem_top();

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
		ram_end = 0;
	}
	if (fmap_locate_area("SMMSTORE", &store) ||
	    region_sz(&store) != FMAP_SECTION_SMMSTORE_SIZE ||
	    region_offset(&store) > UINT32_MAX ||
	    !IS_ALIGNED(region_offset(&store), SMM_BLOCK_SIZE)) {
		printk(BIOS_ERR, "ASS: no usable SMMSTORE region\n");
		return false;
	}
	*handoff = (struct ass_handoff) {
		.signature = ASS_HANDOFF_SIGNATURE,
		.mailbox = address,
		.store_offset = region_offset(&store),
		.store_size = region_sz(&store),
		.capsule_ram_end = ram_end,
		.defer_writes = CONFIG(ASS_FLASH_RANGES) && !ass_store_recovered(),
	};
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	/* The GUID is only defined with DRIVERS_EFI_FW_INFO, which capsule updates need. */
	if (parse_uuid(handoff->capsule_guid, CONFIG_DRIVERS_EFI_MAIN_FW_GUID))
		handoff->capsule_ram_end = 0;
#endif
	if (CONFIG(ASS_SECURE_BOOT_KEYS))
		load_keys(handoff);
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
		"ASS metadata exceeds the room reserved for it");
	if (resume) {
		if (handoff->signature != ASS_HANDOFF_SIGNATURE ||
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
#if CONFIG(ASS_FLASH_RANGES)
	if (!ass_soc_ranges_active())
		return;
	struct lb_efi_variable_window *window = (void *)lb_new_record(header);
	*window = (struct lb_efi_variable_window) {
		.tag = LB_TAG_EFI_VARIABLE_WINDOW,
		.size = sizeof(*window),
		.spi_bar = ass_soc_spi_bar(),
		.offset = ASS_RUNTIME_WINDOW_START,
		.window_size = ASS_RUNTIME_WINDOW_SIZE,
	};
#endif
}
