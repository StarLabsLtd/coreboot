/* SPDX-License-Identifier: GPL-2.0-only */

#include <drivers/option/cfr_frontend.h>
#include <string.h>
#include <types.h>

/* Changing these from the OS would weaken security */
static const char *const locked_options[] = {
	"bios_lock",
	"bluetooth",
	"intel_tme",
	"me_state",
	"me_state_counter",	/* Hidden, but coreboot updates it before the payload runs */
	"microphone",
	"webcam",
	"wifi",
};

uint32_t mb_cfr_option_flags(const char *name, uint32_t flags)
{
	if (!name)
		return flags;

	/* Lock these even when hidden, as hiding does not stop writes */
	for (size_t i = 0; i < ARRAY_SIZE(locked_options); i++)
		if (!strcmp(name, locked_options[i]))
			return (flags & ~CFR_OPTFLAG_RUNTIME) | CFR_OPTFLAG_LOCK_AT_BOOT;

	if (flags & (CFR_OPTFLAG_READONLY | CFR_OPTFLAG_INACTIVE | CFR_OPTFLAG_SUPPRESS |
		     CFR_OPTFLAG_VOLATILE))
		return flags;

	return flags | CFR_OPTFLAG_RUNTIME;
}
