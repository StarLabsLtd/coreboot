/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <commonlib/authvar_service.h>
#include <commonlib/region.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <drivers/efi/efivars.h>
#include <device/pci_def.h>
#include <device/pci_ops.h>
#include <efi_variable_service.h>
#include <fmap_config.h>
#include <intelblocks/fast_spi.h>
#include <soc/pci_devs.h>
#include <string.h>

#include "state.h"
#include "capsule_store.h"
#include "wire.h"
#include "native_capsule_source.h"
#include "native_capsule.h"
#include "native_smm.h"
#include "native_variables.h"

#include <Uefi/UefiMultiPhase.h>

enum service_state { SERVICE_NOT_INITIALIZED, SERVICE_READY, SERVICE_FAILED };

static enum service_state current_state;
static struct efi_variable_service_state *service;
static uintptr_t sealed_spi_bar;
static struct region_device variable_store_device;
static uint8_t variable_store_buffer[MAX_UNSAFE(CONFIG_SMMSTORE_BLOCK_SIZE,
					      EFI_CAPSULE_BLOCK_SIZE)];

static void *native_arena;
static struct ass_mm_capsule native_capsule;

#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
static uint8_t capsule_readback[EFI_CAPSULE_BLOCK_SIZE];

static uint32_t capsule_program(uint32_t offset, const struct efi_capsule_range *ranges,
				uint32_t count, uint8_t *image, uint32_t check_only)
{
	static_assert(FMAP_SECTION_SMMSTORE_START % EFI_CAPSULE_BLOCK_SIZE == 0 &&
		       FMAP_SECTION_SMMSTORE_SIZE % EFI_CAPSULE_BLOCK_SIZE == 0,
		       "Authenticated variable store must occupy whole capsule erase blocks");
	/* Neither a signed BIOS fallback nor a public command may replace live keys/FTW. */
	if (offset >= FMAP_SECTION_SMMSTORE_START &&
	    offset < FMAP_SECTION_SMMSTORE_START + FMAP_SECTION_SMMSTORE_SIZE)
		return EFI_VARIABLE_SERVICE_RET_SUCCESS;
	if (!efi_variable_service_flash_allowed())
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	const struct region block = region_create(offset, EFI_CAPSULE_BLOCK_SIZE);
	const bool protected = fast_spi_range_write_protected(&block);
	const struct region_device *flash = boot_device_rw();

	if (protected)
		return efi_capsule_program_block(flash, offset, EFI_CAPSULE_BLOCK_SIZE, ranges,
				count, image, capsule_readback, false) ?
			EFI_VARIABLE_SERVICE_RET_FAILURE : EFI_VARIABLE_SERVICE_RET_SUCCESS;
	if (check_only)
		return EFI_VARIABLE_SERVICE_RET_SUCCESS;
	struct efi_variable_service_spi_window window;

	if (!efi_variable_service_spi_begin(&window))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	int ret = efi_capsule_program_block(flash, offset, EFI_CAPSULE_BLOCK_SIZE,
					   ranges, count, image, capsule_readback, true);
	/* Programming has not succeeded if write protection stayed open. */
	if (!efi_variable_service_spi_end(&window))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	return ret ?
		EFI_VARIABLE_SERVICE_RET_FAILURE : EFI_VARIABLE_SERVICE_RET_SUCCESS;
}
#endif

static int prepare_store(void)
{
	struct region region;
	uintptr_t buffer_base;
	size_t buffer_size;

	smm_get_efi_variable_service_buffer(&buffer_base, &buffer_size);
	if (service->buffer != buffer_base || buffer_size != EFI_VARIABLE_SERVICE_BUFFER_SIZE ||
	    region_create_untrusted(&region, service->store_offset, service->store_size) ||
	    boot_device_rw_subregion(&region, &variable_store_device))
		return -1;
	if (service->store_block_size != CONFIG_SMMSTORE_BLOCK_SIZE &&
	    !(CONFIG_SMMSTORE_BLOCK_SIZE == 0x1000 && service->store_block_size == 0x10000))
		return -1;

	return 0;
}

static int get_service(void)
{
	uintptr_t base;
	size_t size;

	smm_get_efi_variable_service(&base, &size);
	if (!base || size != sizeof(*service))
		return -1;
	service = (void *)base;
	if (service->signature != EFI_VARIABLE_SERVICE_STATE_SIGNATURE)
		return -1;
	return 0;
}

