/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <Sil-api.h>
#include <SilCommon.h>
#include <xSIM-api.h>
#include <FchHwAcpi-api.h>
#include <FCH/Common/FchCommon.h>

#include <amdblocks/acpi.h>

#include "../opensil.h"
#include "include/context.h"

void opensil_fill_fadt(acpi_fadt_t *fadt)
{
	SIL_CONTEXT SilContext = opensil_context();

	FCHCLASS_INPUT_BLK *fch_data = SilFindStructure(&SilContext, SilId_FchClass, 0);

	fadt->pm1a_evt_blk = fch_data->FchBldCfg.CfgAcpiPm1EvtBlkAddr;
	fadt->pm1a_cnt_blk = fch_data->FchBldCfg.CfgAcpiPm1CntBlkAddr;
	fadt->pm_tmr_blk = fch_data->FchBldCfg.CfgAcpiPmTmrBlkAddr;
	fadt->gpe0_blk = fch_data->FchBldCfg.CfgAcpiGpe0BlkAddr;
}

unsigned long add_opensil_acpi_table(unsigned long current, acpi_rsdp_t *rsdp)
{
	return current;
}
