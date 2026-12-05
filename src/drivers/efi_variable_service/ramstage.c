/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <boot/coreboot_tables.h>
#include <boot_device.h>
#include <bootmem.h>
#include <cbmem.h>
#include <commonlib/bsd/ipchksum.h>
#include <commonlib/coreboot_tables.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <fmap.h>
#include <smmstore.h>
#include <string.h>
#include <uuid.h>
#include <vendorcode/amd/opensil/opensil.h>

#include "state.h"

static struct efi_variable_service_state *service_state;

bool efi_variable_service_ram_ready(void)
{
	if (!CONFIG(SOC_AMD_PHOENIX_OPENSIL) || !CONFIG(DRIVERS_EFI_UPDATE_CAPSULES))
		return true;

	const size_t end = CONFIG_EARLY_RESERVED_DRAM_BASE;

	return end > 1 * MiB && bootmem_region_targets_type(1 * MiB, end - 1 * MiB,
							BM_MEM_RAM);
}

static bool prepare_service(struct efi_variable_service_state *state, uintptr_t buffer)
{
	struct region_device store_rdev;
	struct region store;
	size_t block_size = SMM_BLOCK_SIZE;
	uintptr_t smram_base;
	size_t smram_size;
	const uintptr_t ram_end = CONFIG(SOC_AMD_PHOENIX_OPENSIL) ?
		CONFIG_EARLY_RESERVED_DRAM_BASE : (uintptr_t)cbmem_top();

	smm_region(&smram_base, &smram_size);
	if (!smram_size || ram_end <= 1 * MiB || ram_end > smram_base ||
	    ram_end > (uintptr_t)cbmem_top() || ram_end > UINT32_MAX || fmap_locate_area("SMMSTORE", &store) ||
	    boot_device_rw_subregion(&store, &store_rdev) ||
	    region_offset(&store) > UINT32_MAX || region_sz(&store) > UINT32_MAX ||
	    !region_sz(&store) || !IS_ALIGNED(region_sz(&store), block_size) ||
	    !IS_ALIGNED(region_offset(&store), block_size))
		return false;
	if (CONFIG(SOC_AMD_PHOENIX_OPENSIL) && CONFIG(DRIVERS_EFI_UPDATE_CAPSULES) &&
	    !opensil_memory_region_is_ram(1 * MiB, ram_end - 1 * MiB))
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
	if (CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)) {
		uint32_t version;

		efi_fw_versions(&version, &state->capsule_version_floor);
		if (parse_uuid(state->capsule_guid, CONFIG_DRIVERS_EFI_MAIN_FW_GUID))
			return false;
	}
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

	service_state = NULL;
	if (smm_subregion(SMM_SUBREGION_EFI_VARIABLE_SERVICE, &base, &region_size) ||
	    !base || base > UINT32_MAX || region_size < EFI_VARIABLE_SERVICE_STATE_AREA_SIZE ||
	    region_size - 1 > UINT32_MAX - base)
		return;
	state = (void *)base;
	_Static_assert(sizeof(*state) <= EFI_VARIABLE_SERVICE_STATE_AREA_SIZE,
		"Native ASS metadata exceeds its reserved page");
	buffer = cbmem_add(CBMEM_ID_ASS, buffer_size);
	entry = cbmem_entry_find(CBMEM_ID_ASS);
	if (!buffer || !entry || cbmem_entry_size(entry) != buffer_size ||
	    (uintptr_t)buffer > UINT32_MAX - (buffer_size - 1)) {
		printk(BIOS_ERR, "EFI variable service communication buffer unavailable\n");
		return;
	}
	if (acpi_is_wakeup_s3()) {
		if (state->signature != EFI_VARIABLE_SERVICE_STATE_SIGNATURE ||
		    state->capsule_ram_end != (uintptr_t)cbmem_top() ||
		    state->buffer != (uintptr_t)buffer) {
			printk(BIOS_ERR, "EFI variable service state is invalid after S3\n");
			return;
		}
	} else if (!prepare_service(state, (uintptr_t)buffer)) {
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
	service_state = state;
}

static struct lb_efi_variable_service *service_record;

static bool save_capsule_ram(const struct range_entry *range, void *arg)
{
	struct efi_variable_service_state *state = arg;
	const uint64_t start = MAX((uint64_t)MiB, range_entry_base(range));
	const uint64_t end = MIN((uint64_t)state->capsule_ram_end, range_entry_end(range));

	if (range_entry_tag(range) != BM_MEM_RAM || start >= end || end - start <= CONFIG_ROM_SIZE)
		return true;
	if (state->capsule_ram_count == ARRAY_SIZE(state->capsule_ram))
		return false;

	state->capsule_ram[state->capsule_ram_count++] = (struct capsule_ram_range) { start, end };
	return true;
}

