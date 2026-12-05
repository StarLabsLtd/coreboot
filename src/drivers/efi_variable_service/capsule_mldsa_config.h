/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_CAPSULE_MLDSA_CONFIG_H
#define ASS_CAPSULE_MLDSA_CONFIG_H

#include <stddef.h>
#include <stdint.h>

#define MLD_CONFIG_PARAMETER_SET 65
#define MLD_CONFIG_REDUCE_RAM
#define MLD_CONFIG_NO_SIGN_API
#define MLD_CONFIG_NO_KEYPAIR_API
#define MLD_CONFIG_CONTEXT_PARAMETER
#define MLD_CONFIG_CONTEXT_PARAMETER_TYPE struct ass_mldsa_scratch *
#define MLD_CONFIG_CUSTOM_ALLOC_FREE

struct ass_mldsa_scratch {
	uint8_t *next;
	size_t available;
};

static inline void *ass_mldsa_alloc(struct ass_mldsa_scratch *scratch, size_t size,
	size_t alignment)
{
	const size_t padding = -(uintptr_t)scratch->next & (alignment - 1);

	if (padding > scratch->available || size > scratch->available - padding)
		return NULL;
	void *allocation = scratch->next + padding;
	scratch->next += padding + size;
	scratch->available -= padding + size;
	return allocation;
}

#define MLD_CUSTOM_ALLOC(v, T, N, scratch) \
	T *v = ass_mldsa_alloc(scratch, MLD_ALIGN_UP(sizeof(T) * (N)), MLD_DEFAULT_ALIGN)
/* The library wipes allocations and each verification resets the cursor. */
#define MLD_CUSTOM_FREE(v, T, N, scratch) ((void)(scratch))

#include <mldsa_native_config.h>

#endif
