/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef PAYLOAD_MM_AUTHVAR_CRC32_H
#define PAYLOAD_MM_AUTHVAR_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* Reflected CRC-32 used for the UEFI FTW workspace header. */
static inline uint32_t authvar_ftw_crc32(const uint8_t *data, size_t size)
{
	uint32_t crc = UINT32_MAX;

	while (size--) {
		crc ^= *data++;
		for (unsigned int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (uint32_t)-(int32_t)(crc & 1U));
	}
	return ~crc;
}

#endif
