/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>
#include <string.h>

#include "ass_store.h"
#include "ass_verify.h"
#include "ass_crypto.h"
#include "ass_crypto_platform.h"

#define SIGNATURE_LIST_HEADER_SIZE 28U
#define SIGNATURE_OWNER_SIZE 16U
/* SHA-1 is the shortest supported entry; an admitted RSA certificate is larger. */
#define MAX_SIGNATURES (ASS_STORE_DEFAULT_MAX_DATA_SIZE / \
	(SIGNATURE_OWNER_SIZE + 20U))

struct signature_type {
	uint8_t guid[16];
	uint16_t data_size; /* Zero denotes variable-length X.509 DER. */
};

/* EDK2 SecurityPkg/Library/AuthVariableLib/AuthService.c:mSupportSigItem,
 * in EFI byte order.
 */
static const struct signature_type signature_types[] = {
	{ { 0x26, 0x16, 0xc4, 0xc1, 0x4c, 0x50, 0x92, 0x40,
	    0xac, 0xa9, 0x41, 0xf9, 0x36, 0x93, 0x43, 0x28 }, 32U },
	{ { 0xe8, 0x66, 0x57, 0x3c, 0x9c, 0x26, 0x34, 0x4e,
	    0xaa, 0x14, 0xed, 0x77, 0x6e, 0x85, 0xb3, 0xb6 }, 256U },
	{ { 0x90, 0x61, 0xb3, 0xe2, 0x9b, 0x87, 0x3d, 0x4a,
	    0xad, 0x8d, 0xf2, 0xe7, 0xbb, 0xa3, 0x27, 0x84 }, 256U },
	{ { 0x12, 0xa5, 0x6c, 0x82, 0x10, 0xcf, 0xc9, 0x4a,
	    0xb1, 0x87, 0xbe, 0x01, 0x49, 0x66, 0x31, 0xbd }, 20U },
	{ { 0x4f, 0x44, 0xf8, 0x67, 0x43, 0x87, 0xf1, 0x48,
	    0xa3, 0x28, 0x1e, 0xaa, 0xb8, 0x73, 0x60, 0x80 }, 256U },
	{ { 0xa1, 0x59, 0xc0, 0xa5, 0xe4, 0x94, 0xa7, 0x4a,
	    0x87, 0xb5, 0xab, 0x15, 0x5c, 0x2b, 0xf0, 0x72 }, 0 },
	{ { 0x33, 0x52, 0x6e, 0x0b, 0x5c, 0xa6, 0xc9, 0x44,
	    0x94, 0x07, 0xd9, 0xab, 0x83, 0xbf, 0xc8, 0xbd }, 28U },
	{ { 0x07, 0x53, 0x3e, 0xff, 0xd0, 0x9f, 0xc9, 0x48,
	    0x85, 0xf1, 0x8a, 0xd5, 0x6c, 0x70, 0x1e, 0x01 }, 48U },
	{ { 0xae, 0x0f, 0x3e, 0x09, 0xc4, 0xa6, 0x50, 0x4f,
	    0x9f, 0x1b, 0xd4, 0x1e, 0x2b, 0x89, 0xc1, 0x9a }, 64U },
	{ { 0x92, 0xa4, 0xd2, 0x3b, 0xc0, 0x96, 0x79, 0x40,
	    0xb4, 0x20, 0xfc, 0xf9, 0x8e, 0xf1, 0x03, 0xed }, 48U },
	{ { 0x6e, 0x87, 0x76, 0x70, 0xc2, 0x80, 0xe6, 0x4e,
	    0xaa, 0xd2, 0x28, 0xb3, 0x49, 0xa6, 0x86, 0x5b }, 64U },
	{ { 0x63, 0xbf, 0x6d, 0x44, 0x02, 0x25, 0xda, 0x4c,
	    0xbc, 0xfa, 0x24, 0x65, 0xd2, 0xb0, 0xfe, 0x9d }, 80U },
};

