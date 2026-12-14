/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Entry points from the SMI handler: start the service at SMM finalization,
 * serve a mailbox request, and read or write a coreboot option.
 */

#include <boot_device.h>
#include <commonlib/region.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <fmap_config.h>
#include <string.h>
#include <Uefi/UefiMultiPhase.h>

#include "ass_owner.h"
#include "ass_handoff.h"
#include "ass_capsule.h"
#include "ass_media.h"

enum service_state { SERVICE_NOT_INITIALIZED, SERVICE_READY, SERVICE_FAILED };

static enum service_state current_state;
static struct ass_handoff *handoff;
static struct region_device variable_store_device;

/* A store in 64 KiB blocks is opened in those blocks to convert it. */
#define ASS_BLOCK_SIZE (CONFIG(ASS_CONVERT_EDK2_VS) ? EFI_STORE_OLD_BLOCK : \
	CONFIG_SMMSTORE_BLOCK_SIZE)
#define ASS_STORE_SIZE (EFI_FV_VARIABLE_SIZE(FMAP_SECTION_SMMSTORE_SIZE, \
	CONFIG_SMMSTORE_BLOCK_SIZE) - EFI_FV_HEADER_SIZE)

/* The most data one variable may hold. */
#define ASS_MAX_DATA_SIZE (64 * KiB)

/* Everything the service keeps in SMRAM, after the state page. */
struct ass_state {
	struct ass_owner owner;
	_Alignas(16) uint8_t workspace[ASS_OWNER_WORKSPACE_SIZE(ASS_STORE_SIZE,
		ASS_OWNER_RECORDS(ASS_STORE_SIZE))];
	struct ass_flash store;
	struct ass_policy policy;
	struct ass_capsule_transaction capsule;
	/* The request is copied here, and is only used from here. */
	_Alignas(16) uint8_t message[ASS_MAILBOX_SIZE];
	_Alignas(16) uint8_t image[FMAP_SECTION_SMMSTORE_SIZE];
	_Alignas(16) uint8_t candidate[FMAP_SECTION_SMMSTORE_SIZE];
	_Alignas(16) uint8_t verify[ASS_BLOCK_SIZE];
	_Alignas(16) uint8_t journal[ASS_BLOCK_SIZE];
	_Alignas(16) uint8_t scratch[ASS_BLOCK_SIZE];
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	/* One block of a capsule image. */
	_Alignas(16) uint8_t block[ASS_CAPSULE_BLOCK_SIZE];
	uint8_t readback[ASS_CAPSULE_BLOCK_SIZE];
	struct ass_capsule_source source;
#endif
};

static_assert(ASS_HANDOFF_SIZE + sizeof(struct ass_state) <=
	       CONFIG_SMM_ASS_SMRAM_SIZE, "ASS state does not fit in its SMRAM");

static struct ass_state *ass;
static struct ass_capsule_service capsule_service;

#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
uint32_t ass_capsule_write(uint32_t offset, const struct ass_capsule_range *ranges,
	uint32_t count, uint8_t *image, bool check_only)
{
	static_assert(FMAP_SECTION_SMMSTORE_START % ASS_CAPSULE_BLOCK_SIZE == 0 &&
		       FMAP_SECTION_SMMSTORE_SIZE % ASS_CAPSULE_BLOCK_SIZE == 0,
		       "Authenticated variable store must occupy whole capsule erase blocks");
	/* Neither a signed BIOS fallback nor a public command may replace live keys/FTW. */
	if (offset >= FMAP_SECTION_SMMSTORE_START &&
	    offset < FMAP_SECTION_SMMSTORE_START + FMAP_SECTION_SMMSTORE_SIZE)
		return ASS_STATUS_SUCCESS;
	if (!efi_variable_service_soc_flash_allowed())
		return ASS_STATUS_DEVICE_ERROR;
	const struct region block = region_create(offset, ASS_CAPSULE_BLOCK_SIZE);
	const bool protected = efi_variable_service_soc_range_write_protected(&block);
	const struct region_device *flash = boot_device_rw();

	if (protected)
		return ass_capsule_program_block(flash, offset, ASS_CAPSULE_BLOCK_SIZE, ranges,
				count, image, ass->readback, false) ?
			ASS_STATUS_DEVICE_ERROR : ASS_STATUS_SUCCESS;
	if (check_only)
		return ASS_STATUS_SUCCESS;
	struct ass_spi_window window;

	if (!efi_variable_service_soc_spi_begin(&window))
		return ASS_STATUS_DEVICE_ERROR;
	int ret = ass_capsule_program_block(flash, offset, ASS_CAPSULE_BLOCK_SIZE,
					   ranges, count, image, ass->readback, true);
	/* Programming has not succeeded if write protection stayed open. */
	if (!efi_variable_service_soc_spi_end(&window))
		return ASS_STATUS_DEVICE_ERROR;
	return ret ? ASS_STATUS_DEVICE_ERROR : ASS_STATUS_SUCCESS;
}
#endif

