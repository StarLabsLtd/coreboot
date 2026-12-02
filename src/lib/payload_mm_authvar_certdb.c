/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_certdb.h>
#include <boot/payload_mm_authvar_store.h>
#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <string.h>

#include "payload_mm_authvar_authority.h"

#define CERTDB_LIST_HEADER_SIZE 4U
#define CERTDB_NODE_HEADER_SIZE 28U

const uint8_t authvar_certdb_guid[16] = {
	0x6e, 0xe5, 0xbe, 0xd9, 0xdc, 0x75, 0xd9, 0x49,
	0xb4, 0xd7, 0xb5, 0x34, 0x21, 0x0f, 0x63, 0x7a,
};
const uint16_t authvar_certdb_name[] = u"certdb";
const uint16_t authvar_certdbv_name[] = u"certdbv";

struct certdb_key {
	const uint8_t *guid;
	const void *name;
	size_t name_size;
};

struct certdb_prune {
	const struct payload_mm_authvar_store_index *index;
	uint8_t *output;
	size_t capacity;
	size_t *size;
};

static bool name_valid(const uint8_t *name, size_t size)
{
	if (!size || size % 2 || !authvar_range_valid(name, size) || size / 2 > UINT32_MAX)
		return false;
	for (size_t offset = 0; offset < size; offset += 2)
		if (!read_le16(name + offset))
			return false;
	return true;
}

static size_t node_size(const uint8_t *node, size_t remaining)
{
	if (remaining < CERTDB_NODE_HEADER_SIZE)
		return 0;
	const size_t size = read_le32(node + 16);
	const size_t binding_size = read_le32(node + 24);
	if (size > remaining || size < CERTDB_NODE_HEADER_SIZE ||
	    !binding_size || binding_size > size - CERTDB_NODE_HEADER_SIZE)
		return 0;
	const size_t name_size = size - CERTDB_NODE_HEADER_SIZE - binding_size;

	return name_size / 2 == read_le32(node + 20) &&
		name_valid(node + CERTDB_NODE_HEADER_SIZE, name_size) ? size : 0;
}

static bool key_matches(const uint8_t *node, const uint8_t guid[16],
	const void *name, size_t name_size)
{
	return read_le32(node + 20) == name_size / 2 && !memcmp(node, guid, 16) &&
		!memcmp(node + CERTDB_NODE_HEADER_SIZE, name, name_size);
}

static bool live_key(const struct payload_mm_authvar_store_index *index, const uint8_t *node)
{
	for (size_t i = 0; i < index->entry_count; i++) {
		const struct payload_mm_authvar_store_entry *entry = &index->entries[i];

		if ((entry->attributes & PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED) &&
		    key_matches(node, entry->vendor_guid, index->store + entry->name_offset,
			entry->name_size - sizeof(uint16_t)))
			return true;
	}
	return false;
}

static enum payload_mm_authvar_certdb_result scan_certdb(const uint8_t *source, size_t size,
	const struct certdb_key *key, const uint8_t **match, const struct certdb_prune *prune)
{
	size_t used = CERTDB_LIST_HEADER_SIZE;

	if (size < CERTDB_LIST_HEADER_SIZE || read_le32(source) != size)
		return PAYLOAD_MM_AUTHVAR_CERTDB_MALFORMED;
	if (prune && prune->capacity < size)
		return PAYLOAD_MM_AUTHVAR_CERTDB_NO_SPACE;
	for (size_t at = CERTDB_LIST_HEADER_SIZE; at < size;) {
		const uint8_t *node = source + at;
		const size_t length = node_size(node, size - at);

		if (!length)
			return PAYLOAD_MM_AUTHVAR_CERTDB_MALFORMED;
		at += length;
		if (!prune) {
			if (!key_matches(node, key->guid, key->name, key->name_size))
				continue;
			if (*match)
				return PAYLOAD_MM_AUTHVAR_CERTDB_MALFORMED;
			*match = node;
			continue;
		}
		if (!live_key(prune->index, node))
			continue;
		/* The output prefix holds only validated records for live keys. */
		for (size_t prior = CERTDB_LIST_HEADER_SIZE; prior < used;) {
			const uint8_t *previous = prune->output + prior;

			if (key_matches(previous, node, node + CERTDB_NODE_HEADER_SIZE,
				(size_t)read_le32(node + 20) * 2))
				return PAYLOAD_MM_AUTHVAR_CERTDB_MALFORMED;
			prior += read_le32(previous + 16);
		}
		memcpy(prune->output + used, node, length);
		used += length;
	}
	if (prune) {
		write_le32(prune->output, used);
		*prune->size = used;
	} else if (!*match) {
		return PAYLOAD_MM_AUTHVAR_CERTDB_NOT_FOUND;
	}
	return PAYLOAD_MM_AUTHVAR_CERTDB_OK;
}

