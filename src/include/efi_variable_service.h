/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_H
#define EFI_VARIABLE_SERVICE_H

#include <types.h>

/* Serve the request in the mailbox and return its EFI status for the caller's EAX. */
uint32_t ass_communicate(void);
/* Finalization may request a cold reboot after store recovery. */
#define ASS_REBOOT_REQUIRED 1
int ass_finalize(void);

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

#endif
