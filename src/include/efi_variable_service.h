/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_H
#define EFI_VARIABLE_SERVICE_H

#include <stddef.h>
#include <types.h>
#include <commonlib/bsd/cb_err.h>

struct lb_header;
struct smm_runtime;

#define EFI_VARIABLE_SERVICE_REVISION	1
#define EFI_VARIABLE_SERVICE_STATE_AREA_SIZE	0x1000
/* Reserve the ASS state and working area across S3. */
#define EFI_VARIABLE_SERVICE_SMRAM_SIZE	0x400000
#define EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE	0x1000
#define EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY	0x20000
#define EFI_VARIABLE_SERVICE_BUFFER_SIZE	\
	(EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE + EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY)

struct efi_variable_service_buffer {
	uint32_t signature;
	uint16_t revision;
	uint16_t header_size;
	volatile uint32_t state;
	uint32_t transaction;
	uint32_t message_size;
	uint32_t response_size;
	uint64_t status;
};

_Static_assert(offsetof(struct efi_variable_service_buffer, state) == 8 &&
	       offsetof(struct efi_variable_service_buffer, status) == 24 &&
	       sizeof(struct efi_variable_service_buffer) == 32,
	       "Unexpected EFI variable service buffer layout");

_Static_assert(EFI_VARIABLE_SERVICE_BUFFER_SIZE % 0x1000 == 0,
	       "EFI variable service buffer must be page aligned");

struct efi_variable_service_spi_window {
	bool restore_wp;
	bool was_in_smm;
};
bool efi_variable_service_spi_begin(struct efi_variable_service_spi_window *window);
/* Return false if SPI write protection could not be restored. */
bool efi_variable_service_spi_end(const struct efi_variable_service_spi_window *window);
/* Refuse flash access once SPI BAR0 no longer holds the address sealed at finalization. */
bool efi_variable_service_flash_allowed(void);

#endif