static const struct signature_type *signature_type_for(const uint8_t guid[16])
{
	for (size_t i = 0U; i < ARRAY_SIZE(signature_types); i++)
		if (!memcmp(guid, signature_types[i].guid, sizeof(signature_types[i].guid)))
			return &signature_types[i];
	return NULL;
}

static enum ass_verify_status x509_valid(
	struct ass_crypto_owner *owner, const uint8_t *der, size_t size)
{
	mbedtls_x509_crt certificate;
	enum ass_verify_status status;
	int result;

	if (!size || size > ASS_CRYPTO_MAX_CERTIFICATE_SIZE)
		return ASS_VERIFY_MALFORMED;
	status = ass_crypto_begin(owner);
	if (status != ASS_VERIFY_OK)
		return status;
	mbedtls_x509_crt_init(&certificate);
	result = mbedtls_x509_crt_parse_der_nocopy(&certificate, der, size);
	if (result || certificate.raw.p != der || certificate.raw.len != size ||
	    certificate.next || !mbedtls_pk_can_do(&certificate.pk, MBEDTLS_PK_RSA) ||
	    mbedtls_pk_get_bitlen(&certificate.pk) < ASS_CRYPTO_MIN_RSA_BITS ||
	    mbedtls_pk_get_bitlen(&certificate.pk) > ASS_CRYPTO_MAX_RSA_BITS)
		status = ASS_VERIFY_MALFORMED;
	mbedtls_x509_crt_free(&certificate);
	return ass_crypto_end(owner, status);
}

static enum ass_verify_status validate_stream(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile, bool parse_x509,
	uint32_t *signature_count, ass_x509_visitor *visit, void *context)
{
	struct ass_signature_list_cursor cursor;
	struct ass_signature_list_view list;
	bool present = false;
	uint32_t count = 0;
	enum ass_format_result result;

	ass_signature_list_begin(&cursor, data, size);
	while ((result = ass_signature_list_next(&cursor, &list)) ==
		ASS_FORMAT_OK) {
		const struct signature_type *type = signature_type_for(list.type_guid);

		if (!type || list.header.size || list.signature_size <= SIGNATURE_OWNER_SIZE)
			return ASS_VERIFY_MALFORMED;
		const size_t data_size = list.signature_size - SIGNATURE_OWNER_SIZE;
		const bool x509 = !type->data_size;

		if ((!x509 && data_size != type->data_size) ||
		    (profile == ASS_PLATFORM_KEY &&
		     (!x509 || present || list.signature_count != 1)))
			return ASS_VERIFY_MALFORMED;
		present = true;
		count += list.signature_count;
	}
	if (result != ASS_FORMAT_DONE || !present)
		return ASS_VERIFY_MALFORMED;
	if (!parse_x509) {
		if (signature_count)
			*signature_count = count;
		return ASS_VERIFY_OK;
	}
	/* The structure is sound, so parse the DER one certificate at a time. As in
	 * EDK2, a stored certificate that cannot be used is skipped, and the first
	 * certificate the visitor accepts ends the search.
	 */
	ass_signature_list_begin(&cursor, data, size);
	while (ass_signature_list_next(&cursor, &list) ==
		ASS_FORMAT_OK) {
		if (signature_type_for(list.type_guid)->data_size)
			continue;
		for (size_t i = 0; i < list.signature_count; i++) {
			const struct ass_span certificate = {
				list.signatures.data + i * list.signature_size +
					SIGNATURE_OWNER_SIZE,
				list.signature_size - SIGNATURE_OWNER_SIZE,
			};
			enum ass_verify_status status =
				x509_valid(owner, certificate.data, certificate.size);

			if (visit && status == ASS_VERIFY_MALFORMED)
				continue;
			if (status != ASS_VERIFY_OK)
				return status;
			if (!visit)
				continue;
			status = visit(context, &certificate);
			if (status != ASS_VERIFY_REJECTED)
				return status;
		}
	}
	if (visit)
		return ASS_VERIFY_REJECTED;
	if (signature_count)
		*signature_count = count;
	return ASS_VERIFY_OK;
}

