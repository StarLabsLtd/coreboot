/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <string.h>

#include "native_capsule_source.h"

void ass_capsule_source_close(struct ass_capsule_source *source)
{
	mbedtls_platform_zeroize(source, sizeof(*source));
}

bool ass_capsule_source_bind(struct ass_capsule_source *source, const void *external,
	size_t size)
{
	if (!source)
		return false;
	ass_capsule_source_close(source);
	if (!external || !size || (uintptr_t)external > UINTPTR_MAX - size ||
	    size > ASS_CAPSULE_SOURCE_BLOCKS * ASS_CAPSULE_SOURCE_BLOCK)
		return false;
	source->external = external;
	source->size = size;
	for (size_t offset = 0; offset < size; offset += sizeof(source->block)) {
		const size_t bytes = MIN(size - offset, sizeof(source->block));

		memcpy(source->block, source->external + offset, bytes);
		if (mbedtls_sha256(source->block, bytes,
				   source->receipts[offset / sizeof(source->block)], 0)) {
			ass_capsule_source_close(source);
			return false;
		}
	}
	mbedtls_platform_zeroize(source->block, sizeof(source->block));
	source->bound = true;
	return true;
}

bool ass_capsule_source_read(struct ass_capsule_source *source, size_t offset,
	void *destination, size_t size)
{
	uint8_t digest[ASS_CAPSULE_DIGEST_SIZE];
	uint8_t *output = destination;

	if (!source || !source->bound || !destination || offset > source->size ||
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
