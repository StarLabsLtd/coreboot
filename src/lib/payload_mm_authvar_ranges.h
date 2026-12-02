/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef PAYLOAD_MM_AUTHVAR_RANGES_H
#define PAYLOAD_MM_AUTHVAR_RANGES_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline bool authvar_range_valid(const void *data, size_t size)
{
	return size == 0U ||
		(data && (uintptr_t)data <= UINTPTR_MAX - size);
}

static inline bool authvar_ranges_overlap(const void *left, size_t left_size,
	const void *right, size_t right_size)
{
	uintptr_t left_address = (uintptr_t)left;
	uintptr_t right_address = (uintptr_t)right;

	if (!authvar_range_valid(left, left_size) || !authvar_range_valid(right, right_size))
		return true;
	if (!left_size || !right_size)
		return false;
	if (left_address <= right_address)
		return right_address - left_address < left_size;
	return left_address - right_address < right_size;
}

static inline bool authvar_bytes_are(const uint8_t *bytes, size_t size, uint8_t value)
{
	while (size--)
		if (*bytes++ != value)
			return false;
	return true;
}

/* Also accepts the empty UTF-16 string on GET and enumeration input. */
static inline bool authvar_name_valid(const void *name, size_t size)
{
	const uint8_t *bytes = name;

	if (!authvar_range_valid(name, size) || size < 2 || size > UINT32_MAX ||
	    (size & 1) || bytes[size - 2] || bytes[size - 1])
		return false;
	for (size_t i = 0; i < size - 2; i += 2)
		if (!bytes[i] && !bytes[i + 1])
			return false;
	return true;
}

#endif
