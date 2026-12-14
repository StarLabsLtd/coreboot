/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot_device.h>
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
#include <Uefi/UefiMultiPhase.h>

#include "ass_service.h"
#include "ass_owner.h"
#include "state.h"
#include "ass_capsule.h"
#include "wire.h"
#include "ass_media.h"

enum service_state { SERVICE_NOT_INITIALIZED, SERVICE_READY, SERVICE_FAILED };

static enum service_state current_state;
static struct efi_variable_service_state *service;
static uintptr_t sealed_spi_bar;
static struct region_device variable_store_device;

/* A retained store may still use 64 KiB blocks until it is converted. */
#define ASS_BLOCK_SIZE MAX_UNSAFE(CONFIG_SMMSTORE_BLOCK_SIZE, EFI_STORE_OLD_BLOCK)
#define ASS_STORE_SIZE (EFI_FV_VARIABLE_SIZE(FMAP_SECTION_SMMSTORE_SIZE, \
	CONFIG_SMMSTORE_BLOCK_SIZE) - EFI_FV_HEADER_SIZE)

/* Everything the service keeps in SMRAM, after the state page. */
struct ass_state {
	struct ass_owner owner;
	_Alignas(16) uint8_t workspace[ASS_OWNER_WORKSPACE_SIZE(ASS_STORE_SIZE,
		ASS_OWNER_RECORDS(ASS_STORE_SIZE))];
	struct ass_flash store;
	struct ass_policy policy;
	enum ass_mm_phase phase;
	struct ass_capsule_transaction capsule;
	_Alignas(16) uint8_t message[EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY];
	_Alignas(16) uint8_t image[FMAP_SECTION_SMMSTORE_SIZE];
	_Alignas(16) uint8_t candidate[FMAP_SECTION_SMMSTORE_SIZE];
	_Alignas(16) uint8_t verify[ASS_BLOCK_SIZE];
	_Alignas(16) uint8_t journal[ASS_BLOCK_SIZE];
	_Alignas(16) uint8_t scratch[ASS_BLOCK_SIZE];
	/* Store migration and capsule images share this block. */
	_Alignas(16) uint8_t block[MAX_UNSAFE(CONFIG_SMMSTORE_BLOCK_SIZE,
		ASS_CAPSULE_BLOCK_SIZE)];
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	uint8_t readback[ASS_CAPSULE_BLOCK_SIZE];
	struct ass_capsule_source source;
#endif
};

static_assert(EFI_VARIABLE_SERVICE_STATE_AREA_SIZE + sizeof(struct ass_state) <=
	       EFI_VARIABLE_SERVICE_SMRAM_SIZE, "ASS state does not fit in its SMRAM");

static struct ass_state *ass;
static struct ass_mm_capsule capsule_service;

#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
uint32_t ass_capsule_write(uint32_t offset, const struct ass_capsule_range *ranges,
	uint32_t count, uint8_t *image, uint32_t check_only)
{
	static_assert(FMAP_SECTION_SMMSTORE_START % ASS_CAPSULE_BLOCK_SIZE == 0 &&
		       FMAP_SECTION_SMMSTORE_SIZE % ASS_CAPSULE_BLOCK_SIZE == 0,
		       "Authenticated variable store must occupy whole capsule erase blocks");
	/* Neither a signed BIOS fallback nor a public command may replace live keys/FTW. */
	if (offset >= FMAP_SECTION_SMMSTORE_START &&
	    offset < FMAP_SECTION_SMMSTORE_START + FMAP_SECTION_SMMSTORE_SIZE)
		return EFI_VARIABLE_SERVICE_RET_SUCCESS;
	if (!efi_variable_service_flash_allowed())
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	const struct region block = region_create(offset, ASS_CAPSULE_BLOCK_SIZE);
	const bool protected = fast_spi_range_write_protected(&block);
	const struct region_device *flash = boot_device_rw();

	if (protected)
		return efi_capsule_program_block(flash, offset, ASS_CAPSULE_BLOCK_SIZE, ranges,
				count, image, ass->readback, false) ?
			EFI_VARIABLE_SERVICE_RET_FAILURE : EFI_VARIABLE_SERVICE_RET_SUCCESS;
	if (check_only)
		return EFI_VARIABLE_SERVICE_RET_SUCCESS;
	struct efi_variable_service_spi_window window;

	if (!efi_variable_service_spi_begin(&window))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	int ret = efi_capsule_program_block(flash, offset, ASS_CAPSULE_BLOCK_SIZE,
					   ranges, count, image, ass->readback, true);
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
	    !(CONFIG_SMMSTORE_BLOCK_SIZE == EFI_STORE_NEW_BLOCK &&
	      service->store_block_size == EFI_STORE_OLD_BLOCK))
		return -1;

	return 0;
}