enum payload_mm_authvar_certdb_result payload_mm_authvar_certdb_prune(
	const struct payload_mm_authvar_store_index *index, const void *source,
	size_t source_size, void *output, size_t output_capacity, size_t *output_size)
{
	const struct certdb_prune prune = { index, output, output_capacity, output_size };

	if (!source || !output || !output_size ||
	    authvar_ranges_overlap(source, source_size, output, output_capacity) ||
	    !payload_mm_authvar_store_index_valid(index))
		return PAYLOAD_MM_AUTHVAR_CERTDB_INVALID;
	return scan_certdb(source, source_size, NULL, NULL, &prune);
}

enum payload_mm_authvar_certdb_result payload_mm_authvar_certdb_find(
	const void *source, size_t source_size, const uint8_t vendor_guid[16],
	const void *name, size_t name_size, struct payload_mm_authvar_certdb_binding *binding)
{
	const struct payload_mm_authvar_record_span spans[] = {
		{ source, source_size }, { vendor_guid, 16 }, { name, name_size },
		{ binding, sizeof(*binding) },
	};
	const struct certdb_key key = { vendor_guid, name, name_size };
	const uint8_t *match = NULL;

	if (!source || source_size > UINT32_MAX || (uintptr_t)binding % _Alignof(*binding) ||
	    !name_valid(name, name_size) || !authvar_spans_disjoint(spans, ARRAY_SIZE(spans)))
		return PAYLOAD_MM_AUTHVAR_CERTDB_INVALID;

	enum payload_mm_authvar_certdb_result result =
		scan_certdb(source, source_size, &key, &match, NULL);
	if (result == PAYLOAD_MM_AUTHVAR_CERTDB_OK)
		*binding = (struct payload_mm_authvar_certdb_binding) {
			match + CERTDB_NODE_HEADER_SIZE + name_size, read_le32(match + 24),
		};
	return result;
}

enum payload_mm_authvar_certdb_result payload_mm_authvar_certdb_compose(
	const void *source, size_t source_size,
	enum payload_mm_authvar_certdb_operation operation,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	const void *binding, size_t binding_size, void *output, size_t output_capacity,
	size_t *output_size)
{
	const struct payload_mm_authvar_record_span spans[] = {
		{ source, source_size }, { vendor_guid, 16 }, { name, name_size },
		{ binding, binding_size }, { output, output_capacity },
		{ output_size, sizeof(*output_size) },
	};
	const bool add = operation == PAYLOAD_MM_AUTHVAR_CERTDB_ADD;
	const struct certdb_key key = { vendor_guid, name, name_size };
	const uint8_t *match = NULL;
	uint8_t *bytes = output;
	size_t final_size;

	if (!source || source_size > UINT32_MAX || !output_capacity ||
	    (uintptr_t)output_size % _Alignof(*output_size) ||
	    (!add && operation != PAYLOAD_MM_AUTHVAR_CERTDB_REMOVE) ||
	    (add ? !binding_size : binding || binding_size) ||
	    !name_valid(name, name_size) || !authvar_spans_disjoint(spans, ARRAY_SIZE(spans)))
		return PAYLOAD_MM_AUTHVAR_CERTDB_INVALID;

	enum payload_mm_authvar_certdb_result result =
		scan_certdb(source, source_size, &key, &match, NULL);
	if (add && result == PAYLOAD_MM_AUTHVAR_CERTDB_OK)
		return PAYLOAD_MM_AUTHVAR_CERTDB_EXISTS;
	if (result !=
	    (add ? PAYLOAD_MM_AUTHVAR_CERTDB_NOT_FOUND : PAYLOAD_MM_AUTHVAR_CERTDB_OK))
		return result;
	if (add) {
		size_t length, body_size;

		if (__builtin_add_overflow(name_size, binding_size, &body_size) ||
		    __builtin_add_overflow(CERTDB_NODE_HEADER_SIZE, body_size, &length) ||
		    __builtin_add_overflow(source_size, length, &final_size) ||
		    final_size > UINT32_MAX || final_size > output_capacity)
			return PAYLOAD_MM_AUTHVAR_CERTDB_NO_SPACE;
		memcpy(bytes, source, source_size);
		uint8_t *node = bytes + source_size;

		memcpy(node, vendor_guid, 16);
		write_le32(node + 16, length);
		write_le32(node + 20, name_size / 2);
		write_le32(node + 24, binding_size);
		memcpy(node + CERTDB_NODE_HEADER_SIZE, name, name_size);
		memcpy(node + CERTDB_NODE_HEADER_SIZE + name_size, binding, binding_size);
	} else {
		const size_t length = read_le32(match + 16);
		const size_t prefix = match - (const uint8_t *)source;

		final_size = source_size - length;
		if (final_size > output_capacity)
			return PAYLOAD_MM_AUTHVAR_CERTDB_NO_SPACE;
		memcpy(bytes, source, prefix);
		memcpy(bytes + prefix, match + length, final_size - prefix);
	}
	write_le32(bytes, final_size);
	*output_size = final_size;
	return PAYLOAD_MM_AUTHVAR_CERTDB_OK;
}
