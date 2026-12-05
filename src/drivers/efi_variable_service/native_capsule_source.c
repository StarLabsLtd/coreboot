/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <string.h>

#include "native_capsule_source.h"

#ifdef PAYLOAD_MM_CAPSULE_CRYPTO
#include <crypto.h>
#include <mbedtls/sha512.h>
#endif

void ass_capsule_source_close(struct ass_capsule_source *source)
{
	mbedtls_platform_zeroize(source, sizeof(*source));
}

#ifdef PAYLOAD_MM_CAPSULE_CRYPTO
static enum payload_mm_verify_status hash_source(void *context,
	enum payload_mm_hash_algorithm algorithm,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE])
{
	struct ass_capsule_source *source = context;
	mbedtls_sha512_context sha512;
	int ret;

	if (algorithm != PAYLOAD_MM_HASH_SHA512)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	mbedtls_sha512_init(&sha512);
	ret = mbedtls_sha512_starts(&sha512, 0);
	for (size_t offset = 0; !ret && offset < source->size; offset += sizeof(source->block)) {
		const size_t bytes = MIN(source->size - offset, sizeof(source->block));

		memcpy(source->block, source->external + offset, bytes);
		ret = mbedtls_sha256(source->block, bytes,
			source->receipts[offset / sizeof(source->block)], 0);
		if (!ret)
			ret = mbedtls_sha512_update(&sha512, source->block, bytes);
	}
	if (!ret)
		ret = mbedtls_sha512_finish(&sha512, digest);
	mbedtls_sha512_free(&sha512);
	return ret ? PAYLOAD_MM_VERIFY_INTERNAL : PAYLOAD_MM_VERIFY_OK;
}
#endif

enum payload_mm_verify_status ass_capsule_source_verify(struct ass_capsule_source *source,
	struct payload_mm_crypto_owner *crypto, const void *external, size_t size,
	const struct payload_mm_crypto_span *cms, const struct payload_mm_crypto_span *root)
{
	enum payload_mm_verify_status status = PAYLOAD_MM_VERIFY_INVALID;

	if (!source)
		return status;
	ass_capsule_source_close(source);
	if (!crypto || !external || !size || (uintptr_t)external > UINTPTR_MAX - size ||
	    size > ASS_CAPSULE_SOURCE_BLOCKS * ASS_CAPSULE_SOURCE_BLOCK ||
	    !cms || !root)
		return status;
#ifdef PAYLOAD_MM_CAPSULE_CRYPTO
	source->external = external;
	source->size = size;
	status = payload_mm_capsule_cms_verify(crypto, cms, root, hash_source, source,
		source->block, sizeof(source->block));
	if (status == PAYLOAD_MM_VERIFY_OK) {
		mbedtls_platform_zeroize(source->block, sizeof(source->block));
		source->authorized = true;
	} else {
		ass_capsule_source_close(source);
	}
#else
	status = PAYLOAD_MM_VERIFY_UNSUPPORTED;
#endif
	return status;
}

bool ass_capsule_source_read(struct ass_capsule_source *source, size_t offset,
	void *destination, size_t size)
{
	uint8_t digest[PAYLOAD_MM_SHA256_SIZE];
	uint8_t *output = destination;

	if (!source || !source->authorized || !destination || offset > source->size ||
	    size > source->size - offset)
		return false;
	while (size) {
		const size_t index = offset / sizeof(source->block);
		const size_t base = index * sizeof(source->block);
		const size_t length = MIN(source->size - base, sizeof(source->block));
		const size_t prefix = offset - base;
		const size_t part = MIN(length - prefix, size);

		memcpy(source->block, source->external + base, length);
		if (mbedtls_sha256(source->block, length, digest, 0) ||
		    memcmp(digest, source->receipts[index], sizeof(digest))) {
			ass_capsule_source_close(source);
			return false;
		}
		memcpy(output, source->block + prefix, part);
		output += part;
		offset += part;
		size -= part;
	}
	mbedtls_platform_zeroize(source->block, sizeof(source->block));
	return true;
}
