/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_H
#define EFI_VARIABLE_SERVICE_H

#include <commonlib/bsd/cb_err.h>
#include <commonlib/helpers.h>
#include <commonlib/region.h>
#include <types.h>

struct lb_header;
struct smm_runtime;

#define ASS_REVISION		1
/* The start of the ASS SMRAM holds what ramstage hands to SMM. */
#define ASS_HANDOFF_SIZE	(CONFIG(ASS_SECURE_BOOT_KEYS) ? 68 * KiB : 4 * KiB)

void ass_load(struct smm_runtime *runtime);
void lb_efi_variable_service(struct lb_header *header);

/* Serve the request in the mailbox and return its EFI status for the caller's EAX. */
uint32_t ass_communicate(void);
enum cb_err ass_finalize(void);

enum cb_err ass_set_uint(const char *name, uint32_t value);
/* CB_ERR_NOT_IMPLEMENTED means that the service has not started. */
enum cb_err ass_get_uint(const char *name, uint32_t *value);

/* In ramstage, whether recovery has resolved the store and the flash windows. */
bool ass_store_recovered(void);

/*
 * Narrow a region that holds two banks to the one in use. Without a valid bank, return
 * CB_EFI_FVH_INVALID and leave the region as it was.
 */
enum cb_err ass_bank_select(const struct region_device *region, struct region_device *bank);

/* SoC hooks, so that ASS reads no SoC register itself */

/* What ass_soc_spi_end() must restore. */
struct ass_spi_window {
	bool restore_wp;
	bool was_in_smm;
};
/* Open SPI flash for writing. Return false if it must not be written. */
bool ass_soc_spi_begin(struct ass_spi_window *window);
/* Return false if SPI write protection could not be restored. */
bool ass_soc_spi_end(const struct ass_spi_window *window);
/* Refuse flash access once SPI BAR0 holds an address that was not sealed. */
bool ass_soc_flash_allowed(void);
/* False once the service has stopped answering the mailbox. */
bool ass_soc_request_allowed(void);
/*
 * Check SPI BAR0 and seal it, so that flash access stops if it moves. After S3 the
 * cold boot's address is accepted too, as the OS restores it.
 */
bool ass_soc_seal_spi_bar(uint32_t *retained, bool resume);
/* Return bar if it is a sealed address or nothing is sealed yet, else the sealed one. */
uintptr_t ass_soc_sealed_spi_bar(uintptr_t bar);
/* Report whether a protected range register covers any part of the range. */
bool ass_soc_range_write_protected(const struct region *range);
/* With ASS_FLASH_RANGES: whether locked ranges protect the flash on this boot. */
bool ass_soc_ranges_active(void);
/* The address of the SPI controller's registers. */
uintptr_t ass_soc_spi_bar(void);
/* The registers of a flash cycle that the operating system may be setting up. */
struct ass_spi_cycle {
	uint32_t address;
	uint32_t data[16];
};
/* Wait for a cycle that is running, then keep its registers. False if it does not end. */
bool ass_soc_spi_save(struct ass_spi_cycle *cycle);
void ass_soc_spi_restore(const struct ass_spi_cycle *cycle);
/* Turn off write protection in the flash chip itself. False if it may still be on. */
bool ass_soc_clear_chip_protection(void);
/* Lock the variable store until reset. */
bool ass_soc_lock_store(void);
/* Lock the boot window and the flash controller, once every other range is locked. */
bool ass_soc_seal_flash(void);
__noreturn void ass_soc_reset(void);
/* The BIOS region of the installed flash. */
struct region ass_soc_bios_region(void);
/*
 * Find the BIOS region that a flash image declares in its descriptor. image holds
 * the first 4 KiB of the flash image. Return false if it declares none.
 */
bool ass_soc_image_bios_region(const uint8_t *image, struct region *bios);

#endif
