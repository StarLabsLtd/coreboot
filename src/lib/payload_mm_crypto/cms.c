/* SPDX-License-Identifier: GPL-2.0-only */

#include "payload_mm_cms.h"

#include "crypto.h"
#include "payload_mm_authvar_ranges.h"

#include <commonlib/helpers.h>
#include <mbedtls/constant_time.h>
#include <mbedtls/oid.h>
#include <mbedtls/platform_util.h>
#include <string.h>
#include "x509_internal.h"

struct der_object {
	struct payload_mm_crypto_span full;
	struct payload_mm_crypto_span value;
	uint8_t tag;
};

struct certificate_identity {
	struct payload_mm_crypto_span issuer;
	struct payload_mm_crypto_span serial;
};

#define DER_SEQUENCE (MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE)
#define DER_SET (MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SET)
#define DER_CONTEXT_0 (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_ASN1_CONSTRUCTED)

static bool span_equal(struct payload_mm_crypto_span a, struct payload_mm_crypto_span b)
{
	return a.size == b.size && !memcmp(a.data, b.data, a.size);
}

static bool der_read(struct payload_mm_crypto_span *cursor, struct der_object *object)
{
	const uint8_t *start = cursor->data;
	size_t length;

	if (cursor->size < 2 || (start[0] & 0x1f) == 0x1f)
		return false;
	unsigned char *value = (unsigned char *)start + 1;
	if (mbedtls_asn1_get_len(&value, start + cursor->size, &length))
		return false;
	/* The ASN.1 reader also accepts BER length encodings. Require minimal DER. */
	if ((start[1] & 0x80) && (length < 128 || !start[2]))
		return false;

	const size_t consumed = value - start + length;
	*object = (struct der_object) { { start, consumed }, { value, length }, start[0] };
	cursor->data += consumed;
	cursor->size -= consumed;
	return true;
}

static bool der_expect(struct payload_mm_crypto_span *cursor, uint8_t tag,
	struct der_object *object)
{
	return der_read(cursor, object) && object->tag == tag;
}

static bool der_enter(struct payload_mm_crypto_span *cursor, uint8_t tag,
	struct payload_mm_crypto_span *child)
{
	struct der_object object;

	if (!der_expect(cursor, tag, &object))
		return false;
	*child = object.value;
	return true;
}

#define OID_IS(object, oid) ((object).tag == MBEDTLS_ASN1_OID && \
	(object).value.size == sizeof(oid) - 1 && \
	!memcmp((object).value.data, oid, sizeof(oid) - 1))

static bool version_one(struct payload_mm_crypto_span *cursor)
{
	struct der_object version;

	return der_expect(cursor, MBEDTLS_ASN1_INTEGER, &version) &&
		version.value.size == 1 && version.value.data[0] == 1;
}

static bool positive_integer(const struct der_object *object)
{
	/* The canonical walk already rejected empty and nonminimal integers. */
	return object->tag == MBEDTLS_ASN1_INTEGER && !(object->value.data[0] & 0x80);
}

static bool der_oid_canonical(const struct der_object *object)
{
	bool first_octet = true;
	size_t index;

	if (object->value.size == 0U)
		return false;
	for (index = 0U; index < object->value.size; index++) {
		if (first_octet && object->value.data[index] == 0x80U)
			return false;
		first_octet = (object->value.data[index] & 0x80U) == 0U;
	}
	return first_octet;
}

static bool der_time_canonical(const struct der_object *object)
{
	unsigned char *cursor = (unsigned char *)object->full.data;
	const unsigned char *end = cursor + object->full.size;
	mbedtls_x509_time time;

	if (!object->value.size || end[-1] != 'Z' ||
	    mbedtls_x509_get_time(&cursor, end, &time))
		return false;
	return object->tag == MBEDTLS_ASN1_UTC_TIME ||
		(time.year != 0 && (time.year < 1950 || time.year > 2049));
}

