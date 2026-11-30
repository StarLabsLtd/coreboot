/* SPDX-License-Identifier: GPL-2.0-only */

#include <drivers/option/cfr_frontend.h>
#include <string.h>

uint32_t mb_cfr_option_flags(const char *name, uint32_t flags)
{
	if (!name)
		return flags;

	/* Coreboot updates the hidden retry counter before the payload runs. */
	if (!strcmp(name, "me_state_counter"))
		return (flags & ~CFR_OPTFLAG_RUNTIME) | CFR_OPTFLAG_LOCK_AT_BOOT;

	if (flags & (CFR_OPTFLAG_READONLY | CFR_OPTFLAG_INACTIVE | CFR_OPTFLAG_SUPPRESS |
		     CFR_OPTFLAG_VOLATILE))
		return flags;

	if (!strcmp(name, "bios_lock") || !strcmp(name, "intel_tme") ||
	    !strcmp(name, "me_state"))
		return (flags & ~CFR_OPTFLAG_RUNTIME) | CFR_OPTFLAG_LOCK_AT_BOOT;

	return flags | CFR_OPTFLAG_RUNTIME;
}
