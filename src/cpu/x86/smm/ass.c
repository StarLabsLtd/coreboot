/* SPDX-License-Identifier: GPL-2.0-only */

#include <cpu/x86/smm.h>

#include "smm_module_handler.h"

void smm_get_efi_variable_service(uintptr_t *base, size_t *size)
{
	*base = smm_runtime.efi_variable_service_base;
	*size = smm_runtime.efi_variable_service_size;
}

void smm_get_efi_variable_service_buffer(uintptr_t *base, size_t *size)
{
	*base = smm_runtime.efi_variable_service_buffer;
	*size = smm_runtime.efi_variable_service_buffer_size;
}

bool smm_efi_variable_service_is_s3_resume(void)
{
	return smm_runtime.efi_variable_service_s3_resume;
}