static bool der_primitive_canonical(const struct der_object *object)
{
	const size_t size = object->value.size;
	const uint8_t *data = object->value.data;

	switch (object->tag) {
	case MBEDTLS_ASN1_BOOLEAN:
		return size == 1 && (data[0] == 0 || data[0] == 0xff);
	case MBEDTLS_ASN1_INTEGER:
		return size && (size == 1 || data[0] != (data[1] & 0x80 ? 0xff : 0));
	case MBEDTLS_ASN1_BIT_STRING:
		return size && data[0] <= 7 &&
			(!data[0] || (size > 1 && !(data[size - 1] & ((1U << data[0]) - 1))));
	case MBEDTLS_ASN1_NULL:
		return !size;
	case MBEDTLS_ASN1_OID:
		return der_oid_canonical(object);
	case MBEDTLS_ASN1_SEQUENCE:
	case MBEDTLS_ASN1_SET:
		return false;
	case MBEDTLS_ASN1_UTC_TIME:
	case MBEDTLS_ASN1_GENERALIZED_TIME:
		return der_time_canonical(object);
	default:
		return object->tag != 0U;
	}
}

static bool get_algorithm(const struct der_object *object, mbedtls_asn1_buf *oid)
{
	unsigned char *cursor = (unsigned char *)object->full.data;
	const unsigned char *end = cursor + object->full.size;

	return mbedtls_asn1_get_alg_null(&cursor, end, oid) == 0 && cursor == end;
}

static enum payload_mm_hash_algorithm hash_algorithm(const struct der_object *object)
{
	mbedtls_asn1_buf oid;
	mbedtls_md_type_t md;

	return get_algorithm(object, &oid) && !mbedtls_oid_get_md_alg(&oid, &md) ?
		payload_mm_hash_from_md(md) : 0;
}

static int span_order(struct payload_mm_crypto_span left, struct payload_mm_crypto_span right)
{
	int order = memcmp(left.data, right.data, MIN(left.size, right.size));

	return order ? order : (left.size > right.size) - (left.size < right.size);
}

static bool der_validate(const struct der_object *object, size_t depth,
	size_t *objects)
{
	struct payload_mm_crypto_span previous = { 0 };
	struct payload_mm_crypto_span cursor;
	struct der_object child;

	if (++*objects > PAYLOAD_MM_MAX_DER_OBJECTS)
		return false;
	if ((object->tag & 0xc0U) == 0U) {
		if ((object->tag & 0x20U) != 0U && object->tag != 0x30U &&
		    object->tag != 0x31U)
			return false;
		if ((object->tag & 0x20U) == 0U)
			return der_primitive_canonical(object);
	} else if ((object->tag & 0x20U) == 0U) {
		return true;
	}
	if (depth == PAYLOAD_MM_MAX_DER_DEPTH)
		return false;
	cursor = object->value;
	while (cursor.size != 0U) {
		if (!der_read(&cursor, &child) ||
		    (object->tag == 0x31U && previous.data != NULL &&
		     span_order(previous, child.full) > 0) ||
		    !der_validate(&child, depth + 1U, objects))
			return false;
		previous = child.full;
	}
	return true;
}

static bool certificate_identity(const struct der_object *certificate,
	struct certificate_identity *identity)
{
	struct payload_mm_crypto_span fields = certificate->value;
	struct payload_mm_crypto_span tbs;
	struct der_object field;

	if (!der_enter(&fields, DER_SEQUENCE, &tbs) || !der_read(&tbs, &field))
		return false;
	if (field.tag == DER_CONTEXT_0 && !der_read(&tbs, &field))
		return false;
	if (!positive_integer(&field))
		return false;
	identity->serial = field.value;
	if (!der_expect(&tbs, DER_SEQUENCE, &field) ||
	    !der_expect(&tbs, DER_SEQUENCE, &field))
		return false;
	identity->issuer = field.full;
	return true;
}

/* This EFI profile permits only the four attributes below. The canonical
 * DER walk has already checked the encoding of their nested values.
 */
