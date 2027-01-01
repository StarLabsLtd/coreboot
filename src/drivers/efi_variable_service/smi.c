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

enum service_state { SERVICE_NOT_INITIALIZED, SERVICE_READY, SERVICE_FAILED };

static enum service_state current_state;
static struct ass_handoff *handoff;

/* Everything the service keeps in SMRAM, after the state page. */
struct ass_state {
	struct ass_owner owner;
	struct ass_policy_list policy;
	struct ass_capsule_transaction capsule;
	/* SMRAM copy of the request, the only one that is used */
	_Alignas(16) uint8_t message[ASS_MAILBOX_SIZE];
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
	/* Neither a signed BIOS fallback nor a public command may replace live variables. */
	if (offset >= FMAP_SECTION_SMMSTORE_START &&
	    offset < FMAP_SECTION_SMMSTORE_START + FMAP_SECTION_SMMSTORE_SIZE)
		return ASS_STATUS_SUCCESS;
	if (!ass_soc_flash_allowed())
		return ASS_STATUS_DEVICE_ERROR;
	const struct region block = region_create(offset, ASS_CAPSULE_BLOCK_SIZE);
	const bool protected = ass_soc_range_write_protected(&block);
	const struct region_device *flash = boot_device_rw();

	if (protected)
		return ass_capsule_program_block(flash, offset, ranges, count, image,
				ass->owner.capsule_blocks[1], false) == CB_SUCCESS ?
			ASS_STATUS_SUCCESS : ASS_STATUS_DEVICE_ERROR;
	if (check_only) {
		uint8_t last;

		/* The board may map only part of the flash, in whole blocks. */
		return rdev_readat(flash, &last, region_last(&block), 1) == 1 ?
			ASS_STATUS_SUCCESS : ASS_STATUS_DEVICE_ERROR;
	}
	struct ass_spi_window window;

	if (!ass_soc_spi_begin(&window))
		return ASS_STATUS_DEVICE_ERROR;
	const enum cb_err ret = ass_capsule_program_block(flash, offset, ranges, count, image,
		ass->owner.capsule_blocks[1], true);
	/* Programming has not succeeded if write protection stayed open. */
	if (!ass_soc_spi_end(&window))
		return ASS_STATUS_DEVICE_ERROR;
	return ret == CB_SUCCESS ? ASS_STATUS_SUCCESS : ASS_STATUS_DEVICE_ERROR;
}
#endif

static bool store_allowed(const struct region_device *rdev, size_t offset, size_t size)
{
	return ass_soc_flash_allowed() && boot_device_rw() &&
		offset <= region_device_sz(rdev) && size <= region_device_sz(rdev) - offset;
}

static ssize_t store_readat(const struct region_device *rdev, void *data, size_t offset,
			    size_t size)
{
	return store_allowed(rdev, offset, size) ?
		rdev_readat(boot_device_rw(), data, handoff->store_offset + offset, size) : -1;
}

static ssize_t store_writeat(const struct region_device *rdev, const void *data, size_t offset,
			     size_t size)
{
	struct ass_spi_window window;
	ssize_t ret;

	if (!store_allowed(rdev, offset, size) || !ass_soc_spi_begin(&window))
		return -1;
	ret = rdev_writeat(boot_device_rw(), data, handoff->store_offset + offset, size);
	/* A write has not succeeded if write protection stayed open. */
	return ass_soc_spi_end(&window) ? ret : -1;
}

static ssize_t store_eraseat(const struct region_device *rdev, size_t offset, size_t size)
{
	struct ass_spi_window window;
	ssize_t ret;

	if (!store_allowed(rdev, offset, size) || !ass_soc_spi_begin(&window))
		return -1;
	ret = rdev_eraseat(boot_device_rw(), handoff->store_offset + offset, size);
	return ass_soc_spi_end(&window) ? ret : -1;
}

static const struct region_device_ops store_ops = {
	.readat = store_readat,
	.writeat = store_writeat,
	.eraseat = store_eraseat,
};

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

#if CONFIG(ASS_FLASH_RANGES)
/* The windows, at their place in the whole flash */
static bool window_allowed(void)
{
	return ass_soc_flash_allowed() && boot_device_rw();
}

static ssize_t window_readat(const struct region_device *rdev, void *data, size_t offset,
			     size_t size)
{
	return window_allowed() ? rdev_readat(boot_device_rw(), data, offset, size) : -1;
}

static ssize_t window_writeat(const struct region_device *rdev, const void *data,
			      size_t offset, size_t size)
{
	struct ass_spi_window window;
	ssize_t ret;

	if (!window_allowed() || !ass_soc_spi_begin(&window))
		return -1;
	ret = rdev_writeat(boot_device_rw(), data, offset, size);
	return ass_soc_spi_end(&window) ? ret : -1;
}

static const struct region_device_ops window_ops = {
	.readat = window_readat,
	.writeat = window_writeat,
};

