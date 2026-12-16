/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ASS_CRYPTO_PLATFORM_H
#define ASS_CRYPTO_PLATFORM_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

void *ass_crypto_calloc(size_t count, size_t size);
void ass_crypto_free(void *allocation);
int ass_crypto_snprintf(char *buffer, size_t size,
	const char *format, ...);

#endif