static enum payload_mm_verify_status check_attributes(const struct der_object *attributes,
	const uint8_t *digest, size_t digest_size)
{
	struct payload_mm_crypto_span cursor = attributes->value;
	struct payload_mm_crypto_span previous = { 0 };
	enum {
		CONTENT_TYPE = 3, MESSAGE_DIGEST = 4, SIGNING_TIME = 5, SMIME_CAPABILITIES = 15,
	};
	const unsigned int required = (1U << CONTENT_TYPE) | (1U << MESSAGE_DIGEST);
	unsigned int seen = 0;

	while (cursor.size) {
		struct der_object attr, oid, value;
		struct payload_mm_crypto_span fields, values;

		if (!der_expect(&cursor, DER_SEQUENCE, &attr) ||
		    attr.full.size > PAYLOAD_MM_MAX_CMS_ATTRIBUTE_SIZE ||
		    (previous.data && span_order(previous, attr.full) >= 0))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		previous = attr.full;
		fields = attr.value;
		if (!der_expect(&fields, MBEDTLS_ASN1_OID, &oid) ||
		    oid.value.size != sizeof(MBEDTLS_OID_PKCS9) ||
		    memcmp(oid.value.data, MBEDTLS_OID_PKCS9, sizeof(MBEDTLS_OID_PKCS9) - 1) ||
		    !der_enter(&fields, DER_SET, &values) || fields.size ||
		    !der_read(&values, &value) || values.size)
			return PAYLOAD_MM_VERIFY_MALFORMED;

		const unsigned int type = oid.value.data[oid.value.size - 1];
		if (type > SMIME_CAPABILITIES || (seen & (1U << type)))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		seen |= 1U << type;
		switch (type) {
		case CONTENT_TYPE:
			if (!OID_IS(value, MBEDTLS_OID_PKCS7_DATA))
				return PAYLOAD_MM_VERIFY_MALFORMED;
			break;
		case MESSAGE_DIGEST:
			if (value.tag != MBEDTLS_ASN1_OCTET_STRING ||
			    value.value.size != digest_size)
				return PAYLOAD_MM_VERIFY_MALFORMED;
			if (mbedtls_ct_memcmp(value.value.data, digest, digest_size))
				return PAYLOAD_MM_VERIFY_REJECTED;
			break;
		case SIGNING_TIME:
			if (value.tag != MBEDTLS_ASN1_UTC_TIME &&
			    value.tag != MBEDTLS_ASN1_GENERALIZED_TIME)
				return PAYLOAD_MM_VERIFY_MALFORMED;
			break;
		case SMIME_CAPABILITIES:
			if (value.tag != DER_SEQUENCE)
				return PAYLOAD_MM_VERIFY_MALFORMED;
			break;
		default:
			return PAYLOAD_MM_VERIFY_MALFORMED;
		}
	}
	return (seen & required) == required ? PAYLOAD_MM_VERIFY_OK :
		PAYLOAD_MM_VERIFY_MALFORMED;
}

static bool read_certificates(struct payload_mm_crypto_span *fields,
	struct payload_mm_cms_verified_signer *result,
	struct certificate_identity identities[])
{
	struct payload_mm_crypto_span certs;
	struct der_object cert;

	if (!der_enter(fields, DER_CONTEXT_0, &certs) || !certs.size)
		return false;
	while (certs.size) {
		size_t i = result->certificate_count;
		struct certificate_identity identity;

		if (i == ARRAY_SIZE(result->certificates) ||
		    !der_expect(&certs, DER_SEQUENCE, &cert) ||
		    !certificate_identity(&cert, &identity))
			return false;
		/* Normalize EFI's certificate order and reject duplicate certificates. */
		while (i) {
			const int order = span_order(cert.full, result->certificates[i - 1]);

			if (!order)
				return false;
			if (order > 0)
				break;
			result->certificates[i] = result->certificates[i - 1];
			identities[i] = identities[i - 1];
			i--;
		}
		result->certificates[i] = cert.full;
		identities[i] = identity;
		result->certificate_count++;
	}
	return true;
}

/*
 * Internal SMM consumer: trusted code hashes its privately copied content after
 * CMS selects the digest algorithm. The callback cannot grant signature trust.
 */
