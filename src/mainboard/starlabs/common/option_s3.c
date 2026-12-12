/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <commonlib/helpers.h>
#include <drivers/efi/option.h>
#include <pc80/mc146818rtc.h>
#include <string.h>
#include <types.h>

/*
 * The OS can change these options at runtime, but FSP and the codec setup
 * read them again on S3 resume, where a new value no longer matches the system
 * being resumed. Keep the value of the last cold boot in CMOS, which survives
 * S3, and return it on S3 resume. A change takes effect on the next cold boot.
 */
#define STARLABS_OPTION_S3_CMOS		0x6f
#define STARLABS_OPTION_S3_MAGIC	0xa0

static const struct {
	const char *name;
	uint8_t bit;
} s3_options[] = {
	{ "hyper_threading",	BIT(0) },
	{ "ibecc_enable",	BIT(1) },
	{ "hda_subsystem_id",	BIT(2) },
};

unsigned int efi_option_board_value(const char *name, unsigned int value)
{
	uint8_t bit = 0;
	uint8_t saved;

	if (value > 1)
		return value;

	for (size_t i = 0; i < ARRAY_SIZE(s3_options); i++) {
		if (!strcmp(name, s3_options[i].name))
			bit = s3_options[i].bit;
	}
	if (!bit)
		return value;

	saved = cmos_read(STARLABS_OPTION_S3_CMOS);

	if (acpi_is_wakeup_s3()) {
		if ((saved & 0xf0) == STARLABS_OPTION_S3_MAGIC)
			return !!(saved & bit);
		return value;
	}

	if ((saved & 0xf0) != STARLABS_OPTION_S3_MAGIC)
		saved = STARLABS_OPTION_S3_MAGIC;
	saved = value ? saved | bit : saved & ~bit;
	cmos_write(saved, STARLABS_OPTION_S3_CMOS);

	return value;
}