enum ass_verify_status ass_signature_db_visit_x509(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile,
	ass_x509_visitor *visit, void *context)
{
	if (!size || size > ASS_STORE_DEFAULT_MAX_DATA_SIZE)
		return ASS_VERIFY_INVALID;
	return validate_stream(owner, data, size, profile, true, NULL, visit, context);
}

enum ass_verify_status ass_signature_db_validate(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile)
{
	return ass_signature_db_visit_x509(owner, data, size, profile, NULL,
		NULL);
}

struct signature_index {
	const uint8_t *data;
	uint32_t *lists;
	uint32_t *signatures;
	size_t count;
};

static int compare_signatures(const uint8_t *left_list, const uint8_t *left,
	const uint8_t *right_list, const uint8_t *right)
{
	uint32_t left_size = read_le32(left_list + 24U);
	uint32_t right_size = read_le32(right_list + 24U);
	int order = memcmp(left_list, right_list, 16U);

	if (order)
		return order;
	if (left_size != right_size)
		return left_size < right_size ? -1 : 1;
	return memcmp(left, right, left_size);
}

static void sift_down(struct signature_index *index, size_t root, size_t count)
{
	uint32_t list = index->lists[root];
	uint32_t signature = index->signatures[root];

	while (root < count / 2U) {
		size_t child = root * 2U + 1U;

		if (child + 1U < count && compare_signatures(
			index->data + index->lists[child],
			index->data + index->signatures[child],
			index->data + index->lists[child + 1U],
			index->data + index->signatures[child + 1U]) < 0)
			child++;
		if (compare_signatures(index->data + list, index->data + signature,
			index->data + index->lists[child],
			index->data + index->signatures[child]) >= 0)
			break;
		index->lists[root] = index->lists[child];
		index->signatures[root] = index->signatures[child];
		root = child;
	}
	index->lists[root] = list;
	index->signatures[root] = signature;
}

static enum ass_verify_status build_index(struct signature_index *index,
	size_t size)
{
	struct ass_signature_list_cursor cursor;
	struct ass_signature_list_view list;
	enum ass_format_result result;
	size_t next = 0U;

	/* Separate arrays keep each allocation below the arena's per-allocation limit. */
	if (index->count) {
		index->lists = ass_crypto_calloc(index->count, sizeof(*index->lists));
		index->signatures =
			ass_crypto_calloc(index->count, sizeof(*index->signatures));
		if (!index->lists || !index->signatures)
			return ASS_VERIFY_NO_MEMORY;
	}
	ass_signature_list_begin(&cursor, index->data, size);
	while ((result = ass_signature_list_next(&cursor, &list)) ==
		ASS_FORMAT_OK) {
		if (list.signature_count > index->count - next)
			return ASS_VERIFY_CHANGED;
		for (uint32_t i = 0U; i < list.signature_count; i++) {
			index->lists[next] = list.header.data - SIGNATURE_LIST_HEADER_SIZE -
				index->data;
			index->signatures[next] = list.signatures.data - index->data +
				(size_t)i * list.signature_size;
			next++;
		}
	}
	if (result != ASS_FORMAT_DONE || next != index->count)
		return ASS_VERIFY_CHANGED;
	/* Heapsort bounds comparison work even for adversarial input ordering. */
	for (size_t root = index->count / 2U; root > 0U; root--)
		sift_down(index, root - 1U, index->count);
	for (size_t count = index->count; count > 1U; count--) {
		SWAP(index->lists[0], index->lists[count - 1U]);
		SWAP(index->signatures[0], index->signatures[count - 1U]);
		sift_down(index, 0U, count - 1U);
	}
	return ASS_VERIFY_OK;
}

static bool signature_exists(const struct signature_index *index,
	const struct ass_signature_list_view *list,
	const uint8_t *signature)
{
	size_t first = 0U;
	size_t end = index->count;

	while (first < end) {
		size_t middle = first + (end - first) / 2U;
		int order = compare_signatures(index->data + index->lists[middle],
			index->data + index->signatures[middle],
			list->header.data - SIGNATURE_LIST_HEADER_SIZE, signature);

		if (!order)
			return true;
		if (order < 0)
			first = middle + 1U;
		else
			end = middle;
	}
	return false;
}

