/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Check EFI signature lists, visit their certificates and drop the signatures
 * an append would duplicate.
 */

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
struct signature_type {
	EFI_GUID guid;
	uint16_t data_size; /* Zero denotes variable-length X.509 DER. */
};

/* EDK2 SecurityPkg/Library/AuthVariableLib/AuthService.c:mSupportSigItem. */
static const struct signature_type signature_types[] = {
	{ EFI_CERT_SHA256_GUID, 32 },
	{ EFI_CERT_RSA2048_GUID, 256 },
	{ EFI_CERT_RSA2048_SHA256_GUID, 256 },
	{ EFI_CERT_SHA1_GUID, 20 },
	{ EFI_CERT_RSA2048_SHA1_GUID, 256 },
	{ EFI_CERT_X509_GUID, 0 },
	{ EFI_CERT_SHA224_GUID, 28 },
	{ EFI_CERT_SHA384_GUID, 48 },
	{ EFI_CERT_SHA512_GUID, 64 },
	{ EFI_CERT_X509_SHA256_GUID, 48 },
	{ EFI_CERT_X509_SHA384_GUID, 64 },
	{ EFI_CERT_X509_SHA512_GUID, 80 },
};

static const struct signature_type *signature_type_for(const uint8_t guid[16])
{
	for (size_t i = 0U; i < ARRAY_SIZE(signature_types); i++)
		if (!memcmp(guid, &signature_types[i].guid, sizeof(EFI_GUID)))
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
	ass_x509_visitor *visit, void *context)
{
	struct ass_signature_list_cursor cursor;
	struct ass_signature_list_view list;
	bool present = false;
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
	}
	if (result != ASS_FORMAT_DONE || !present)
		return ASS_VERIFY_MALFORMED;
	if (!parse_x509)
		return ASS_VERIFY_OK;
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
	return visit ? ASS_VERIFY_REJECTED : ASS_VERIFY_OK;
}

enum ass_verify_status ass_signature_db_visit_x509(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile,
	ass_x509_visitor *visit, void *context)
{
	if (!size || size > ASS_STORE_DEFAULT_MAX_DATA_SIZE)
		return ASS_VERIFY_INVALID;
	return validate_stream(owner, data, size, profile, true, visit, context);
}

enum ass_verify_status ass_signature_db_validate(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile)
{
	return ass_signature_db_visit_x509(owner, data, size, profile, NULL,
		NULL);
}

/* True if the stored lists hold this signature, with its owner, under the same type. */
static bool signature_exists(const void *current, size_t current_size,
	const struct ass_signature_list_view *list, const uint8_t *signature)
{
	struct ass_signature_list_cursor cursor;
	struct ass_signature_list_view stored;

	ass_signature_list_begin(&cursor, current, current_size);
	while (ass_signature_list_next(&cursor, &stored) == ASS_FORMAT_OK) {
		if (memcmp(stored.type_guid, list->type_guid, sizeof(EFI_GUID)) ||
		    stored.signature_size != list->signature_size)
			continue;
		for (size_t i = 0; i < stored.signature_count; i++)
			if (!memcmp(stored.signatures.data + i * stored.signature_size,
				    signature, stored.signature_size))
				return true;
	}
	return false;
}

/*
 * Copy the appended lists without the signatures the variable already holds,
 * as EDK2's FilterSignatureList() does. A list left with no signature is
 * dropped. With no output, only measure the result.
 */
static enum ass_verify_status filter_lists(const void *current, size_t current_size,
	const void *append, size_t append_size, uint8_t *output, size_t *size)
{
	struct ass_signature_list_cursor cursor;
	struct ass_signature_list_view list;
	enum ass_format_result result;
	size_t total = 0;

	ass_signature_list_begin(&cursor, append, append_size);
	while ((result = ass_signature_list_next(&cursor, &list)) == ASS_FORMAT_OK) {
		const size_t header = SIGNATURE_LIST_HEADER_SIZE + list.header.size;
		size_t kept = 0;

		for (size_t i = 0; i < list.signature_count; i++) {
			const uint8_t *signature = list.signatures.data +
				i * list.signature_size;

			if (signature_exists(current, current_size, &list, signature))
				continue;
			if (output)
				memcpy(output + total + header + kept * list.signature_size,
					signature, list.signature_size);
			kept++;
		}
		if (!kept)
			continue;
		const size_t length = header + kept * list.signature_size;

		if (output) {
			memcpy(output + total, list.header.data - SIGNATURE_LIST_HEADER_SIZE,
				header);
			write_le32(output + total + 16, length);
		}
		total += length;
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
	enum ass_verify_status status;
	size_t needed = 0;

	if (!current_size || !append_size ||
	    current_size > ASS_STORE_DEFAULT_MAX_DATA_SIZE ||
	    append_size > ASS_STORE_DEFAULT_MAX_DATA_SIZE ||
	    output_capacity > ASS_STORE_DEFAULT_MAX_DATA_SIZE)
		return ASS_VERIFY_INVALID;
	status = validate_stream(owner, append, append_size,
		ASS_SIGNATURE_DB, true, NULL, NULL);
	if (status != ASS_VERIFY_OK)
		return status;
	/* As in EDK2, a stored certificate that cannot be parsed does not block appends. */
	status = validate_stream(owner, current, current_size,
		ASS_SIGNATURE_DB, false, NULL, NULL);
	if (status != ASS_VERIFY_OK)
		return status;
	/* Measure first, so that the output is written only when all of it fits. */
	status = filter_lists(current, current_size, append, append_size, NULL, &needed);
	if (status != ASS_VERIFY_OK)
		return status;
	if (needed > output_capacity)
		return ASS_VERIFY_NO_MEMORY;
	return filter_lists(current, current_size, append, append_size, output, output_size);
}