static int prepare_store(void)
{
	struct region region;
	uintptr_t mailbox;
	size_t mailbox_size;

	smm_get_ass_mailbox(&mailbox, &mailbox_size);
	if (handoff->mailbox != mailbox || mailbox_size != ASS_MAILBOX_SIZE ||
	    region_create_untrusted(&region, handoff->store_offset, handoff->store_size) ||
	    boot_device_rw_subregion(&region, &variable_store_device))
		return -1;
	/* A store in 64 KiB blocks is converted or replaced when it is opened. */
	if (handoff->store_block_size != CONFIG_SMMSTORE_BLOCK_SIZE &&
	    handoff->store_block_size != EFI_STORE_OLD_BLOCK)
		return -1;

	return 0;
}

/*
 * The state page from ramstage is followed by the service's own SMRAM. The page
 * may be stale after a reset, so ramstage must also have handed over this boot's
 * mailbox.
 */
static int get_handoff(void)
{
	uintptr_t base, mailbox;
	size_t size, mailbox_size;

	smm_get_ass_mailbox(&mailbox, &mailbox_size);
	if (!mailbox || mailbox_size != ASS_MAILBOX_SIZE ||
	    smm_subregion(SMM_SUBREGION_ASS, &base, &size) ||
	    !base || size < ASS_HANDOFF_SIZE + sizeof(*ass) ||
	    size - 1 > UINT32_MAX - base)
		return -1;
	handoff = (void *)base;
	ass = (void *)(base + ASS_HANDOFF_SIZE);
	if (handoff->signature != ASS_HANDOFF_SIGNATURE ||
	    handoff->mailbox != mailbox)
		return -1;
	return 0;
}

static uint32_t start_owner(bool resume)
{
	const uint32_t block_size = handoff->store_block_size;

	if (resume) {
		struct ass_owner *owner = &ass->owner;

		if (!handoff->owner_started || owner->failed || ass->store.media.failed ||
		    ass->store.media.block_size != block_size)
			return ASS_STATUS_DEVICE_ERROR;
		/* Keep the retained store and close boot access on resume. */
		ass_owner_enter_runtime(owner);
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
		ass->workspace, sizeof(ass->workspace), ASS_MAX_DATA_SIZE,
		CONFIG_SMMSTORE_BLOCK_SIZE);
}

static bool boot_access(bool *allowed)
{
	struct ass_view view;

	if (ass_owner_view(&ass->owner, &view))
		return false;
	*allowed = !ass->owner.ready && !ass->owner.runtime;
	return true;
}