bool efi_variable_service_spi_bar_valid(uintptr_t bar)
{
	/* Before trusted finalization, PCI resource assignment may still change BAR0. */
	return !sealed_spi_bar || bar == sealed_spi_bar;
}

uintptr_t efi_variable_service_spi_bar(void)
{
	return sealed_spi_bar;
}

bool efi_variable_service_flash_allowed(void)
{
	const uintptr_t bar = pci_read_config32(PCH_DEV_SPI, PCI_BASE_ADDRESS_0) &
			      ~PCI_BASE_ADDRESS_MEM_ATTR_MASK;

	if (efi_variable_service_spi_bar_valid(bar))
		return true;
	printk(BIOS_ERR, "EFI variable service: SPI BAR0 changed after finalization\n");
	return false;
}

static int update_spi_bar(void)
{
	uintptr_t smram_base;
	size_t smram_size;
	uint32_t bar;

	/* A resume that fails below must not fall back to whatever BAR0 holds now. */
	if (smm_efi_variable_service_is_s3_resume())
		sealed_spi_bar = service->spi_bar;
	bar = pci_read_config32(PCH_DEV_SPI, PCI_BASE_ADDRESS_0);
	if (bar & PCI_BASE_ADDRESS_SPACE_IO)
		return -1;
	bar &= ~0xfff;
	if (!bar)
		return -1;
	smm_region(&smram_base, &smram_size);
	const struct region spi_region = region_create(bar, 0x1000);
	const struct region smram_region = region_create(smram_base, smram_size);
	if (region_overlap(&spi_region, &smram_region))
		return -1;
	if (smm_efi_variable_service_is_s3_resume() && service->spi_bar != bar)
		return -1;

	sealed_spi_bar = bar;
	service->spi_bar = bar;
	return 0;
}

int efi_variable_service_finalize(void)
{
	if (current_state == SERVICE_READY)
		return CONFIG(DRIVERS_EFI_UPDATE_CAPSULES) && !native_capsule.platform ?
		       EFI_VARIABLE_SERVICE_CAPSULE_UNAVAILABLE : 0;
	if (current_state == SERVICE_FAILED)
		return -1;
	current_state = SERVICE_FAILED;
	if (get_service())
		return -1;
	if (update_spi_bar())
		return -1;
	if (prepare_store())
		return -1;
	/* Finish a legacy conversion before choosing the store geometry again. */
	if (!smm_efi_variable_service_is_s3_resume()) {
		const enum efi_fv_migration migration = efi_fv_migration_recover(
			&variable_store_device, variable_store_buffer,
			sizeof(variable_store_buffer));

		if (migration == EFI_FV_MIGRATION_FAILED)
			return -1;
		if (migration == EFI_FV_MIGRATION_DONE)
			return EFI_VARIABLE_SERVICE_REBOOT_REQUIRED;
	}
	uintptr_t arena;
	size_t arena_size;
	if (smm_subregion(SMM_SUBREGION_EFI_VARIABLE_SERVICE, &arena, &arena_size) ||
	    arena_size <= sizeof(*service))
		return -1;
	const struct ass_capsule_platform *platform = NULL;
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	platform = ass_native_smm_capsule_platform(service, capsule_program);
#endif
	const size_t metadata = EFI_VARIABLE_SERVICE_STATE_AREA_SIZE;
	if (arena_size <= metadata)
		return -1;
	void *owner_arena = (void *)(arena + metadata);
	const bool resume = smm_efi_variable_service_is_s3_resume();
	const uint64_t status = ass_native_smm_start(owner_arena, arena_size - metadata,
		&variable_store_device, service->store_block_size, 0x10000, resume);

	if (!resume && (status == PAYLOAD_MM_AUTHVAR_STATUS_COMPROMISED_DATA ||
	    status == PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED) &&
	    fast_spi_wpd_status() &&
	    efi_fv_reinitialize(&variable_store_device,
				CONFIG_SMMSTORE_BLOCK_SIZE) == CB_SUCCESS)
		return EFI_VARIABLE_SERVICE_REBOOT_REQUIRED;
	if (status)
		return -1;

	native_arena = owner_arena;
	if (platform) {
		static struct ass_capsule_source source;

		native_capsule = (struct ass_mm_capsule) {
			.source = &source, .platform = platform, .image = variable_store_buffer,
		};
		if (!ass_native_smm_bind_capsule(native_arena, &native_capsule, resume))
			native_capsule.platform = NULL;
	}
	if (!smm_efi_variable_service_is_s3_resume() && CONFIG_SMMSTORE_BLOCK_SIZE == 0x1000 &&
	    service->store_block_size == 0x10000 &&
	    efi_fv_migration_supported(&variable_store_device)) {
		/* The native owner has settled legacy FTW and validated the records. */
		const enum efi_fv_migration migration = efi_fv_migrate_4k(
			&variable_store_device, variable_store_buffer,
			sizeof(variable_store_buffer));

		if (migration == EFI_FV_MIGRATION_FAILED)
			return -1;
		if (migration == EFI_FV_MIGRATION_DONE)
			return EFI_VARIABLE_SERVICE_REBOOT_REQUIRED;
	}
	current_state = SERVICE_READY;
	if (CONFIG(DRIVERS_EFI_UPDATE_CAPSULES) && !native_capsule.platform) {
		/* A resume must not activate a capsule owner that failed cold admission. */
		service->capsule_ram_end = 0;
		printk(BIOS_WARNING, "ASS: capsule service unavailable\n");
		return EFI_VARIABLE_SERVICE_CAPSULE_UNAVAILABLE;
	}
	return 0;
}

