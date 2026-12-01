/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
#include <commonlib/region.h>
#include <cpu/x86/smm.h>
#include <drivers/efi/efivars.h>
#include <device/pci_def.h>
#include <device/pci_ops.h>
#include <efi_variable_service.h>
#include <fmap_config.h>
#include <intelblocks/fast_spi.h>
#include <soc/pci_devs.h>
#include <string.h>

#include "hob.h"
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
	bool allow_erase = true;

	_Static_assert(FMAP_SECTION_SMMSTORE_START % EFI_CAPSULE_BLOCK_SIZE == 0 &&
		       FMAP_SECTION_SMMSTORE_SIZE % EFI_CAPSULE_BLOCK_SIZE == 0,
		       "Authenticated variable store must occupy whole capsule erase blocks");
	/* Neither a signed BIOS fallback nor a public command may replace live keys/FTW. */
	if (offset >= FMAP_SECTION_SMMSTORE_START &&
	    offset < FMAP_SECTION_SMMSTORE_START + FMAP_SECTION_SMMSTORE_SIZE)
		return EFI_VARIABLE_SERVICE_RET_SUCCESS;
#if CONFIG(SMMSTORE_SRK_PIN)
	const size_t fmap_start = ALIGN_DOWN(FMAP_SECTION_FMAP_START, EFI_CAPSULE_BLOCK_SIZE);
	const size_t fmap_end = ALIGN_UP(FMAP_SECTION_FMAP_START + FMAP_SECTION_FMAP_SIZE,
				       EFI_CAPSULE_BLOCK_SIZE);
	/* The enrolled pin is platform state, never capsule-owned image data. */
	if (offset < FMAP_SECTION_SRK_PIN_V1_START + FMAP_SECTION_SRK_PIN_V1_SIZE &&
	    FMAP_SECTION_SRK_PIN_V1_START < (uint64_t)offset + EFI_CAPSULE_BLOCK_SIZE)
		return EFI_VARIABLE_SERVICE_RET_SUCCESS;
	if (offset < fmap_end && fmap_start < (uint64_t)offset + EFI_CAPSULE_BLOCK_SIZE)
		allow_erase = false;
#endif
	/* Preflight immutable blocks before the first destructive operation. */
	if (check_only && allow_erase)
		return EFI_VARIABLE_SERVICE_RET_SUCCESS;
	bool restore = false;

	if (allow_erase && !efi_variable_service_spi_begin(&restore))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	int ret = efi_capsule_program_block(boot_device_rw(), offset, EFI_CAPSULE_BLOCK_SIZE,
					   ranges, count, image, capsule_readback, allow_erase);
	efi_variable_service_spi_end(restore);
	return ret ?
		EFI_VARIABLE_SERVICE_RET_FAILURE : EFI_VARIABLE_SERVICE_RET_SUCCESS;
}
#endif

