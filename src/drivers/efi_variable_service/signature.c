/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * The layout of signed requests and of signature lists: UEFI specification 2.10, sections
 * 8.2.6 and 32.4.1. Nothing here checks a signature.
 */

#include <commonlib/endian.h>
#include <string.h>

#include "ass_signature.h"

#define TIMESTAMP_SIZE 16
#define CERTIFICATE_HEADER_SIZE 24
#define PKCS7_OFFSET (TIMESTAMP_SIZE + CERTIFICATE_HEADER_SIZE)

bool ass_signed_parse(struct ass_signed *request, const void *data, size_t size)
{
	static const EFI_GUID pkcs7 = EFI_CERT_TYPE_PKCS7_GUID;
	const uint8_t *bytes = data;
	uint32_t certificate_size;

	if (size < PKCS7_OFFSET)
		return false;
	certificate_size = read_le32(bytes + TIMESTAMP_SIZE);
	if (certificate_size < CERTIFICATE_HEADER_SIZE ||
	    certificate_size > size - TIMESTAMP_SIZE ||
	    read_le16(bytes + TIMESTAMP_SIZE + 6) != WIN_CERT_TYPE_EFI_GUID ||
	    memcmp(bytes + TIMESTAMP_SIZE + 8, &pkcs7, sizeof(pkcs7)))
		return false;
	/* Pad1, Nanosecond, TimeZone, Daylight and Pad2 of the timestamp must be zero. */
	if (!ass_bytes_are(bytes + 7, TIMESTAMP_SIZE - 7, 0))
		return false;

	*request = (struct ass_signed) {
		.timestamp = bytes,
		.signature = { bytes + PKCS7_OFFSET, certificate_size - CERTIFICATE_HEADER_SIZE },
		.payload = { bytes + TIMESTAMP_SIZE + certificate_size,
			     size - TIMESTAMP_SIZE - certificate_size },
	};
	return true;
}

int ass_timestamp_compare(const uint8_t *left, const uint8_t *right)
{
	const int years = (int)read_le16(left) - (int)read_le16(right);

	/* Month, day, hour, minute and second are one byte each. */
	return years ? years : memcmp(left + 2, right + 2, 5);
}

/* The signature types of UEFI 2.10 section 32.4.1, and the size of their data. */
static const struct {
	EFI_GUID guid;
	uint16_t size;
} signature_types[] = {
	{ EFI_CERT_X509_GUID, 0 },	/* As long as the certificate is */
	{ EFI_CERT_SHA1_GUID, 20 },
	{ EFI_CERT_SHA224_GUID, 28 },
	{ EFI_CERT_SHA256_GUID, 32 },
	{ EFI_CERT_SHA384_GUID, 48 },
	{ EFI_CERT_SHA512_GUID, 64 },
	{ EFI_CERT_RSA2048_GUID, 256 },
	{ EFI_CERT_RSA2048_SHA1_GUID, 256 },
	{ EFI_CERT_RSA2048_SHA256_GUID, 256 },
	/* The hash of a certificate, then the time it was revoked. */
	{ EFI_CERT_X509_SHA256_GUID, 32 + 16 },
	{ EFI_CERT_X509_SHA384_GUID, 48 + 16 },
	{ EFI_CERT_X509_SHA512_GUID, 64 + 16 },
};

bool ass_signature_list_next(struct ass_span *lists, struct ass_signature_list *list)
{
	const uint8_t *bytes = lists->data;
	uint32_t size, signature_size;

	if (lists->size < ASS_SIGNATURE_LIST_HEADER)
		return false;
	size = read_le32(bytes + offsetof(EFI_SIGNATURE_LIST, SignatureListSize));
	signature_size = read_le32(bytes + offsetof(EFI_SIGNATURE_LIST, SignatureSize));
	if (size <= ASS_SIGNATURE_LIST_HEADER || size > lists->size)
		return false;
	/* No type in the table has a header between the list header and the signatures. */
	if (read_le32(bytes + offsetof(EFI_SIGNATURE_LIST, SignatureHeaderSize)))
		return false;
	if (signature_size <= ASS_SIGNATURE_OWNER ||
	    (size - ASS_SIGNATURE_LIST_HEADER) % signature_size)
		return false;

	for (size_t i = 0; i < ARRAY_SIZE(signature_types); i++) {
		const uint16_t expected = signature_types[i].size;

		if (memcmp(bytes, &signature_types[i].guid, sizeof(EFI_GUID)))
			continue;
		if (expected && signature_size != expected + ASS_SIGNATURE_OWNER)
			return false;
		*list = (struct ass_signature_list) {
			.bytes = bytes,
			.signature_size = signature_size,
			.count = (size - ASS_SIGNATURE_LIST_HEADER) / signature_size,
			.x509 = !expected,
		};
		lists->data += size;
		lists->size -= size;
		return true;
	}
	return false;
}