void lb_reserve_efi_variable_service(struct lb_header *header)
{
	if (!service_state)
		return;

	/* The payload allocates capsule pages from the RAM in this table. */
	if (CONFIG(DRIVERS_EFI_UPDATE_CAPSULES) && !CONFIG(SOC_AMD_PHOENIX_OPENSIL)) {
		service_state->capsule_ram_count = 0;
		if (bootmem_walk_os_mem(save_capsule_ram, service_state)) {
			service_state->capsule_ram_count = 0;
			printk(BIOS_WARNING, "EFI capsule RAM map exceeds ASS capacity\n");
		}
	}

	/* Finalization runs after the table is written. Keep its layout stable. */
	service_record = (void *)lb_new_record(header);
	*service_record = (struct lb_efi_variable_service) {
		.tag = LB_TAG_UNUSED,
		.size = sizeof(*service_record),
	};
}

static bool service_slot_matches(const struct lb_efi_variable_service *record,
				 uintptr_t buffer_base)
{
	/* A missing wake vector can make ramstage write a fresh table on S3. */
	if (service_record)
		return record == service_record && record->tag == LB_TAG_UNUSED;

	return (record->tag == LB_TAG_EFI_VARIABLE_SERVICE || record->tag == LB_TAG_UNUSED) &&
		record->revision == EFI_VARIABLE_SERVICE_REVISION &&
		record->apm_cmd == EFI_VARIABLE_SERVICE_APM_CMD && !record->flags &&
		record->communication_buffer &&
		record->communication_buffer_size == EFI_VARIABLE_SERVICE_BUFFER_SIZE &&
		(!buffer_base || record->communication_buffer == buffer_base);
}

static struct lb_efi_variable_service *table_service_slot(struct lb_header *header,
							 size_t capacity, uintptr_t buffer_base)
{
	if (capacity < sizeof(*header) || memcmp(header->signature, "LBIO", 4) ||
	    header->header_bytes != sizeof(*header) ||
	    header->table_bytes > capacity - sizeof(*header) ||
	    ipchksum(header, sizeof(*header)) ||
	    ipchksum(header + 1, header->table_bytes) != header->table_checksum)
		return NULL;

	struct lb_efi_variable_service *slot = NULL;
	uint8_t *cursor = (void *)(header + 1);
	size_t remaining = header->table_bytes;
	for (uint32_t i = 0; i < header->table_entries; i++) {
		const struct lb_record *record = (const void *)cursor;

		if (remaining < sizeof(*record) || record->size < sizeof(*record) ||
		    record->size > remaining || !IS_ALIGNED(record->size, LB_ENTRY_ALIGN))
			return NULL;
		if (record->size == sizeof(*slot) && service_slot_matches((void *)cursor, buffer_base)) {
			if (slot)
				return NULL;
			slot = (void *)cursor;
		}
		cursor += record->size;
		remaining -= record->size;
	}

	return remaining ? NULL : slot;
}

void efi_variable_service_publish(bool ready)
{
	const struct cbmem_entry *table = cbmem_entry_find(CBMEM_ID_CBTABLE);
	if (!table || (!service_record && !acpi_is_wakeup_s3()))
		return;

	uintptr_t buffer_base = 0;
	if (ready) {
		const struct cbmem_entry *buffer = cbmem_entry_find(CBMEM_ID_ASS);
		if (!buffer || cbmem_entry_size(buffer) != EFI_VARIABLE_SERVICE_BUFFER_SIZE)
			return;
		buffer_base = (uintptr_t)cbmem_entry_start(buffer);
		if (!buffer_base)
			return;
	}

	struct lb_header *header = cbmem_entry_start(table);
	struct lb_efi_variable_service *record = table_service_slot(header, cbmem_entry_size(table),
								  buffer_base);
	const uint32_t tag = ready ? LB_TAG_EFI_VARIABLE_SERVICE : LB_TAG_UNUSED;
	if (!record || record->tag == tag)
		return;

	if (service_record) {
		*record = (struct lb_efi_variable_service) {
			.tag = tag,
			.size = sizeof(*record),
			.revision = EFI_VARIABLE_SERVICE_REVISION,
			.apm_cmd = EFI_VARIABLE_SERVICE_APM_CMD,
			.communication_buffer = buffer_base,
			.communication_buffer_size = EFI_VARIABLE_SERVICE_BUFFER_SIZE,
		};
	} else {
		/* Keep the R1 binding so a later successful resume can republish it. */
		record->tag = tag;
	}
	lb_update_checksums(header);
}