static int prepare_store(void)
{
	struct service_info_hob *info;
	struct region region;
	uintptr_t buffer_base;
	size_t buffer_size;

	if (service->service_info < service->hob_base ||
	    service->service_info - service->hob_base > service->hob_size ||
	    service->hob_size - (service->service_info - service->hob_base) < sizeof(*info))
		return -1;
	info = (void *)(uintptr_t)service->service_info;
	smm_get_efi_variable_service_buffer(&buffer_base, &buffer_size);
	if (info->buffer != buffer_base || info->buffer_size != buffer_size)
		return -1;
	if (info->revision != EFI_VARIABLE_SERVICE_INFO_REVISION || info->size != sizeof(*info) ||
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
	if (service->signature != EFI_VARIABLE_SERVICE_STATE_SIGNATURE ||
	    service->revision != EFI_VARIABLE_SERVICE_STATE_REVISION ||
	    service->size != sizeof(*service))
		return -1;
	return 0;
}

bool efi_variable_service_spi_bar_valid(uintptr_t bar)
{
	/* Before trusted finalization, PCI resource assignment may still change BAR0. */
	return !sealed_spi_bar || bar == sealed_spi_bar;
}

static int update_spi_bar(void)
{
	struct hob_resource *resource;
	uintptr_t smram_base;
	size_t smram_size;
	uint32_t bar;
	uint32_t offset;

	if (service->spi_mmio_resource < service->hob_base)
		return -1;
	offset = service->spi_mmio_resource - service->hob_base;
	if (offset > service->hob_size || service->hob_size - offset < sizeof(*resource))
		return -1;

	resource = (void *)(uintptr_t)service->spi_mmio_resource;
	if (resource->header.type != HOB_RESOURCE_DESCRIPTOR ||
	    resource->header.length != sizeof(*resource) ||
	    resource->type != RESOURCE_MEMORY_MAPPED_IO || resource->size != 0x1000)
		return -1;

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
	if (smm_efi_variable_service_is_s3_resume() && resource->base != bar)
		return -1;

	sealed_spi_bar = bar;
	resource->base = bar;
	return 0;
}

static const EFI_GUID efi_coreboot_nv_data_guid = {
	0xceae4c1d, 0x335b, 0x4685, { 0xa4, 0xa0, 0xfc, 0x4a, 0x94, 0xee, 0xa0, 0x85 }
};

int efi_variable_service_finalize(void)
{
	if (current_state != SERVICE_NOT_INITIALIZED)
		return current_state == SERVICE_READY ? 0 : -1;
	current_state = SERVICE_FAILED;
	if (get_service())
		return -1;
	if (update_spi_bar())
		return -1;
	if (prepare_store())
		return -1;
	/* Finish a legacy conversion before choosing the store geometry again. */
	if (!smm_efi_variable_service_is_s3_resume()) {
		int ret = efi_fv_migration_recover(&variable_store_device,
						 variable_store_buffer,
						 sizeof(variable_store_buffer));
		if (ret < 0)
			return -1;
		if (ret)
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
	if (!platform)
		return -1;
#endif
	const size_t metadata = EFI_VARIABLE_SERVICE_STATE_AREA_SIZE;
	if (arena_size <= metadata)
		return -1;
	void *owner_arena = (void *)(arena + metadata);
	const struct authvar_fixed_policy *fixed = NULL;
#if CONFIG(EDIIE_SECURE_BOOT_FIXED_KEYS)
	fixed = ass_native_fixed_policy();
	if (!fixed)
		return -1;
#endif
	if (smm_efi_variable_service_is_s3_resume()) {
		if (!ass_native_smm_resume(owner_arena, arena_size - metadata,
		    &variable_store_device, service->store_block_size, fast_spi_wpd_status, fixed))
			return -1;
	} else {
		bool restart;

		if (ass_native_smm_open(owner_arena, arena_size - metadata,
		    &variable_store_device, service->store_block_size, 0x10000,
		    fast_spi_wpd_status, CONFIG(EDK2_SECURE_BOOT_SUPPORT) || CONFIG(EDIIE_SECURE_BOOT),
		    fixed, &restart))
			return -1;
		if (restart)
			return EFI_VARIABLE_SERVICE_REBOOT_REQUIRED;
	}
	native_arena = owner_arena;
	if (platform) {
		static struct ass_capsule_source source;
		struct ass_capsule_transaction *transaction = ass_native_smm_capsule_transaction(
			native_arena, platform, smm_efi_variable_service_is_s3_resume());
		if (!transaction)
			return -1;
		native_capsule = (struct ass_mm_capsule) {
			.transaction = transaction, .source = &source,
			.crypto = ass_native_smm_crypto(native_arena),
			.platform = platform, .image = variable_store_buffer,
		};
	}
	current_state = SERVICE_READY;
	return 0;
}

uint32_t efi_variable_service_communicate(void)
{
	uintptr_t buffer_base;
	size_t buffer_size;

	if (current_state != SERVICE_READY || !service)
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	smm_get_efi_variable_service_buffer(&buffer_base, &buffer_size);
	if (!buffer_base || buffer_size != EFI_VARIABLE_SERVICE_BUFFER_SIZE)
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	return ass_native_smm_communicate(native_arena, (void *)buffer_base, buffer_size,
		native_capsule.platform ? &native_capsule : NULL);
}

static enum cb_err boot_access_status(bool *allowed)
{
	return ass_native_smm_boot_access(native_arena, allowed) ? CB_SUCCESS : CB_EFI_ACCESS_ERROR;
}

bool efi_variable_service_boot_access_allowed(void)
{
	bool allowed;

	return boot_access_status(&allowed) == CB_SUCCESS && allowed;
}

enum cb_err efi_variable_service_get_uint(const char *name, uint32_t *value)
{
	union {
		uint64_t alignment;
		uint8_t bytes[256];
	} request;
	struct smm_variable_header32 *variable = (void *)request.bytes;
	struct smm_variable_access32 *access = (void *)variable->data;
	size_t max_name = (sizeof(request.bytes) - sizeof(*variable) - sizeof(*access) -
			   sizeof(*value)) / sizeof(CHAR16);
	size_t name_length, name_size, request_size;
	bool boot_access;

	if (!name || !value)
		return CB_ERR_ARG;
	/* Keep the flash reader before initialization and after boot admission closes. */
	if (current_state != SERVICE_READY)
		return CB_ERR_NOT_IMPLEMENTED;
	if (boot_access_status(&boot_access) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;
	if (!boot_access)
		return CB_ERR_NOT_IMPLEMENTED;

	name_length = strnlen(name, max_name);
	if (!name_length || name_length == max_name)
		return CB_ERR_NOT_IMPLEMENTED;
	name_size = (name_length + 1) * sizeof(CHAR16);
	request_size = sizeof(*variable) + sizeof(*access) + name_size + sizeof(*value);
	memset(&request, 0, sizeof(request));
	variable->function = SMM_VARIABLE_FUNCTION_GET_VARIABLE;
	variable->return_status = UINT32_MAX;
	access->guid = efi_coreboot_nv_data_guid;
	access->data_size = sizeof(*value);
	access->name_size = name_size;
	for (size_t i = 0; i < name_length; i++)
		access->name[i] = (uint8_t)name[i];

	if (!ass_native_smm_variable(native_arena, variable, request_size))
		return CB_EFI_ACCESS_ERROR;
	if (variable->function != SMM_VARIABLE_FUNCTION_GET_VARIABLE)
		return CB_EFI_ACCESS_ERROR;
	if (access->name_size != name_size ||
	    memcmp(&access->guid, &efi_coreboot_nv_data_guid, sizeof(access->guid)))
		return CB_EFI_ACCESS_ERROR;
	for (size_t i = 0; i <= name_length; i++) {
		if (access->name[i] != (uint8_t)name[i])
			return CB_EFI_ACCESS_ERROR;
	}
	if (variable->return_status == EFI_NOT_FOUND)
		return CB_EFI_OPTION_NOT_FOUND;
	if (variable->return_status && variable->return_status != EFI_BUFFER_TOO_SMALL)
		return CB_EFI_ACCESS_ERROR;
	if ((!variable->return_status && access->data_size > sizeof(*value)) ||
	    (variable->return_status == EFI_BUFFER_TOO_SMALL &&
	     access->data_size <= sizeof(*value)))
		return CB_EFI_ACCESS_ERROR;
	/* The legacy reader sees only flash-backed variables, not volatile MM state. */
	if (!(access->attributes & EFI_VARIABLE_NON_VOLATILE))
		return CB_ERR_NOT_IMPLEMENTED;
	if (variable->return_status == EFI_BUFFER_TOO_SMALL)
		return CB_EFI_BUFFER_TOO_SMALL;
	if (access->data_size != sizeof(*value))
		return CB_EFI_ACCESS_ERROR;
	memcpy(value, (uint8_t *)access->name + name_size, sizeof(*value));
	return CB_SUCCESS;
}

enum cb_err efi_variable_service_set_uint(const char *name, uint32_t value)
{
	union {
		uint64_t alignment;
		uint8_t bytes[256];
	} request;
	struct smm_variable_header32 *variable = (void *)request.bytes;
	struct smm_variable_access32 *access = (void *)variable->data;
	size_t max_name = (sizeof(request.bytes) - sizeof(*variable) - sizeof(*access) -
			   sizeof(value)) / sizeof(CHAR16);
	size_t name_length;
	size_t name_size;
	size_t request_size;

	if (!name || current_state != SERVICE_READY)
		return CB_EFI_ACCESS_ERROR;

	name_length = strnlen(name, max_name);
	if (name_length == max_name)
		return CB_ERR_ARG;
	name_size = (name_length + 1) * sizeof(CHAR16);
	request_size = sizeof(*variable) + sizeof(*access) + name_size + sizeof(value);

	memset(&request, 0, sizeof(request));
	variable->function = SMM_VARIABLE_FUNCTION_SET_VARIABLE;
	variable->return_status = UINT32_MAX;
	access->guid = efi_coreboot_nv_data_guid;
	access->data_size = sizeof(value);
	access->name_size = name_size;
	access->attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
		EFI_VARIABLE_RUNTIME_ACCESS;
	for (size_t i = 0; i < name_length; i++)
		access->name[i] = (uint8_t)name[i];
	memcpy((uint8_t *)access->name + name_size, &value, sizeof(value));

	/* Dispatch a firmware-owned request through the untrusted variable handler. */
	if (!ass_native_smm_variable(native_arena, variable, request_size))
		return CB_EFI_ACCESS_ERROR;
	if (variable->return_status)
		return CB_EFI_ACCESS_ERROR;

	return CB_SUCCESS;
}
