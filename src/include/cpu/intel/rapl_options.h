/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef CPU_INTEL_RAPL_OPTIONS_H
#define CPU_INTEL_RAPL_OPTIONS_H

#include <option.h>

struct sm_obj_number;

#if ENV_RAMSTAGE && CONFIG(CPU_INTEL_COMMON) && CONFIG(DRIVERS_OPTION_CFR)
const struct sm_obj_number *mainboard_cfr_rapl_pl1(void);
const struct sm_obj_number *mainboard_cfr_rapl_pl2(void);
unsigned int get_rapl_pl1_override(unsigned int fallback);
unsigned int get_rapl_pl2_override(unsigned int fallback);
#else
static inline unsigned int get_rapl_pl1_override(unsigned int fallback)
{
	return get_uint_option("tdp_pl1_override", fallback);
}

static inline unsigned int get_rapl_pl2_override(unsigned int fallback)
{
	return get_uint_option("tdp_pl2_override", fallback);
}
#endif

#endif /* CPU_INTEL_RAPL_OPTIONS_H */