uint32_t efi_variable_service_communicate(void)
{
	uintptr_t buffer_base;
	size_t buffer_size;

	/* A client that kept its mailbox across S3 still needs an answer. */
	if (current_state != SERVICE_READY || !service)
		return efi_variable_service_refuse();
	smm_get_efi_variable_service_buffer(&buffer_base, &buffer_size);
	if (!buffer_base || buffer_size != EFI_VARIABLE_SERVICE_BUFFER_SIZE)
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	return ass_native_smm_communicate(native_arena, (void *)buffer_base, buffer_size,
		native_capsule.platform ? &native_capsule : NULL);
}

uint32_t efi_variable_service_refuse(void)
{
	uintptr_t buffer_base;
	size_t buffer_size;

	/* Only the mailbox is needed, so this also works while the owner is not. */
	smm_get_efi_variable_service_buffer(&buffer_base, &buffer_size);
	if (!buffer_base || buffer_size != EFI_VARIABLE_SERVICE_BUFFER_SIZE ||
	    buffer_base % _Alignof(struct efi_variable_service_buffer))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;

	/* Without a response the client would wait for a request nobody will serve. */
	struct efi_variable_service_buffer *buffer = (void *)buffer_base;
	if (buffer->signature == EFI_VARIABLE_SERVICE_BUFFER_SIGNATURE &&
	    buffer->revision == EFI_VARIABLE_SERVICE_REVISION &&
	    buffer->header_size == EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE &&
	    __atomic_load_n(&buffer->state, __ATOMIC_ACQUIRE) ==
	    EFI_VARIABLE_SERVICE_BUFFER_REQUEST) {
		buffer->status = PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR;
		buffer->response_size = 0;
		__atomic_store_n(&buffer->state, EFI_VARIABLE_SERVICE_BUFFER_RESPONSE,
				 __ATOMIC_RELEASE);
	}
	return EFI_VARIABLE_SERVICE_RET_FAILURE;
}

bool efi_variable_service_ready(void)
{
	return current_state == SERVICE_READY;
}

bool efi_variable_service_boot_access_allowed(void)
{
	bool allowed;

	if (current_state != SERVICE_READY || smm_efi_variable_service_is_s3_resume() ||
	    !efi_variable_service_request_allowed())
		return false;

	return ass_native_smm_boot_access(native_arena, &allowed) && allowed;
}

enum cb_err efi_variable_service_get_uint(const char *name, uint32_t *value)
{
	bool allowed;

	if (!name || !value)
		return CB_ERR_ARG;
	if (current_state != SERVICE_READY)
		return CB_ERR_NOT_IMPLEMENTED;
	if (!ass_native_smm_boot_access(native_arena, &allowed))
		return CB_EFI_ACCESS_ERROR;
	return allowed ? ass_native_smm_option(native_arena, name, value, false) :
		CB_ERR_NOT_IMPLEMENTED;
}

enum cb_err efi_variable_service_set_uint(const char *name, uint32_t value)
{
	if (!name || current_state != SERVICE_READY)
		return CB_EFI_ACCESS_ERROR;
	return ass_native_smm_option(native_arena, name, &value, true);
}