typedef enum payload_mm_verify_status payload_mm_cms_content_hash_fn(void *context,
	enum payload_mm_hash_algorithm algorithm,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE]);

static enum payload_mm_verify_status verify_signed_data(
	const struct payload_mm_crypto_span *signed_data,
	payload_mm_cms_content_hash_fn *hash_content, void *hash_context,
	struct payload_mm_cms_verified_signer *result,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE])
{
	struct certificate_identity identities[PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES];
	struct payload_mm_crypto_span input = { signed_data->data, signed_data->size };
	struct payload_mm_crypto_span fields, contents;
	struct der_object object, issuer, serial, attrs = { 0 };
	mbedtls_asn1_buf rsa;
	size_t objects = 0;

	if (!der_expect(&input, DER_SEQUENCE, &object) || input.size ||
	    !der_validate(&object, 0, &objects))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	fields = object.value;
	if (fields.size && fields.data[0] == MBEDTLS_ASN1_OID) {
		if (!der_read(&fields, &object) ||
		    !OID_IS(object, MBEDTLS_OID_PKCS7_SIGNED_DATA) ||
		    !der_enter(&fields, DER_CONTEXT_0, &contents) || fields.size ||
		    !der_enter(&contents, DER_SEQUENCE, &fields) || contents.size)
			return PAYLOAD_MM_VERIFY_MALFORMED;
	}
	if (!version_one(&fields) || !der_enter(&fields, DER_SET, &contents) ||
	    !der_expect(&contents, DER_SEQUENCE, &object) || contents.size)
		return PAYLOAD_MM_VERIFY_MALFORMED;
	const enum payload_mm_hash_algorithm algorithm = hash_algorithm(&object);
	if (!algorithm)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	result->digest_algorithm = algorithm;
	const size_t digest_size = payload_mm_hash_digest_size(algorithm);
	enum payload_mm_verify_status status = hash_content(hash_context, algorithm, digest);
	if (status)
		return status;

	if (!der_enter(&fields, DER_SEQUENCE, &contents))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (!der_read(&contents, &object) || !OID_IS(object, MBEDTLS_OID_PKCS7_DATA) ||
	    contents.size)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	if (!read_certificates(&fields, result, identities) ||
	    !der_enter(&fields, DER_SET, &contents) || fields.size)
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (!der_enter(&contents, DER_SEQUENCE, &fields) || contents.size)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	if (!version_one(&fields) || !der_enter(&fields, DER_SEQUENCE, &contents) ||
	    !der_expect(&contents, DER_SEQUENCE, &issuer) ||
	    !der_read(&contents, &serial) || !positive_integer(&serial) || contents.size ||
	    !der_expect(&fields, DER_SEQUENCE, &object))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (hash_algorithm(&object) != algorithm)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;

	/* Older EFI updates sign the content directly and omit signed attributes. */
	if (fields.size && fields.data[0] == DER_CONTEXT_0) {
		if (!der_read(&fields, &attrs))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		status = check_attributes(&attrs, digest, digest_size);
		if (status)
			return status;
	}

	if (!der_expect(&fields, DER_SEQUENCE, &object))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (!get_algorithm(&object, &rsa) || MBEDTLS_OID_CMP(MBEDTLS_OID_PKCS1_RSA, &rsa))
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	if (!der_expect(&fields, MBEDTLS_ASN1_OCTET_STRING, &object) || fields.size ||
	    !object.value.size || object.value.size > PAYLOAD_MM_CRYPTO_MAX_SIGNATURE_SIZE)
		return PAYLOAD_MM_VERIFY_MALFORMED;

	for (size_t i = 0; i < result->certificate_count; i++) {
		if (!span_equal(identities[i].issuer, issuer.full) ||
		    !span_equal(identities[i].serial, serial.value))
			continue;
		if (result->signer_certificate.data)
			return PAYLOAD_MM_VERIFY_REJECTED;
		result->signer_certificate = result->certificates[i];
	}
	if (!result->signer_certificate.data)
		return PAYLOAD_MM_VERIFY_REJECTED;

