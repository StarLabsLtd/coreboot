/* SPDX-License-Identifier: GPL-2.0-only */

#include <efi_variable_service.h>
#include <security/vboot/vbnv.h>
#include <vb2_api.h>
#include <2nvstorage.h>

#include "native_smm.h"

uint32_t ass_native_vboot_commit(uint32_t running_slot, uint32_t slot)
{
	struct vb2_context ctx = { 0 };
	bool restore;

	if (running_slot < 1 || running_slot > 3 ||
	    (slot ? slot != (running_slot == 1 ? 2 : 1) : running_slot == 3))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;

	read_vbnv_flash(ctx.nvdata);
	if (vb2_nv_check_crc(&ctx))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;

	if (slot) {
		vb2_nv_set(&ctx, VB2_NV_TRY_NEXT, slot - 1);
		vb2_nv_set(&ctx, VB2_NV_TRY_COUNT, 3);
	} else {
		if (vb2_nv_get(&ctx, VB2_NV_FW_TRIED) != running_slot - 1)
			return EFI_VARIABLE_SERVICE_RET_FAILURE;
		vb2_nv_set(&ctx, VB2_NV_FW_RESULT, VB2_FW_RESULT_SUCCESS);
		/* Keep the other slot's trial if this boot installed an update. */
		if (vb2_nv_get(&ctx, VB2_NV_TRY_NEXT) == running_slot - 1)
			vb2_nv_set(&ctx, VB2_NV_TRY_COUNT, 0);
	}

	if (!efi_variable_service_spi_begin(&restore))
		return EFI_VARIABLE_SERVICE_RET_FAILURE;
	int ret = save_vbnv_flash(ctx.nvdata);
	efi_variable_service_spi_end(restore);
	return ret ? EFI_VARIABLE_SERVICE_RET_FAILURE : EFI_VARIABLE_SERVICE_RET_SUCCESS;
}