int ass_finalize(void)
{
	if (current_state == SERVICE_READY)
		return 0;
	if (current_state == SERVICE_FAILED)
		return -1;
	current_state = SERVICE_FAILED;
	if (get_handoff()) {
		printk(BIOS_ERR, "ASS: no handoff from ramstage for this boot\n");
		return -1;
	}
	if (!efi_variable_service_soc_seal_spi_bar(&handoff->spi_bar, smm_ass_is_s3_resume())) {
		printk(BIOS_ERR, "ASS: SPI BAR0 is unusable or has moved\n");
		return -1;
	}
	if (prepare_store()) {
		printk(BIOS_ERR, "ASS: store at 0x%x, size 0x%x, block size 0x%x is unusable\n",
		       handoff->store_offset, handoff->store_size, handoff->store_block_size);
		return -1;
	}
	const bool resume = smm_ass_is_s3_resume();

	/* Finish an interrupted conversion before the store is opened. */
	if (CONFIG(ASS_CONVERT_EDK2_VS) && !resume) {
		const enum efi_fv_migration migration = efi_fv_migration_recover(
			&variable_store_device, ass->scratch, sizeof(ass->scratch));

		if (migration == EFI_FV_MIGRATION_FAILED) {
			printk(BIOS_ERR, "ASS: store conversion to 4 KiB blocks failed\n");
			return -1;
		}
		if (migration == EFI_FV_MIGRATION_DONE) {
			printk(BIOS_WARNING, "ASS: store converted to 4 KiB blocks\n");
			return ASS_REBOOT_REQUIRED;
		}
	}
	const uint32_t status = start_owner(resume);

	if (status == ASS_OWNER_REBOOT)
		return ASS_REBOOT_REQUIRED;
	/* The caller holds the SPI write window open. */
	if (!resume && (status == ASS_STATUS_COMPROMISED_DATA ||
	    status == ASS_STATUS_VOLUME_CORRUPTED) &&
	    efi_fv_reinitialize(&variable_store_device,
				CONFIG_SMMSTORE_BLOCK_SIZE) == CB_SUCCESS)
		return ASS_REBOOT_REQUIRED;
	if (status) {
		printk(BIOS_ERR, "ASS: store did not %s: 0x%x\n", resume ? "resume" : "open",
		       status);
		return -1;
	}
	/* Early options and capsule discovery may have used the old primary. */
	if (!resume && ass->store.media.replayed_primary) {
		printk(BIOS_WARNING, "ASS: completed an interrupted store write\n");
		return ASS_REBOOT_REQUIRED;
	}

#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	const struct ass_capsule_platform *platform = ass_smm_capsule_platform(handoff);

	if (platform && !(resume && ass->capsule.active))
		capsule_service = (struct ass_capsule_service) {
			.transaction = &ass->capsule, .source = &ass->source,
			.platform = platform, .image = ass->block,
		};
#endif
	current_state = SERVICE_READY;
	if (CONFIG(DRIVERS_EFI_UPDATE_CAPSULES) && !capsule_service.platform) {
		/* A resume must not activate a capsule owner that failed cold admission. */
		handoff->capsule_ram_end = 0;
		printk(BIOS_WARNING, "ASS: capsule service unavailable\n");
	}
	handoff->owner_started = true;
	return 0;
}

uint32_t ass_communicate(void)
{
	uintptr_t mailbox;
	size_t size;

	/* Finalization checked the mailbox that ramstage handed over. */
	if (current_state != SERVICE_READY || !efi_variable_service_soc_request_allowed())
		return ASS_STATUS_DEVICE_ERROR;
	smm_get_ass_mailbox(&mailbox, &size);

	const uint32_t status = ass_dispatch(&ass->owner, &ass->policy,
		capsule_service.platform ? &capsule_service : NULL, (void *)mailbox,
		ass->message);

	/* A request that left the write window open has not completed. */
	return efi_variable_service_soc_request_allowed() ? status : ASS_STATUS_DEVICE_ERROR;
}

enum cb_err ass_get_uint(const char *name, uint32_t *value)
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

enum cb_err ass_set_uint(const char *name, uint32_t value)
{
	if (!name || current_state != SERVICE_READY ||
	    !efi_variable_service_soc_request_allowed())
		return CB_EFI_ACCESS_ERROR;
	return ass_option(&ass->owner, &ass->policy, name, &value, true);
}
