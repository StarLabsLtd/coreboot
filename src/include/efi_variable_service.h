/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_H
#define EFI_VARIABLE_SERVICE_H

#include <types.h>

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

#endif
