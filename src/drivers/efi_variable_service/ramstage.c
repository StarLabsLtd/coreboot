/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <boot/coreboot_tables.h>
#include <boot_device.h>
#include <cbmem.h>
#include <commonlib/coreboot_tables.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <fmap.h>
#include <smmstore.h>
#include <string.h>
#include <uuid.h>
#if CONFIG(ASS_VBOOT_AB)
#include <security/vboot/misc.h>
#include <vb2_api.h>
#endif

#include "hob.h"

static bool service_prepared;

struct native_handoff {
	struct efi_variable_service_state state;
	struct hob_resource spi;
	struct service_info_hob store;
	struct native_capsule_info capsule;
};

static bool prepare_native_handoff(struct native_handoff *handoff, void *buffer)
{
	struct region_device store_rdev;
	struct region store;
	size_t block_size = SMM_BLOCK_SIZE;
	uintptr_t smram_base;
	size_t smram_size;
	const uintptr_t ram_end = (uintptr_t)cbmem_top();

	smm_region(&smram_base, &smram_size);
	if (!smram_size || ram_end <= 1 * MiB || ram_end > smram_base ||
	    ram_end > UINT32_MAX || fmap_locate_area("SMMSTORE", &store) ||
	    boot_device_rw_subregion(&store, &store_rdev) ||
	    region_offset(&store) > UINT32_MAX || region_sz(&store) > UINT32_MAX ||
	    !region_sz(&store) || !IS_ALIGNED(region_sz(&store), block_size) ||
	    !IS_ALIGNED(region_offset(&store), block_size))
		return false;
	if (CONFIG_SMMSTORE_BLOCK_SIZE == 0x1000 &&
	    efi_fv_store_block_size(&store_rdev, block_size, &block_size) != CB_SUCCESS)
		return false;
	*handoff = (struct native_handoff) {
		.state = {
			.signature = EFI_VARIABLE_SERVICE_STATE_SIGNATURE,
			.revision = EFI_VARIABLE_SERVICE_STATE_REVISION,
			.size = sizeof(handoff->state),
			.hob_base = (uintptr_t)&handoff->spi,
			.hob_size = sizeof(*handoff) - offsetof(struct native_handoff, spi),
			.service_info = (uintptr_t)&handoff->store,
			.spi_mmio_resource = (uintptr_t)&handoff->spi,
			.store_offset = region_offset(&store), .store_size = region_sz(&store),
			.store_block_size = block_size, .capsule_ram_end = ram_end,
		},
		.spi = {
			.header = { HOB_RESOURCE_DESCRIPTOR, sizeof(handoff->spi), 0 },
			.type = RESOURCE_MEMORY_MAPPED_IO, .size = 0x1000,
		},
		.store = {
			.revision = EFI_VARIABLE_SERVICE_INFO_REVISION,
			.size = sizeof(handoff->store), .buffer = (uintptr_t)buffer,
			.buffer_size = EFI_VARIABLE_SERVICE_BUFFER_SIZE,
		},
	};
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	{
		uint32_t version, lowest;

		efi_fw_versions(&version, &lowest);
#if CONFIG(ASS_VBOOT_AB)
		const struct vb2_context *ctx = vboot_get_context();

		handoff->capsule.boot_slot = ctx->flags & VB2_CONTEXT_RECOVERY_MODE ? 3 :
			(ctx->flags & VB2_CONTEXT_FW_SLOT_B ? 2 : 1);
#endif
		handoff->state.capsule_info = (uintptr_t)&handoff->capsule;
		handoff->capsule.base = (struct capsule_info_hob) {
			.revision = NATIVE_CAPSULE_INFO_REVISION,
			.size = sizeof(handoff->capsule),
			.flash_size = CONFIG_ROM_SIZE, .block_size = EFI_CAPSULE_BLOCK_SIZE,
			.lowest_supported_version = lowest,
		};
		if (parse_uuid(handoff->capsule.base.image_guid, EFI_MAIN_FW_GUID))
			return false;
	}
#endif
	return true;
}


