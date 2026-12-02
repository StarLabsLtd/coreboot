/* SPDX-License-Identifier: GPL-2.0-only */

#include <mbedtls/platform_util.h>
#include <commonlib/helpers.h>

#include "payload_mm_crypto_platform.h"
#include "crypto.h"

static struct payload_mm_crypto_owner *active_owner;
static uint8_t abort_token;

#define ABORT_GUARD ((struct payload_mm_crypto_owner *)(void *)&abort_token)

static bool claim_owner(struct payload_mm_crypto_owner *expected)
{
	return __atomic_compare_exchange_n(&active_owner, &expected, ABORT_GUARD,
		false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

int payload_mm_crypto_snprintf(char *buffer, size_t size,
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

static void reset_owner(struct payload_mm_crypto_owner *owner)
{
	mbedtls_platform_zeroize(owner->arena, sizeof(owner->arena));
	owner->arena_used = 0U;
	owner->allocation_failed = false;
}

void *payload_mm_crypto_calloc(size_t count, size_t size)
{
	struct payload_mm_crypto_owner *owner = __atomic_load_n(&active_owner,
		__ATOMIC_ACQUIRE);
	void *allocation = NULL;
	size_t bytes;

	if (!owner || owner == ABORT_GUARD || !claim_owner(owner))
		return NULL;
	if (!count || !size || count > PAYLOAD_MM_CRYPTO_MAX_ALLOCATION_SIZE / size)
		goto failed;
	bytes = ALIGN_UP(count * size, 16);
	if (owner->allocation_count >= PAYLOAD_MM_CRYPTO_MAX_ALLOCATIONS ||
	    owner->arena_used > sizeof(owner->arena) ||
	    bytes > sizeof(owner->arena) - owner->arena_used)
		goto failed;

	allocation = owner->arena + owner->arena_used;
	owner->arena_used += bytes;
	owner->allocation_count++;
	memset(allocation, 0, bytes);
	goto out;
failed:
	owner->allocation_failed = true;
out:
	__atomic_store_n(&active_owner, owner, __ATOMIC_RELEASE);
	return allocation;
}

void payload_mm_crypto_free(void *allocation)
{
	/* The complete protected arena is wiped when verification ends. */
	(void)allocation;
}

enum payload_mm_verify_status payload_mm_crypto_begin(struct payload_mm_crypto_owner *owner)
{
	if (!owner)
		return PAYLOAD_MM_VERIFY_INVALID;
	if (!claim_owner(NULL))
		return PAYLOAD_MM_VERIFY_BUSY;
	if (owner->busy) {
		__atomic_store_n(&active_owner, NULL, __ATOMIC_RELEASE);
		return PAYLOAD_MM_VERIFY_BUSY;
	}

	owner->busy = true;
	owner->allocation_count = 0U;
	reset_owner(owner);
	__atomic_store_n(&active_owner, owner, __ATOMIC_RELEASE);
	return PAYLOAD_MM_VERIFY_OK;
}

enum payload_mm_verify_status payload_mm_crypto_end(
	struct payload_mm_crypto_owner *owner,
	enum payload_mm_verify_status status)
{
	if (!owner || !claim_owner(owner))
		return PAYLOAD_MM_VERIFY_INTERNAL;
	if (owner->allocation_failed)
		status = PAYLOAD_MM_VERIFY_NO_MEMORY;
	reset_owner(owner);
	owner->busy = false;
	__atomic_store_n(&active_owner, NULL, __ATOMIC_RELEASE);
	return status;
}

bool payload_mm_crypto_abort(struct payload_mm_crypto_owner *owner)
{
	struct payload_mm_crypto_owner *expected;

	if (owner == NULL)
		return false;
	expected = __atomic_load_n(&active_owner, __ATOMIC_ACQUIRE);
	if (expected != NULL && expected != owner)
		return false;
	if (!claim_owner(expected))
		return false;
	reset_owner(owner);
	owner->allocation_count = 0;
	owner->busy = false;
	__atomic_store_n(&active_owner, NULL, __ATOMIC_RELEASE);
	return true;
}

bool payload_mm_crypto_idle(void)
{
	return __atomic_load_n(&active_owner, __ATOMIC_ACQUIRE) == NULL;
}

bool payload_mm_crypto_owner_is_clean(
	const struct payload_mm_crypto_owner *owner)
{
	uint8_t combined = 0U;
	bool clean;

	if (!owner || !claim_owner(NULL))
		return false;
	for (size_t index = 0U; index < sizeof(owner->arena); index++)
		combined |= owner->arena[index];
	clean = !owner->arena_used && !owner->busy &&
		!owner->allocation_failed && combined == 0U;
	__atomic_store_n(&active_owner, NULL, __ATOMIC_RELEASE);
	return clean;
}
