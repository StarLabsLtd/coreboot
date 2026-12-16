/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <boot/coreboot_tables.h>
#include <boot_device.h>
#include <cbmem.h>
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

#include "state.h"

static uintptr_t mailbox;

static bool prepare_service(struct efi_variable_service_state *state, uintptr_t buffer)
{
	struct region_device store_rdev;
	struct region store;
	size_t block_size = SMM_BLOCK_SIZE;
	uintptr_t smram_base;
	size_t smram_size;
	const uintptr_t ram_end = (uintptr_t)cbmem_top();

	smm_region(&smram_base, &smram_size);
	/* SMRR can only cover a naturally aligned power-of-two range. */
	if (!smram_size || !IS_POWER_OF_2(smram_size) || !IS_ALIGNED(smram_base, smram_size) ||
	    ram_end <= 1 * MiB || ram_end > smram_base || ram_end > UINT32_MAX ||
	    fmap_locate_area("SMMSTORE", &store) ||
	    boot_device_rw_subregion(&store, &store_rdev) ||
	    region_offset(&store) > UINT32_MAX || region_sz(&store) > UINT32_MAX ||
	    !region_sz(&store) || !IS_ALIGNED(region_sz(&store), block_size) ||
	    !IS_ALIGNED(region_offset(&store), block_size))
		return false;
	if (CONFIG_SMMSTORE_BLOCK_SIZE == 0x1000 &&
	    efi_fv_store_block_size(&store_rdev, block_size, &block_size) != CB_SUCCESS)
		return false;
	*state = (struct efi_variable_service_state) {
		.signature = EFI_VARIABLE_SERVICE_STATE_SIGNATURE,
		.buffer = buffer,
		.store_offset = region_offset(&store),
		.store_size = region_sz(&store),
		.store_block_size = block_size,
		.capsule_ram_end = ram_end,
	};
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	if (parse_uuid(state->capsule_guid, CONFIG_DRIVERS_EFI_MAIN_FW_GUID))
		state->capsule_ram_end = 0;
#endif
	return true;
}

void efi_variable_service_load(struct smm_runtime *runtime)
{
	uintptr_t base;
	size_t region_size;
	struct efi_variable_service_state *state;
	const size_t buffer_size = EFI_VARIABLE_SERVICE_BUFFER_SIZE;
	const bool resume = acpi_is_wakeup_s3();
	void *buffer;
	const struct cbmem_entry *entry;

	buffer = cbmem_add(CBMEM_ID_ASS, buffer_size);
	entry = cbmem_entry_find(CBMEM_ID_ASS);
	if (!buffer || !entry || cbmem_entry_size(entry) != buffer_size ||
	    (uintptr_t)buffer > UINT32_MAX - (buffer_size - 1) ||
	    !IS_ALIGNED((uintptr_t)buffer, _Alignof(struct efi_variable_service_buffer))) {
		printk(BIOS_ERR, "EFI variable service communication buffer unavailable\n");
		return;
	}

	/* Give SMM a mailbox for refusal even if the owner cannot start. */
	struct efi_variable_service_buffer *header = buffer;
	memset(buffer, 0, EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE);
	header->signature = EFI_VARIABLE_SERVICE_BUFFER_SIGNATURE;
	header->revision = EFI_VARIABLE_SERVICE_REVISION;
	header->header_size = EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE;
	header->state = EFI_VARIABLE_SERVICE_BUFFER_IDLE;

	mailbox = (uintptr_t)buffer;
	runtime->efi_variable_service_buffer = mailbox;
	runtime->efi_variable_service_buffer_size = buffer_size;
	runtime->efi_variable_service_s3_resume = resume;

	if (smm_subregion(SMM_SUBREGION_EFI_VARIABLE_SERVICE, &base, &region_size) ||
	    !base || base > UINT32_MAX || region_size < EFI_VARIABLE_SERVICE_STATE_AREA_SIZE ||
	    region_size - 1 > UINT32_MAX - base)
		return;
	state = (void *)base;
	static_assert(sizeof(*state) <= EFI_VARIABLE_SERVICE_STATE_AREA_SIZE,
		"ASS metadata exceeds its reserved page");
	if (resume) {
		if (state->signature != EFI_VARIABLE_SERVICE_STATE_SIGNATURE ||
		    (state->capsule_ram_end &&
		     state->capsule_ram_end != (uintptr_t)cbmem_top()) ||
		    state->buffer != mailbox) {
			state->signature = 0;
			printk(BIOS_ERR, "EFI variable service state is invalid after S3\n");
		}
	} else if (!prepare_service(state, mailbox)) {
		state->signature = 0;
		printk(BIOS_ERR, "EFI variable service handoff failed\n");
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
		.revision = EFI_VARIABLE_SERVICE_REVISION,
		.apm_cmd = APM_CNT_EFI_VARIABLE_SERVICE,
		.communication_buffer = mailbox,
		.communication_buffer_size = EFI_VARIABLE_SERVICE_BUFFER_SIZE,
	};
}