/*
 * The state page from ramstage is followed by the service's own SMRAM. The page
 * may be stale after a reset, so ramstage must also have handed over this boot's
 * mailbox.
 */
static int get_service(void)
{
	uintptr_t base, mailbox;
	size_t size, mailbox_size;

	smm_get_efi_variable_service_buffer(&mailbox, &mailbox_size);
	if (!mailbox || mailbox_size != EFI_VARIABLE_SERVICE_BUFFER_SIZE ||
	    smm_subregion(SMM_SUBREGION_EFI_VARIABLE_SERVICE, &base, &size) ||
	    !base || size < EFI_VARIABLE_SERVICE_STATE_AREA_SIZE + sizeof(*ass) ||
	    size - 1 > UINT32_MAX - base)
		return -1;
	service = (void *)base;
	ass = (void *)(base + EFI_VARIABLE_SERVICE_STATE_AREA_SIZE);
	if (service->signature != EFI_VARIABLE_SERVICE_STATE_SIGNATURE ||
	    service->buffer != mailbox)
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
	printk(BIOS_ERR, "ASS: SPI BAR0 changed after finalization\n");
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

static uint64_t start_owner(bool resume)
{
	const uint32_t block_size = service->store_block_size;

	if (resume) {
		struct ass_owner *owner = &ass->owner;

		if (owner->failed || ass->store.media.failed ||
		    ass->store.media.block_size != block_size)
			return ASS_STATUS_DEVICE_ERROR;
		/* Keep the retained store and close boot access on resume. */
		ass_owner_enter_runtime(owner);
		ass->policy.locked = true;
		ass->phase = ASS_MM_RUNTIME;
		ass_flash_resume(&ass->store, &variable_store_device);
		return 0;
	}
	memset(ass, 0, offsetof(struct ass_state, image));
	ass->store = (struct ass_flash) {
		.media = {
			.image = ass->image, .candidate = ass->candidate,
			.verify = ass->verify, .workspace = ass->journal,
			.image_size = sizeof(ass->image),
			.candidate_size = sizeof(ass->candidate),
			.block_size = block_size,
			.tolerate_faults = !CONFIG(SECURITY_FAIL_CLOSED),
		},
		.scratch = ass->scratch,
	};
	return ass_owner_open(&ass->owner, &ass->store, &variable_store_device,
		ass->workspace, sizeof(ass->workspace), 0x10000);
}

static bool request_pending(const struct efi_variable_service_buffer *buffer, uint32_t id)
{
	return __atomic_load_n(&buffer->transaction, __ATOMIC_RELAXED) == id &&
		__atomic_load_n(&buffer->state, __ATOMIC_ACQUIRE) ==
		EFI_VARIABLE_SERVICE_BUFFER_REQUEST;
}

/* Copy a pending request into SMRAM, dispatch it, and publish the answer. */
static uint32_t communicate(struct efi_variable_service_buffer *buffer)
{
	struct mm_communication_header32 *wire = (void *)ass->message;
	const uint32_t id = __atomic_load_n(&buffer->transaction, __ATOMIC_RELAXED);
	const uint32_t size = buffer->message_size;
	uint32_t result = EFI_VARIABLE_SERVICE_RET_FAILURE;

	if (size < sizeof(*wire) || size > sizeof(ass->message))
		return result;
	void *message = (uint8_t *)buffer + EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE;
	memcpy(wire, message, size);
	if (request_pending(buffer, id)) {
		const size_t length = wire->message_length;
		const uint32_t status = ass_mm_dispatch(&ass->owner, &ass->policy,
			&ass->phase, capsule_service.platform ? &capsule_service : NULL, wire,
			size - sizeof(*wire));

		if (request_pending(buffer, id)) {
			const size_t response = !status && wire->message_length < length ?
				sizeof(*wire) + wire->message_length : size;

			memcpy(message, wire, response);
			buffer->status = status;
			buffer->response_size = response;
			__atomic_store_n(&buffer->state, EFI_VARIABLE_SERVICE_BUFFER_RESPONSE,
				__ATOMIC_RELEASE);
			result = EFI_VARIABLE_SERVICE_RET_SUCCESS;
		}
	}
	for (volatile uint8_t *p = ass->message; p < ass->message + size; p++)
		*p = 0;
	return result;
}

static bool boot_access(bool *allowed)
{
	struct ass_view view;

	if (ass_owner_view(&ass->owner, &view))
		return false;
	*allowed = ass->phase <= ASS_MM_WAIT_READY_TO_BOOT && !ass->owner.ready &&
		!ass->owner.runtime;
	return true;
}

int efi_variable_service_finalize(void)
{
	if (current_state == SERVICE_READY)
		return 0;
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
			&variable_store_device, ass->block, sizeof(ass->block));

		if (migration == EFI_FV_MIGRATION_FAILED)
			return -1;
		if (migration == EFI_FV_MIGRATION_DONE)
			return EFI_VARIABLE_SERVICE_REBOOT_REQUIRED;
	}
	const bool resume = smm_efi_variable_service_is_s3_resume();
	const uint64_t status = start_owner(resume);

	if (!resume && (status == ASS_STATUS_COMPROMISED_DATA ||
	    status == ASS_STATUS_VOLUME_CORRUPTED) &&
	    fast_spi_wpd_status() &&
	    efi_fv_reinitialize(&variable_store_device,
				CONFIG_SMMSTORE_BLOCK_SIZE) == CB_SUCCESS)
		return EFI_VARIABLE_SERVICE_REBOOT_REQUIRED;
	if (status)
		return -1;