/* First mark entries and measure; after arena cleanup, emit using the same
 * immutable lists and bitmap. Each output list is bounded by its input list.
 */
static enum ass_verify_status filter_lists(const struct signature_index *index,
	const void *append, size_t append_size, uint8_t *keep, uint8_t *output, size_t *size)
{
	struct ass_signature_list_cursor cursor;
	struct ass_signature_list_view list;
	enum ass_format_result result;
	size_t total = 0, next = 0;

	ass_signature_list_begin(&cursor, append, append_size);
	while ((result = ass_signature_list_next(&cursor, &list)) ==
	       ASS_FORMAT_OK) {
		const size_t header = SIGNATURE_LIST_HEADER_SIZE + list.header.size;
		size_t kept = 0;

		if (list.signature_count > MAX_SIGNATURES - next)
			return ASS_VERIFY_CHANGED;
		for (size_t i = 0; i < list.signature_count; i++, next++) {
			const uint8_t *signature = list.signatures.data +
				i * list.signature_size;
			const uint8_t bit = 1U << (next % 8);

			if (index && !signature_exists(index, &list, signature))
				keep[next / 8] |= bit;
			if (!(keep[next / 8] & bit))
				continue;
			if (output)
				memcpy(output + total + header + kept * list.signature_size,
					signature, list.signature_size);
			kept++;
		}
		if (kept) {
			const size_t length = header + kept * list.signature_size;

			if (output) {
				memcpy(output + total,
					list.header.data - SIGNATURE_LIST_HEADER_SIZE,
					header);
				write_le32(output + total + 16, length);
			}
			total += length;
		}
	}
	if (result != ASS_FORMAT_DONE)
		return ASS_VERIFY_MALFORMED;
	*size = total;
	return ASS_VERIFY_OK;
}

enum ass_verify_status ass_signature_db_filter_append(
	struct ass_crypto_owner *owner,
	const void *current, size_t current_size,
	const void *append, size_t append_size,
	void *output, size_t output_capacity, size_t *output_size)
{
	uint32_t current_count, append_count;
	struct signature_index index = { .data = current };
	uint8_t keep[(MAX_SIGNATURES + 7U) / 8U] = { 0 };
	enum ass_verify_status status;
	size_t needed = 0U;

	if (!current_size || !append_size ||
	    current_size > ASS_STORE_DEFAULT_MAX_DATA_SIZE ||
	    append_size > ASS_STORE_DEFAULT_MAX_DATA_SIZE ||
	    output_capacity > ASS_STORE_DEFAULT_MAX_DATA_SIZE)
		return ASS_VERIFY_INVALID;
	status = validate_stream(owner, append, append_size,
		ASS_SIGNATURE_DB, true, &append_count, NULL, NULL);
	if (status != ASS_VERIFY_OK)
		return status;
	/* As in EDK2, a stored certificate that cannot be parsed does not block appends. */
	status = validate_stream(owner, current, current_size,
		ASS_SIGNATURE_DB, false, &current_count, NULL, NULL);
	if (status != ASS_VERIFY_OK)
		return status;
	if (current_count > MAX_SIGNATURES ||
	    append_count > MAX_SIGNATURES)
		return ASS_VERIFY_UNSUPPORTED;
	status = ass_crypto_begin(owner);
	if (status != ASS_VERIFY_OK)
		return status;
	index.count = current_count;
	status = build_index(&index, current_size);
	if (status == ASS_VERIFY_OK)
		status = filter_lists(&index, append, append_size, keep, NULL, &needed);
	if (status == ASS_VERIFY_OK && needed > output_capacity)
		status = ASS_VERIFY_NO_MEMORY;
	/* Arena cleanup can fail: retain only the bitmap until output may be changed. */
	status = ass_crypto_end(owner, status);
	if (status != ASS_VERIFY_OK)
		return status;
	return filter_lists(NULL, append, append_size, keep, output, output_size);
}
