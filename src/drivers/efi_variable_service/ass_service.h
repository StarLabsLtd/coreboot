/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_SERVICE_H
#define ASS_SERVICE_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Fixed-width EFI_STATUS values carried by the wire ABI. */
#define ASS_STATUS_ERROR_BIT (1ULL << 63)
#define ASS_STATUS_SUCCESS 0ULL
#define ASS_STATUS_INVALID_PARAMETER (ASS_STATUS_ERROR_BIT | 2ULL)
#define ASS_STATUS_UNSUPPORTED (ASS_STATUS_ERROR_BIT | 3ULL)
#define ASS_STATUS_BUFFER_TOO_SMALL (ASS_STATUS_ERROR_BIT | 5ULL)
#define ASS_STATUS_DEVICE_ERROR (ASS_STATUS_ERROR_BIT | 7ULL)
#define ASS_STATUS_WRITE_PROTECTED (ASS_STATUS_ERROR_BIT | 8ULL)
#define ASS_STATUS_OUT_OF_RESOURCES (ASS_STATUS_ERROR_BIT | 9ULL)
#define ASS_STATUS_VOLUME_CORRUPTED (ASS_STATUS_ERROR_BIT | 10ULL)
#define ASS_STATUS_NOT_FOUND (ASS_STATUS_ERROR_BIT | 14ULL)
#define ASS_STATUS_ACCESS_DENIED (ASS_STATUS_ERROR_BIT | 15ULL)
#define ASS_STATUS_ALREADY_STARTED (ASS_STATUS_ERROR_BIT | 20ULL)
#define ASS_STATUS_SECURITY_VIOLATION (ASS_STATUS_ERROR_BIT | 26ULL)
#define ASS_STATUS_COMPROMISED_DATA (ASS_STATUS_ERROR_BIT | 33ULL)

#define ASS_ATTR_NON_VOLATILE        (1U << 0)
#define ASS_ATTR_BOOTSERVICE_ACCESS  (1U << 1)
#define ASS_ATTR_RUNTIME_ACCESS      (1U << 2)
#define ASS_ATTR_HARDWARE_ERROR      (1U << 3)
#define ASS_ATTR_AUTHENTICATED_WRITE (1U << 4)
#define ASS_ATTR_TIME_AUTHENTICATED  (1U << 5)
#define ASS_ATTR_APPEND_WRITE        (1U << 6)
#define ASS_ATTR_BS_RT \
	(ASS_ATTR_BOOTSERVICE_ACCESS | ASS_ATTR_RUNTIME_ACCESS)
#define ASS_ATTR_NV_BS_RT (ASS_ATTR_NON_VOLATILE | ASS_ATTR_BS_RT)
#define ASS_ATTR_SUPPORTED \
	(ASS_ATTR_NON_VOLATILE | \
	 ASS_ATTR_BOOTSERVICE_ACCESS | \
	 ASS_ATTR_RUNTIME_ACCESS | \
	 ASS_ATTR_HARDWARE_ERROR | \
	 ASS_ATTR_TIME_AUTHENTICATED | \
	 ASS_ATTR_APPEND_WRITE)

enum ass_confirmed_key {
	ASS_CONFIRMED_KEY_PK = 1,
	ASS_CONFIRMED_KEY_KEK = 2,
	ASS_CONFIRMED_KEY_DB = 3,
	ASS_CONFIRMED_KEY_DBX = 4,
	ASS_CONFIRMED_KEY_DBT = 5,
};

static inline bool ass_status_error(uint64_t status)
{
	return (status & ASS_STATUS_ERROR_BIT) != 0;
}

/* Both clients use the IA32 EFI error bit. */
static inline uint32_t ass_wire_status(uint64_t status)
{
	return (uint32_t)status | ((status >> 32) & (1U << 31));
}

static inline bool ass_range_valid(const void *data, size_t size)
{
	return size == 0U ||
		(data && (uintptr_t)data <= UINTPTR_MAX - size);
}

static inline bool ass_bytes_are(const uint8_t *bytes, size_t size, uint8_t value)
{
	while (size--)
		if (*bytes++ != value)
			return false;
	return true;
}

/* Also accepts the empty UTF-16 string on GET and enumeration input. */
static inline bool ass_name_valid(const void *name, size_t size)
{
	const uint8_t *bytes = name;

	if (!ass_range_valid(name, size) || size < 2 || size > UINT32_MAX ||
	    (size & 1) || bytes[size - 2] || bytes[size - 1])
		return false;
	for (size_t i = 0; i < size - 2; i += 2)
		if (!bytes[i] && !bytes[i + 1])
			return false;
	return true;
}

struct ass_span {
	const uint8_t *data;
	size_t size;
};

#endif
