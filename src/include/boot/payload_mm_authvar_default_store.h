/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_DEFAULT_STORE_H
#define BOOT_PAYLOAD_MM_AUTHVAR_DEFAULT_STORE_H

#include <stddef.h>
#include <stdbool.h>

/* The shipped SetupMode defaults in a private, complete SMMSTORE image. */
bool authvar_default_store(void *image, size_t size, size_t block_size);

#endif
