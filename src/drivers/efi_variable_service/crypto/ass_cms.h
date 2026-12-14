/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ASS_CMS_H
#define ASS_CMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <commonlib/bsd/compiler.h>

#include "ass_service.h"

#define ASS_SHA512_SIZE 64U
#define ASS_MAX_DIGEST_SIZE ASS_SHA512_SIZE
#define ASS_HASH_MAX_SPANS 5U
#define ASS_CRYPTO_MAX_CERTIFICATE_SIZE (64U * 1024U)
#define ASS_CRYPTO_MAX_CERTIFICATES 8U
#define ASS_CRYPTO_MAX_CERTIFICATE_BYTES (256U * 1024U)
#define ASS_CRYPTO_MAX_SIGNATURE_SIZE 1024U
#define ASS_CRYPTO_MIN_RSA_BITS 2048U
#define ASS_CRYPTO_MAX_RSA_BITS 8192U
#define ASS_CRYPTO_MAX_ALLOCATION_SIZE (128U * 1024U)
#define ASS_CRYPTO_ARENA_SIZE (512U * 1024U)
#define ASS_MAX_CMS_SIZE (256U * 1024U)
#define ASS_MAX_CMS_ATTRIBUTE_SIZE (16U * 1024U)
#define ASS_MAX_DER_DEPTH 12U
#define ASS_MAX_DER_OBJECTS 512U

enum ass_verify_status {
	ASS_VERIFY_OK = 0,
	ASS_VERIFY_INVALID,
	ASS_VERIFY_BUSY,
	ASS_VERIFY_NO_MEMORY,
	ASS_VERIFY_MALFORMED,
	ASS_VERIFY_UNSUPPORTED,
	ASS_VERIFY_REJECTED,
	ASS_VERIFY_INTERNAL,
	ASS_VERIFY_CHANGED,
};

enum ass_hash_algorithm {
	ASS_HASH_SHA256 = 1,
	ASS_HASH_SHA384 = 2,
	ASS_HASH_SHA512 = 3,
};

/*
 * The caller keeps this workspace in SMRAM and zeroes it before first use.
 * Verification wipes what it used before returning.
 */
struct ass_crypto_owner {
	uint8_t arena[ASS_CRYPTO_ARENA_SIZE] __aligned(16);
	size_t arena_used;
	bool allocation_failed;
};

#endif
