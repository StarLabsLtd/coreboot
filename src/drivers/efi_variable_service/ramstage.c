/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <boot/coreboot_tables.h>
#include <boot_device.h>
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

#include "state.h"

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
	if (CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)) {
		uint32_t version;

		efi_fw_versions(&version, &state->capsule_version_floor);
		if (parse_uuid(state->capsule_guid, CONFIG_DRIVERS_EFI_MAIN_FW_GUID))
			state->capsule_ram_end = 0;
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

	if (smm_subregion(SMM_SUBREGION_EFI_VARIABLE_SERVICE, &base, &region_size) ||
	    !base || base > UINT32_MAX || region_size < EFI_VARIABLE_SERVICE_STATE_AREA_SIZE ||
	    region_size - 1 > UINT32_MAX - base)
		return;
	state = (void *)base;
	static_assert(sizeof(*state) <= EFI_VARIABLE_SERVICE_STATE_AREA_SIZE,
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
		    (state->capsule_ram_end &&
		     state->capsule_ram_end != (uintptr_t)cbmem_top()) ||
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
}

static struct lb_efi_variable_service *service_record;

void lb_reserve_efi_variable_service(struct lb_header *header)
{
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

/* Walk the table once, using the sizes captured in the header snapshot. */
static bool scan_service_table(struct lb_header *header, const struct lb_header *snapshot,
			       size_t capacity, uintptr_t buffer_base,
			       struct lb_efi_variable_service **slot)
{
	if (capacity < sizeof(*header) || memcmp(snapshot->signature, "LBIO", 4) ||
	    snapshot->header_bytes != sizeof(*header) ||
	    snapshot->table_bytes > capacity - sizeof(*header) ||
	    ipchksum(header, sizeof(*header)) ||
	    ipchksum(header + 1, snapshot->table_bytes) != snapshot->table_checksum)
		return false;

	size_t matches = 0;
	uint8_t *cursor = (void *)(header + 1);
	size_t remaining = snapshot->table_bytes;
	for (uint32_t i = 0; i < snapshot->table_entries; i++) {
		struct lb_record *record = (void *)cursor;

		if (remaining < sizeof(*record))
			return false;
		const uint32_t size = record->size;
		if (size < sizeof(*record) || size > remaining ||
		    !IS_ALIGNED(size, LB_ENTRY_ALIGN))
			return false;
		if (slot && size == sizeof(**slot) &&
		    service_slot_matches((void *)record, buffer_base)) {
			matches++;
			*slot = (void *)record;
		}

		cursor += size;
		remaining -= size;
	}

	if (matches > 1)
		*slot = NULL;
	return !remaining;
}

/* Stay inside the table that the first walk validated. */
static void withdraw_capsules(struct lb_header *header, const struct lb_header *snapshot)
{
	uint8_t *cursor = (void *)(header + 1);
	size_t remaining = snapshot->table_bytes;

	for (uint32_t i = 0; i < snapshot->table_entries; i++) {
		struct lb_record *record = (void *)cursor;

		if (remaining < sizeof(*record))
			return;
		const uint32_t size = record->size;
		if (size < sizeof(*record) || size > remaining)
			return;

		switch (record->tag) {
		case LB_TAG_EFI_FW_INFO:
		case LB_TAG_CAPSULE:
		case LB_TAG_CAPSULE_SMMSTORE:
			record->tag = LB_TAG_UNUSED;
			break;
		case LB_TAG_CAPSULE_DELIVERY_POLICY:
			if (size == sizeof(struct lb_capsule_delivery_policy)) {
				struct lb_capsule_delivery_policy *policy = (void *)record;

				policy->allowed_transports = 0;
				policy->max_nonpopulate = 0;
			}
			break;
		}
		cursor += size;
		remaining -= size;
	}
}

void efi_variable_service_publish(bool ready, bool capsule_ready)
{
	const struct cbmem_entry *table = cbmem_entry_find(CBMEM_ID_CBTABLE);
	if (!table)
		return;

	uintptr_t buffer_base = 0;
	if (ready) {
		const struct cbmem_entry *buffer = cbmem_entry_find(CBMEM_ID_ASS);

		if (buffer && cbmem_entry_size(buffer) == EFI_VARIABLE_SERVICE_BUFFER_SIZE)
			buffer_base = (uintptr_t)cbmem_entry_start(buffer);
	}

	if (cbmem_entry_size(table) < sizeof(struct lb_header))
		return;

	struct lb_header *header = cbmem_entry_start(table);
	/* The table sits in memory that devices may write, so size it only from this copy. */
	const struct lb_header snapshot = *header;
	struct lb_efi_variable_service *record = NULL;
	const bool find_slot = (service_record || acpi_is_wakeup_s3()) &&
		(!ready || buffer_base);
	/* Capsule records must be withdrawn even when the ASS slot is unavailable. */
	const bool hide_capsules = CONFIG(DRIVERS_EFI_UPDATE_CAPSULES) &&
				   (!capsule_ready || !buffer_base);

	if (!scan_service_table(header, &snapshot, cbmem_entry_size(table), buffer_base,
				find_slot ? &record : NULL))
		return;

	if (hide_capsules)
		withdraw_capsules(header, &snapshot);

	const uint32_t tag = ready ? LB_TAG_EFI_VARIABLE_SERVICE : LB_TAG_UNUSED;
	if (record && service_record) {
		*record = (struct lb_efi_variable_service) {
			.tag = tag,
			.size = sizeof(*record),
			.revision = EFI_VARIABLE_SERVICE_REVISION,
			.apm_cmd = EFI_VARIABLE_SERVICE_APM_CMD,
			.communication_buffer = buffer_base,
			.communication_buffer_size = EFI_VARIABLE_SERVICE_BUFFER_SIZE,
		};
	} else if (record) {
		/* Keep the revision 1 binding so a later successful resume can republish it. */
		record->tag = tag;
	}

	if (record || hide_capsules) {
		header->table_checksum = ipchksum(header + 1, snapshot.table_bytes);
		header->header_checksum = 0;
		header->header_checksum = ipchksum(header, sizeof(*header));
	}
}