#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	const struct ass_capsule_platform *platform = ass_smm_capsule_platform(service);

	if (platform && !(resume && ass->capsule.active))
		capsule_service = (struct ass_mm_capsule) {
			.transaction = &ass->capsule, .source = &ass->source,
			.platform = platform, .image = ass->block,
		};
#endif
	if (!resume && CONFIG_SMMSTORE_BLOCK_SIZE == EFI_STORE_NEW_BLOCK &&
	    service->store_block_size == EFI_STORE_OLD_BLOCK &&
	    efi_fv_migration_supported(&variable_store_device)) {
		/* The owner has settled legacy FTW and validated the records. */
		const enum efi_fv_migration migration = efi_fv_migrate_4k(
			&variable_store_device, ass->block, sizeof(ass->block));

		if (migration == EFI_FV_MIGRATION_FAILED)
			return -1;
		if (migration == EFI_FV_MIGRATION_DONE)
			return EFI_VARIABLE_SERVICE_REBOOT_REQUIRED;
	}
	current_state = SERVICE_READY;
	if (CONFIG(DRIVERS_EFI_UPDATE_CAPSULES) && !capsule_service.platform) {
		/* A resume must not activate a capsule owner that failed cold admission. */
		service->capsule_ram_end = 0;
		printk(BIOS_WARNING, "ASS: capsule service unavailable\n");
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
	struct efi_variable_service_buffer *buffer = (void *)buffer_base;
	if (!buffer || buffer_size != EFI_VARIABLE_SERVICE_BUFFER_SIZE ||
	    buffer_base % _Alignof(struct efi_variable_service_buffer) ||
	    buffer->signature != EFI_VARIABLE_SERVICE_BUFFER_SIGNATURE ||
	    buffer->revision != EFI_VARIABLE_SERVICE_REVISION ||
	    buffer->header_size != EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE ||
	    __atomic_load_n(&buffer->state, __ATOMIC_ACQUIRE) !=
		    EFI_VARIABLE_SERVICE_BUFFER_REQUEST)
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	return communicate(buffer);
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
		buffer->status = ass_wire_status(ASS_STATUS_DEVICE_ERROR);
		buffer->response_size = 0;
		__atomic_store_n(&buffer->state, EFI_VARIABLE_SERVICE_BUFFER_RESPONSE,
				 __ATOMIC_RELEASE);
	}
	return EFI_VARIABLE_SERVICE_RET_FAILURE;
}

enum cb_err efi_variable_service_get_uint(const char *name, uint32_t *value)
{
	bool allowed;

	if (!name || !value)
		return CB_ERR_ARG;
	if (current_state != SERVICE_READY)
		return CB_ERR_NOT_IMPLEMENTED;
	if (!boot_access(&allowed))
		return CB_EFI_ACCESS_ERROR;
	return allowed ? ass_option(&ass->owner, &ass->policy, name, value, false) :
		CB_ERR_NOT_IMPLEMENTED;
}

enum cb_err efi_variable_service_set_uint(const char *name, uint32_t value)
{
	if (!name || current_state != SERVICE_READY || !efi_variable_service_request_allowed())
		return CB_EFI_ACCESS_ERROR;
	return ass_option(&ass->owner, &ass->policy, name, &value, true);
}