#define DER_SEQUENCE 0x30
#define DER_LENGTH_2 0x82		/* Two length bytes follow */
#define DER_HEADER_SIZE 4

/* One DER sequence that fills the whole entry. A useful certificate has a two-byte length. */
static bool certificate_bounds_valid(const uint8_t *der, size_t size)
{
	return size > DER_HEADER_SIZE && size <= DER_HEADER_SIZE + UINT16_MAX &&
		der[0] == DER_SEQUENCE && der[1] == DER_LENGTH_2 &&
		read_be16(der + 2) == size - DER_HEADER_SIZE;
}

bool ass_signature_lists_valid(const void *data, size_t size, bool platform_key)
{
	struct ass_span lists = { data, size };
	struct ass_signature_list list;
	bool first = true;

	while (lists.size) {
		if (!ass_signature_list_next(&lists, &list))
			return false;
		if (platform_key && (!first || !list.x509 || list.count != 1))
			return false;
		first = false;
		for (size_t i = 0; list.x509 && i < list.count; i++)
			if (!certificate_bounds_valid(ass_signature(&list, i) + ASS_SIGNATURE_OWNER,
						      list.signature_size - ASS_SIGNATURE_OWNER))
				return false;
	}
	return !first;
}

/* Compare from byte skip of each signature: ASS_SIGNATURE_OWNER ignores its owner. */
static bool signature_present(const void *data, size_t size,
			      const struct ass_signature_list *from, const uint8_t *signature,
			      size_t skip)
{
	struct ass_span lists = { data, size };
	struct ass_signature_list list;

	while (ass_signature_list_next(&lists, &list)) {
		if (memcmp(list.bytes, from->bytes, sizeof(EFI_GUID)) ||
		    list.signature_size != from->signature_size)
			continue;
		for (size_t i = 0; i < list.count; i++)
			if (!memcmp(ass_signature(&list, i) + skip, signature + skip,
				    list.signature_size - skip))
				return true;
	}
	return false;
}

bool ass_signature_lists_known(const void *data, size_t size, const struct ass_span *known,
			       size_t count)
{
	struct ass_span lists = { data, size };
	struct ass_signature_list list;

	while (ass_signature_list_next(&lists, &list))
		for (size_t i = 0; i < list.count; i++) {
			size_t k = 0;

			while (k < count && !signature_present(known[k].data, known[k].size, &list,
							       ass_signature(&list, i),
							       ASS_SIGNATURE_OWNER))
				k++;
			if (k == count)
				return false;
		}
	return !lists.size;
}

bool ass_signature_lists_append(uint8_t *data, size_t capacity, size_t *size,
				const struct ass_span *added)
{
	struct ass_span lists = *added;
	struct ass_signature_list list;
	const size_t old_size = *size;

	while (ass_signature_list_next(&lists, &list)) {
		const size_t start = *size;
		size_t end = start + ASS_SIGNATURE_LIST_HEADER;

		for (size_t i = 0; i < list.count; i++) {
			const uint8_t *signature = ass_signature(&list, i);

			if (signature_present(data, old_size, &list, signature, 0))
				continue;
			if (end > capacity || list.signature_size > capacity - end)
				return false;
			memcpy(data + end, signature, list.signature_size);
			end += list.signature_size;
		}
		if (end == start + ASS_SIGNATURE_LIST_HEADER)
			continue;
		memcpy(data + start, list.bytes, ASS_SIGNATURE_LIST_HEADER);
		write_le32(data + start + 16, end - start);
		*size = end;
	}
	return !lists.size;
}
