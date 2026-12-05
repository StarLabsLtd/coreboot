/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef PAYLOAD_MM_CRYPTO_DER_H
#define PAYLOAD_MM_CRYPTO_DER_H

#include "payload_mm_cms.h"

#include <mbedtls/constant_time.h>

struct der_cursor {
	const uint8_t *data;
	size_t size;
};

struct der_object {
	struct payload_mm_crypto_span full;
	struct payload_mm_crypto_span value;
	uint8_t tag;
};

static const uint8_t mldsa65_oid[] = {
	0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x03, 0x12,
};

static inline bool bytes_equal(const void *left, const void *right, size_t size)
{
	return !mbedtls_ct_memcmp(left, right, size);
}

static inline bool span_equal(const struct payload_mm_crypto_span *left,
	const struct payload_mm_crypto_span *right)
{
	return left->size == right->size &&
		bytes_equal(left->data, right->data, left->size);
}

static inline bool der_read(struct der_cursor *cursor, struct der_object *object)
{
	const uint8_t *start;
	size_t header = 2U;
	size_t length;
	size_t octets;
	size_t index;

	if (cursor == NULL || object == NULL || cursor->size < 2U)
		return false;
	start = cursor->data;
	if ((start[0] & 0x1fU) == 0x1fU)
		return false;
	length = start[1];
	if ((length & 0x80U) != 0U) {
		octets = length & 0x7fU;
		if (octets == 0U || octets > sizeof(size_t) ||
		    cursor->size < 2U + octets || start[2] == 0U)
			return false;
		length = 0U;
		for (index = 0U; index < octets; index++) {
			if (length > (SIZE_MAX - start[2U + index]) / 256U)
				return false;
			length = length * 256U + start[2U + index];
		}
		if (length < 128U)
			return false;
		header += octets;
	}
	if (length > cursor->size - header)
		return false;
	object->tag = start[0];
	object->full.data = start;
	object->full.size = header + length;
	object->value.data = start + header;
	object->value.size = length;
	cursor->data += header + length;
	cursor->size -= header + length;
	return true;
}

static inline bool der_expect(struct der_cursor *cursor, uint8_t tag,
	struct der_object *object)
{
	return der_read(cursor, object) && object->tag == tag;
}

static inline bool der_only(const struct der_object *object, uint8_t tag,
	struct der_cursor *contents)
{
	struct der_cursor cursor = { object->full.data, object->full.size };
	struct der_object parsed;

	if (!der_expect(&cursor, tag, &parsed) || cursor.size != 0U)
		return false;
	contents->data = parsed.value.data;
	contents->size = parsed.value.size;
	return true;
}

static inline bool oid_is(const struct der_object *object, const uint8_t *oid,
	size_t oid_size)
{
	return object->tag == 0x06U && object->value.size == oid_size &&
		bytes_equal(object->value.data, oid, oid_size);
}

static inline bool der_algorithm_oid(const struct der_object *algorithm,
	const uint8_t *oid, size_t oid_size, bool allow_null)
{
	struct der_cursor cursor;
	struct der_object field;

	if (!der_only(algorithm, 0x30, &cursor) ||
	    !der_expect(&cursor, 0x06, &field) || !oid_is(&field, oid, oid_size))
		return false;
	if (!cursor.size)
		return true;
	return allow_null && der_expect(&cursor, 0x05, &field) &&
		!field.value.size && !cursor.size;
}

#endif