static void find_windows(struct ass_owner *owner)
{
	const struct region_device windows[ASS_WINDOWS] = {
		REGION_DEV_INIT(&window_ops, ASS_BOOT_WINDOW_START, ASS_BOOT_WINDOW_SIZE),
		REGION_DEV_INIT(&window_ops, ASS_RUNTIME_WINDOW_START, ASS_RUNTIME_WINDOW_SIZE),
		REGION_DEV_INIT(&window_ops, ASS_OPTION_WINDOW_START, ASS_OPTION_WINDOW_SIZE),
	};

	for (size_t i = 0; i < ASS_WINDOWS; i++)
		owner->windows[i].region = windows[i];
}
#else
static void find_windows(struct ass_owner *owner) { }
#endif

static uint32_t start_owner(bool resume)
{
	const struct region_device region = REGION_DEV_INIT(&store_ops, 0, handoff->store_size);
	struct ass_owner *owner = &ass->owner;

	if (resume) {
		if (!handoff->owner_started)
			return ASS_STATUS_DEVICE_ERROR;
		/* The retained store may include values staged in the mailbox windows. */
		if (CONFIG(ASS_FLASH_RANGES) && owner->store_locked != ass_soc_ranges_active()) {
			printk(BIOS_ERR, "ASS: flash protection changed on S3 resume\n");
			ass_soc_reset();
		}
		owner->region = region;
		find_windows(owner);
		ass_owner_enter_runtime(owner);
		return ASS_STATUS_SUCCESS;
	}
	memset(ass, 0, offsetof(struct ass_state, message));
	owner->region = region;
	owner->defer_writes = handoff->defer_writes;
	find_windows(owner);
	for (size_t i = 0, used = 0; i < ARRAY_SIZE(handoff->key_size); i++) {
		const size_t size = handoff->key_size[i];

		if (size > sizeof(handoff->keys) - used)
			break;
		owner->keys[i] = (struct ass_span) { handoff->keys + used, size };
		used += size;
	}
	return ass_owner_open(owner);
}

enum cb_err ass_finalize(void)
{
	const bool resume = smm_ass_is_s3_resume();

	if (current_state == SERVICE_READY)
		return CB_SUCCESS;
	if (current_state == SERVICE_FAILED)
		return CB_ERR;
	current_state = SERVICE_FAILED;
	if (get_handoff()) {
		printk(BIOS_ERR, "ASS: no handoff from ramstage for this boot\n");
		return CB_ERR;
	}
	if (!ass_soc_seal_spi_bar(&handoff->spi_bar, resume)) {
		printk(BIOS_ERR, "ASS: the flash controller is unusable\n");
		return CB_ERR;
	}
	const uint32_t status = start_owner(resume);

	if (status) {
		printk(BIOS_ERR, "ASS: store did not %s: 0x%x\n", resume ? "resume" : "open",
		       status);
		return CB_ERR;
	}
#if CONFIG(DRIVERS_EFI_UPDATE_CAPSULES)
	/* The operating system runs after S3, so it gets no capsule service. */
	if (!resume) {
		capsule_service = (struct ass_capsule_service) {
			.transaction = &ass->capsule, .image = ass->owner.capsule_blocks[0],
			.platform = ass_smm_capsule_platform(handoff),
		};
		if (!capsule_service.platform)
			printk(BIOS_WARNING, "ASS: capsule service unavailable\n");
	}
#endif
	current_state = SERVICE_READY;
	handoff->owner_started = true;
	return CB_SUCCESS;
}

uint32_t ass_communicate(void)
{
	uintptr_t mailbox;
	size_t size;

	/* Finalization checked the mailbox that ramstage handed over. */
	if (current_state != SERVICE_READY || !ass_soc_request_allowed())
		return ASS_STATUS_DEVICE_ERROR;
	smm_get_ass_mailbox(&mailbox, &size);

	const uint32_t status = ass_dispatch(&ass->owner, &ass->policy,
		capsule_service.platform ? &capsule_service : NULL, (void *)mailbox,
		ass->message);

	/* A request that left the write window open has not completed. */
	return ass_soc_request_allowed() ? status : ASS_STATUS_DEVICE_ERROR;
}

enum cb_err ass_get_uint(const char *name, uint32_t *value)
{
	if (!name || !value)
		return CB_ERR_ARG;
	/* Before the service starts, the caller reads the flash instead. */
	if (current_state != SERVICE_READY)
		return CB_ERR_NOT_IMPLEMENTED;
	return ass_option(&ass->owner, &ass->policy, name, value, false);
}

enum cb_err ass_set_uint(const char *name, uint32_t value)
{
	if (!name || current_state != SERVICE_READY ||
	    !ass_soc_request_allowed())
		return CB_EFI_ACCESS_ERROR;
	if (!CONFIG(ASS_FLASH_RANGES) || !ass->owner.closed)
		return ass_option(&ass->owner, &ass->policy, name, &value, true);

	/* This SMI may have stopped the payload's driver halfway through a flash cycle. */
	struct ass_spi_cycle cycle;

	if (!ass_soc_spi_save(&cycle))
		return CB_EFI_ACCESS_ERROR;
	const enum cb_err ret = ass_option(&ass->owner, &ass->policy, name, &value, true);

	ass_soc_spi_restore(&cycle);
	return ret;
}
