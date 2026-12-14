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
/* The first page of the ASS SMRAM holds what ramstage hands to SMM. */
#define ASS_HANDOFF_SIZE	(4 * KiB)

void ass_load(struct smm_runtime *runtime);
void lb_efi_variable_service(struct lb_header *header);
/* Serve the request in the mailbox and return its EFI status for the caller's EAX. */
uint32_t ass_communicate(void);
/* Finalization may request a cold reboot after store recovery. */
#define ASS_REBOOT_REQUIRED 1
int ass_finalize(void);

enum cb_err ass_set_uint(const char *name, uint32_t value);
/* CB_ERR_NOT_IMPLEMENTED means the boot-time owner cannot serve this read. */
enum cb_err ass_get_uint(const char *name, uint32_t *value);
/* True if no interrupted write waits for recovery in the store. */
bool ass_store_settled(const struct region_device *rdev);

/*
 * SoC hooks. ASS reads no SoC register itself.
 */

/* What efi_variable_service_soc_spi_end() must restore. */
struct ass_spi_window {
	bool restore_wp;
	bool was_in_smm;
};
/* Open SPI flash for writing. Return false if it must not be written. */
bool efi_variable_service_soc_spi_begin(struct ass_spi_window *window);
/* Return false if SPI write protection could not be restored. */
bool efi_variable_service_soc_spi_end(const struct ass_spi_window *window);
/* Refuse flash access once SPI BAR0 no longer holds the address sealed at finalization. */
bool efi_variable_service_soc_flash_allowed(void);
/* False once the service has stopped answering the mailbox. */
bool efi_variable_service_soc_request_allowed(void);
/*
 * Check SPI BAR0 and seal it, so that flash access stops if it moves. On resume
 * it must still hold the address retained from the cold boot.
 */
bool efi_variable_service_soc_seal_spi_bar(uint32_t *retained, bool resume);
/* The SPI BAR0 address sealed at finalization, or 0 before it. */
uintptr_t efi_variable_service_soc_sealed_spi_bar(void);
/* Report whether a protected range register covers any part of the range. */
bool efi_variable_service_soc_range_write_protected(const struct region *range);
/* The BIOS region of the installed flash. */
struct region efi_variable_service_soc_bios_region(void);
/*
 * Find the BIOS region that a flash image declares in its descriptor. image is the
 * start of the flash image. Return false if it declares none.
 */
bool efi_variable_service_soc_image_bios_region(const uint8_t *image, size_t size,
						struct region *bios);

#endif
