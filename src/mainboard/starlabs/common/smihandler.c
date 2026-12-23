/* SPDX-License-Identifier: GPL-2.0-only */

#include <cpu/x86/smm.h>
#include <ec/starlabs/merlin/ec.h>

void mainboard_smi_sleep(u8 slp_typ)
{
	merlin_smi_sleep(slp_typ);
}
