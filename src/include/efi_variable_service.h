/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_H
#define EFI_VARIABLE_SERVICE_H

#include <stddef.h>
#include <types.h>
#include <commonlib/bsd/cb_err.h>

struct lb_header;
struct smm_runtime;

#define EFI_VARIABLE_SERVICE_REVISION	1
#define EFI_VARIABLE_SERVICE_APM_CMD	0xe7
#define EFI_VARIABLE_SERVICE_STATE_AREA_SIZE	0x1000
/* Reserve the ASS state and working area across S3. */
#define EFI_VARIABLE_SERVICE_SMRAM_SIZE	0x400000
#define EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE	0x1000
#define EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY	0x20000
#define EFI_VARIABLE_SERVICE_BUFFER_SIZE	\
	(EFI_VARIABLE_SERVICE_BUFFER_HEADER_SIZE + EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY)

#define EFI_VARIABLE_SERVICE_BUFFER_SIGNATURE	0x52415645

enum efi_variable_service_buffer_state {
	EFI_VARIABLE_SERVICE_BUFFER_IDLE,
	EFI_VARIABLE_SERVICE_BUFFER_REQUEST,
	EFI_VARIABLE_SERVICE_BUFFER_RESPONSE,
	EFI_VARIABLE_SERVICE_BUFFER_CONSTRUCTING,
};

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

#define EFI_VARIABLE_SERVICE_RET_SUCCESS	0
#define EFI_VARIABLE_SERVICE_RET_FAILURE	1

_Static_assert(offsetof(struct efi_variable_service_buffer, state) == 8 &&
	       offsetof(struct efi_variable_service_buffer, status) == 24 &&
	       sizeof(struct efi_variable_service_buffer) == 32,
	       "Unexpected EFI variable service buffer layout");

_Static_assert(EFI_VARIABLE_SERVICE_BUFFER_SIZE % 0x1000 == 0,
	       "EFI variable service buffer must be page aligned");

void efi_variable_service_load(struct smm_runtime *runtime);
uint32_t efi_variable_service_communicate(void);
/* Answer a request that must not run, so the client does not wait for it. */
uint32_t efi_variable_service_refuse(void);
enum cb_err efi_variable_service_set_uint(const char *name, uint32_t value);
/* CB_ERR_NOT_IMPLEMENTED means the boot-time MM owner cannot serve this read. */
enum cb_err efi_variable_service_get_uint(const char *name, uint32_t *value);
/* Finalization may request a cold reboot after store recovery. */
#define EFI_VARIABLE_SERVICE_REBOOT_REQUIRED 1
#define EFI_VARIABLE_SERVICE_CAPSULE_UNAVAILABLE 2
int efi_variable_service_finalize(void);
struct efi_variable_service_spi_window {
	bool restore_wp;
	bool was_in_smm;
};
bool efi_variable_service_spi_begin(struct efi_variable_service_spi_window *window);
/* Return false if SPI write protection could not be restored. */
bool efi_variable_service_spi_end(const struct efi_variable_service_spi_window *window);
bool efi_variable_service_boot_access_allowed(void);
/* False if the service never came up. */
bool efi_variable_service_ready(void);
/* False once the service has stopped answering the mailbox. */
bool efi_variable_service_request_allowed(void);
bool efi_variable_service_spi_bar_valid(uintptr_t bar);
/* The SPI BAR0 address sealed at finalization, or 0 before it. */
uintptr_t efi_variable_service_spi_bar(void);
/* Refuse flash access once SPI BAR0 no longer holds the address sealed at finalization. */
bool efi_variable_service_flash_allowed(void);
void lb_reserve_efi_variable_service(struct lb_header *header);
void efi_variable_service_publish(bool ready, bool capsule_ready);

#endif