	if (attrs.full.size) {
		const uint8_t tag = DER_SET;
		const struct payload_mm_crypto_span spans[] = {
			{ &tag, 1 }, { attrs.full.data + 1, attrs.full.size - 1 },
		};

		status = payload_mm_hash_spans(algorithm, spans, ARRAY_SIZE(spans), digest);
		if (status)
			return status;
	}
	return payload_mm_rsa_verify(&result->signer_certificate, algorithm,
		digest, digest_size, &object.value);
}

static bool inputs_valid(const struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *cms,
	const struct payload_mm_cms_verified_signer *verified)
{
	return owner && verified && cms &&
		!((uintptr_t)owner % _Alignof(*owner)) &&
		!((uintptr_t)verified % _Alignof(*verified)) &&
		!((uintptr_t)cms % _Alignof(*cms)) &&
		!authvar_ranges_overlap(owner, sizeof(*owner), verified, sizeof(*verified)) &&
		!authvar_ranges_overlap(owner, sizeof(*owner), cms, sizeof(*cms)) &&
		!authvar_ranges_overlap(verified, sizeof(*verified), cms, sizeof(*cms)) &&
		cms->size && cms->size <= PAYLOAD_MM_MAX_CMS_SIZE &&
		!authvar_ranges_overlap(owner, sizeof(*owner), cms->data, cms->size) &&
		!authvar_ranges_overlap(verified, sizeof(*verified), cms->data, cms->size);
}

static enum payload_mm_verify_status cms_verify_streamed(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *signed_data,
	payload_mm_cms_content_hash_fn *hash_content, void *hash_context,
	struct payload_mm_cms_verified_signer *verified)
{
	struct payload_mm_cms_verified_signer published = { 0 };
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE];

	if (!hash_content || !inputs_valid(owner, signed_data, verified))
		return PAYLOAD_MM_VERIFY_INVALID;
	enum payload_mm_verify_status status = payload_mm_crypto_begin(owner);
	if (status)
		return status;
	status = verify_signed_data(signed_data, hash_content, hash_context, &published,
		digest);
	status = payload_mm_crypto_end(owner, status);
	mbedtls_platform_zeroize(digest, sizeof(digest));
	if (status == PAYLOAD_MM_VERIFY_OK)
		*verified = published;
	return status;
}

struct cms_content_spans {
	const struct payload_mm_crypto_span *spans;
	size_t count;
};

static enum payload_mm_verify_status hash_content_spans(void *context,
	enum payload_mm_hash_algorithm algorithm,
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE])
{
	const struct cms_content_spans *content = context;

	return payload_mm_hash_spans(algorithm, content->spans, content->count, digest);
}

enum payload_mm_verify_status payload_mm_cms_verify_detached_untrusted(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *signed_data,
	const struct payload_mm_crypto_span *content_spans, size_t content_count,
	struct payload_mm_cms_verified_signer *verified)
{
	struct cms_content_spans content = { content_spans, content_count };

	if (!content_spans || (uintptr_t)content_spans % _Alignof(*content_spans) ||
	    !content_count || content_count > PAYLOAD_MM_HASH_MAX_SPANS ||
	    authvar_ranges_overlap(owner, sizeof(*owner), content_spans,
		content_count * sizeof(*content_spans)) ||
	    authvar_ranges_overlap(verified, sizeof(*verified), content_spans,
		content_count * sizeof(*content_spans)))
		return PAYLOAD_MM_VERIFY_INVALID;
	for (size_t i = 0; i < content_count; i++) {
		if (authvar_ranges_overlap(owner, sizeof(*owner),
			content_spans[i].data, content_spans[i].size) ||
		    authvar_ranges_overlap(verified, sizeof(*verified),
			content_spans[i].data, content_spans[i].size))
			return PAYLOAD_MM_VERIFY_INVALID;
	}
	return cms_verify_streamed(owner, signed_data, hash_content_spans, &content, verified);
}