void efi_variable_service_load(struct smm_runtime *runtime)
{
	uintptr_t base;
	size_t region_size;
	struct efi_variable_service_state *state;
	const size_t buffer_size = EFI_VARIABLE_SERVICE_BUFFER_SIZE;
	void *buffer;
	const struct cbmem_entry *entry;

	service_prepared = false;
	if (smm_subregion(SMM_SUBREGION_EFI_VARIABLE_SERVICE, &base, &region_size) ||
	    !base || base > UINT32_MAX || region_size < EFI_VARIABLE_SERVICE_STATE_AREA_SIZE)
		return;
	state = (void *)base;
	_Static_assert(sizeof(struct native_handoff) <= EFI_VARIABLE_SERVICE_STATE_AREA_SIZE,
		"Native ASS metadata exceeds its reserved page");
	buffer = cbmem_add(CBMEM_ID_EFI_VARIABLE_SERVICE, buffer_size);
	entry = cbmem_entry_find(CBMEM_ID_EFI_VARIABLE_SERVICE);
	if (!buffer || !entry || cbmem_entry_size(entry) != buffer_size) {
		printk(BIOS_ERR, "EFI variable service communication buffer unavailable\n");
		return;
	}
	if (acpi_is_wakeup_s3()) {
		const struct native_handoff *handoff = (const void *)base;

		if (state->signature != EFI_VARIABLE_SERVICE_STATE_SIGNATURE ||
		    state->revision != EFI_VARIABLE_SERVICE_STATE_REVISION ||
		    state->size != sizeof(*state) ||
		    state->capsule_ram_end != (uintptr_t)cbmem_top() ||
		    state->hob_base != (uintptr_t)&handoff->spi ||
		    state->hob_size != sizeof(*handoff) - offsetof(struct native_handoff, spi) ||
		    state->service_info != (uintptr_t)&handoff->store ||
		    state->spi_mmio_resource != (uintptr_t)&handoff->spi ||
		    handoff->store.buffer != (uintptr_t)buffer ||
		    handoff->store.buffer_size != buffer_size) {
			printk(BIOS_ERR, "EFI variable service state is invalid after S3\n");
			return;
		}
	} else if (!prepare_native_handoff((void *)base, buffer)) {
		printk(BIOS_ERR, "EFI variable service handoff failed\n");
		return;
	}
	struct efi_variable_service_buffer *header = buffer;
	memset(buffer, 0, EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE);
	header->signature = EFI_VARIABLE_SERVICE_BUFFER_SIGNATURE;
	header->revision = EFI_VARIABLE_SERVICE_REVISION;
	header->header_size = EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE;
	header->state = EFI_VARIABLE_SERVICE_BUFFER_IDLE;

	runtime->efi_variable_service_base = (uintptr_t)state;
	runtime->efi_variable_service_size = sizeof(*state);
	runtime->efi_variable_service_buffer = (uintptr_t)buffer;
	runtime->efi_variable_service_buffer_size = buffer_size;
	runtime->efi_variable_service_s3_resume = acpi_is_wakeup_s3();
	service_prepared = true;
}

void lb_efi_variable_service(struct lb_header *header)
{
	const struct cbmem_entry *entry;

	if (!service_prepared)
		return;
	entry = cbmem_entry_find(CBMEM_ID_EFI_VARIABLE_SERVICE);
	if (!entry)
		return;

	struct lb_efi_variable_service *service = (void *)lb_new_record(header);
	service->tag = LB_TAG_EFI_VARIABLE_SERVICE;
	service->size = sizeof(*service);
	service->revision = EFI_VARIABLE_SERVICE_REVISION;
	service->apm_cmd = EFI_VARIABLE_SERVICE_APM_CMD;
	service->flags = 0;
	service->communication_buffer = (uintptr_t)cbmem_entry_start(entry);
	service->communication_buffer_size = cbmem_entry_size(entry);
}
