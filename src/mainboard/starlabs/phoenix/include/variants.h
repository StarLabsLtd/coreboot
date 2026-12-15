/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef MAINBOARD_STARLABS_PHOENIX_VARIANTS_H
#define MAINBOARD_STARLABS_PHOENIX_VARIANTS_H

#include <gpio.h>

/*
 * The next set of functions return the gpio table and fill in the number of
 * entries for each table.
 */
const struct soc_amd_gpio *variant_early_gpio_table(size_t *num);
const struct soc_amd_gpio *variant_espi_gpio_table(size_t *num);
const struct soc_amd_gpio *variant_romstage_gpio_table(size_t *num);
const struct soc_amd_gpio *variant_gpio_table(size_t *num);

#endif /* MAINBOARD_STARLABS_PHOENIX_VARIANTS_H */
