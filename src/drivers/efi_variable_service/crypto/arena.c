/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Memory for Mbed TLS: allocations come from one SMRAM arena that is wiped
 * when a verification ends.
 */

#include <mbedtls/platform_util.h>
#include <commonlib/helpers.h>

#include "ass_crypto_platform.h"
#include "ass_crypto.h"

/* SMIs are serialised, so one verification runs at a time. */
static struct ass_crypto_owner *active;

int ass_crypto_snprintf(char *buffer, size_t size,
	const char *format, ...)
{
	(void)buffer;
	(void)size;
	(void)format;
	return -1;
}

void mbedtls_platform_zeroize(void *buffer, size_t size)
{
	volatile uint8_t *bytes = buffer;

	while (size != 0U) {
		*bytes++ = 0U;
		size--;
	}
}

/* The arena is zero between verifications, so allocations start zeroed. */
void *ass_crypto_calloc(size_t count, size_t size)
{
	struct ass_crypto_owner *owner = active;
	size_t bytes;
	void *allocation;

	if (!owner)
		return NULL;
	if (!count || !size || count > ASS_CRYPTO_MAX_ALLOCATION_SIZE / size ||
	    (bytes = ALIGN_UP(count * size, 16)) > sizeof(owner->arena) - owner->arena_used) {
		owner->allocation_failed = true;
		return NULL;
	}
	allocation = owner->arena + owner->arena_used;
	owner->arena_used += bytes;
	return allocation;
}

void ass_crypto_free(void *allocation)
{
	/* The arena is wiped when verification ends. */
	(void)allocation;
}

enum ass_verify_status ass_crypto_begin(struct ass_crypto_owner *owner)
{
	if (!owner)
		return ASS_VERIFY_INVALID;
	if (active)
		return ASS_VERIFY_BUSY;
	owner->arena_used = 0;
	owner->allocation_failed = false;
	active = owner;
	return ASS_VERIFY_OK;
}

enum ass_verify_status ass_crypto_end(
	struct ass_crypto_owner *owner,
	enum ass_verify_status status)
{
	if (!owner || owner != active)
		return ASS_VERIFY_INTERNAL;
	if (owner->allocation_failed)
		status = ASS_VERIFY_NO_MEMORY;
	mbedtls_platform_zeroize(owner->arena, owner->arena_used);
	owner->arena_used = 0;
	active = NULL;
	return status;
}
