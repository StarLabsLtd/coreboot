/* SPDX-License-Identifier: GPL-2.0-only */

#include <cpu/intel/rapl_options.h>
#include <drivers/option/cfr_frontend.h>

const struct sm_obj_number *__weak mainboard_cfr_rapl_pl1(void)
{
	return NULL;
}

const struct sm_obj_number *__weak mainboard_cfr_rapl_pl2(void)
{
	return NULL;
}

static unsigned int get_rapl_override(const char *name, const struct sm_obj_number *option,
				      unsigned int fallback)
{
	const unsigned int value = get_uint_option(name, fallback);

	/* Zero requests the automatic power limit. */
	if (!option || !value || option_value_valid(value,
			OPTION_RANGE(option->min, option->max)))
		return value;

	return fallback;
}

unsigned int get_rapl_pl1_override(unsigned int fallback)
{
	return get_rapl_override("tdp_pl1_override", mainboard_cfr_rapl_pl1(), fallback);
}

unsigned int get_rapl_pl2_override(unsigned int fallback)
{
	return get_rapl_override("tdp_pl2_override", mainboard_cfr_rapl_pl2(), fallback);
}
