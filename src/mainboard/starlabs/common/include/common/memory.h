/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef MAINBOARD_STARLABS_COMMON_MEMORY_H
#define MAINBOARD_STARLABS_COMMON_MEMORY_H

#include <acpi/acpi.h>
#include <console/console.h>
#include <option.h>
#include <pc80/mc146818rtc.h>

#define STARLABS_MEMORY_SPEED_MAX 2

/*
 * The OS can change memory_speed at runtime, but S3 resume has to use the
 * speed the memory was trained at, or the MRC cache no longer matches and
 * the resume becomes a reset. Keep that speed in CMOS, which survives S3,
 * beyond the RAMTOP table (0x64-0x75 with a 64-bit size_t).
 */
#define STARLABS_MEMORY_SPEED_CMOS	0x76
#define STARLABS_MEMORY_SPEED_MAGIC	0xa0

static inline unsigned int starlabs_get_memory_speed_option(unsigned int default_speed)
{
	const bool s3wake = acpi_is_wakeup_s3();
	unsigned int speed;

	if (s3wake) {
		const uint8_t saved = cmos_read(STARLABS_MEMORY_SPEED_CMOS);

		if ((saved & 0xf0) == STARLABS_MEMORY_SPEED_MAGIC &&
		    (saved & 0x0f) <= STARLABS_MEMORY_SPEED_MAX)
			return saved & 0x0f;
	}

	speed = get_uint_option("memory_speed", default_speed);

	if (speed > STARLABS_MEMORY_SPEED_MAX) {
		printk(BIOS_WARNING, "Invalid memory_speed option %u, using %u\n", speed,
		       STARLABS_MEMORY_SPEED_MAX);
		speed = STARLABS_MEMORY_SPEED_MAX;
	}

	if (!s3wake)
		cmos_write(STARLABS_MEMORY_SPEED_MAGIC | speed, STARLABS_MEMORY_SPEED_CMOS);

	return speed;
}

#endif /* MAINBOARD_STARLABS_COMMON_MEMORY_H */
