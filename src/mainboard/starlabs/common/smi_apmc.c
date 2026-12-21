/* SPDX-License-Identifier: GPL-2.0-only */

#include <cpu/x86/smm.h>
#include <ec/starlabs/merlin/ec.h>
#include <starlabs/smi.h>

int __weak variant_smi_apmc(u8 command)
{
	return 0;
}

int mainboard_smi_apmc(u8 command)
{
	merlin_smi_apmc(command);

	return variant_smi_apmc(command);
}
