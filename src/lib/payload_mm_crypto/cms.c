/* SPDX-License-Identifier: GPL-2.0-only */

#include "payload_mm_cms.h"

#include "crypto.h"
#include "der.h"
#include "payload_mm_authvar_ranges.h"
#include "x509_internal.h"

#include <commonlib/helpers.h>
#include <mbedtls/oid.h>
#include <mbedtls/platform_util.h>

#define PAYLOAD_MM_MAX_CMS_ATTRIBUTES 16U
#define PAYLOAD_MM_MAX_CMS_OID_SIZE 64U

#ifdef PAYLOAD_MM_CAPSULE_CRYPTO
#include <mldsa_native.h>
#define CAPSULE_SIGNATURE_SIZE MLDSA65_BYTES
#else
#define CAPSULE_SIGNATURE_SIZE 0U
#endif

struct certificate_identity {
	struct payload_mm_crypto_span issuer;
	struct payload_mm_crypto_span serial;
};

static const uint8_t signed_data_oid[MBEDTLS_OID_SIZE(MBEDTLS_OID_PKCS7_SIGNED_DATA)] =
	MBEDTLS_OID_PKCS7_SIGNED_DATA;
static const uint8_t data_oid[MBEDTLS_OID_SIZE(MBEDTLS_OID_PKCS7_DATA)] =
	MBEDTLS_OID_PKCS7_DATA;
static const uint8_t sha256_oid[MBEDTLS_OID_SIZE(MBEDTLS_OID_DIGEST_ALG_SHA256)] =
	MBEDTLS_OID_DIGEST_ALG_SHA256;
static const uint8_t sha384_oid[MBEDTLS_OID_SIZE(MBEDTLS_OID_DIGEST_ALG_SHA384)] =
	MBEDTLS_OID_DIGEST_ALG_SHA384;
static const uint8_t sha512_oid[MBEDTLS_OID_SIZE(MBEDTLS_OID_DIGEST_ALG_SHA512)] =
	MBEDTLS_OID_DIGEST_ALG_SHA512;
static const uint8_t rsa_oid[MBEDTLS_OID_SIZE(MBEDTLS_OID_PKCS1_RSA)] =
	MBEDTLS_OID_PKCS1_RSA;

static const uint8_t content_type_oid[] = {
	0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x03,
};
static const uint8_t message_digest_oid[] = {
	0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x04,
};
static const uint8_t signing_time_oid[] = {
	0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x05,
};
static const uint8_t smime_capabilities_oid[] = {
	0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x0f,
};

static bool integer_is_one(const struct der_object *object)
{
	return object->tag == 0x02U && object->value.size == 1U &&
		object->value.data[0] == 1U;
}

static bool integer_canonical(const struct der_object *object)
{
	if (object->tag != 0x02U || object->value.size == 0U ||
	    (object->value.data[0] & 0x80U) != 0U)
		return false;
	return object->value.size == 1U || object->value.data[0] != 0U ||
		(object->value.data[1] & 0x80U) != 0U;
}

static bool der_integer_canonical(const struct der_object *object)
{
	if (object->value.size == 0U)
		return false;
	if (object->value.size == 1U)
		return true;
	return !(object->value.data[0] == 0U &&
		 (object->value.data[1] & 0x80U) == 0U) &&
		!(object->value.data[0] == 0xffU &&
		  (object->value.data[1] & 0x80U) != 0U);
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
	    mbedtls_x509_get_time(&cursor, end, &time) || cursor != end)
		return false;

	return object->tag == MBEDTLS_ASN1_UTC_TIME ||
		(time.year && (time.year < 1950 || time.year > 2049));
}

static bool der_primitive_canonical(const struct der_object *object)
{
	size_t unused;

	switch (object->tag) {
	case 0x01U:
		return object->value.size == 1U &&
			(object->value.data[0] == 0U ||
			 object->value.data[0] == 0xffU);
	case 0x02U:
		return der_integer_canonical(object);
	case 0x03U:
		if (object->value.size == 0U || object->value.data[0] > 7U)
			return false;
		unused = object->value.data[0];
		return (object->value.size != 1U || unused == 0U) &&
			(unused == 0U ||
			 (object->value.data[object->value.size - 1U] &
			  ((1U << unused) - 1U)) == 0U);
	case 0x05U:
		return object->value.size == 0U;
	case 0x06U:
		return der_oid_canonical(object);
	case 0x10U:
	case 0x11U:
		return false;
	case 0x17U:
	case 0x18U:
		return der_time_canonical(object);
	default:
		return object->tag != 0U;
	}
}

static bool hash_algorithm(const struct der_object *object,
	enum payload_mm_hash_algorithm *algorithm)
{
	if (!algorithm)
		return false;
	if (der_algorithm_oid(object, sha256_oid, sizeof(sha256_oid), true))
		*algorithm = PAYLOAD_MM_HASH_SHA256;
	else if (der_algorithm_oid(object, sha384_oid, sizeof(sha384_oid), true))
		*algorithm = PAYLOAD_MM_HASH_SHA384;
	else if (der_algorithm_oid(object, sha512_oid, sizeof(sha512_oid), true))
		*algorithm = PAYLOAD_MM_HASH_SHA512;
	else
		return false;
	return true;
}

static int span_order(const struct payload_mm_crypto_span *left,
	const struct payload_mm_crypto_span *right)
{
	size_t common = left->size < right->size ? left->size : right->size;
	size_t index;

	for (index = 0U; index < common; index++) {
		if (left->data[index] != right->data[index])
			return left->data[index] < right->data[index] ? -1 : 1;
	}
	if (left->size == right->size)
		return 0;
	return left->size < right->size ? -1 : 1;
}

static bool attribute_size_valid(size_t size)
{
	return size <= PAYLOAD_MM_MAX_CMS_ATTRIBUTE_SIZE;
}

static bool der_validate(const struct der_object *object, size_t depth,
	size_t *objects)
{
	struct payload_mm_crypto_span previous = { 0 };
	struct der_cursor cursor;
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
	cursor.data = object->value.data;
	cursor.size = object->value.size;
	while (cursor.size != 0U) {
		if (!der_read(&cursor, &child) ||
		    (object->tag == 0x31U && previous.data != NULL &&
		     span_order(&previous, &child.full) > 0) ||
		    !der_validate(&child, depth + 1U, objects))
			return false;
		previous = child.full;
	}
	return true;
}


static bool parse_certificate_identity(
	const struct payload_mm_crypto_span *certificate,
	struct certificate_identity *identity)
{
	struct der_cursor cursor = { certificate->data, certificate->size };
	struct der_cursor fields;
	struct der_object object;

	if (!der_expect(&cursor, 0x30U, &object) || cursor.size != 0U ||
	    !der_only(&object, 0x30U, &fields) ||
	    !der_expect(&fields, 0x30U, &object))
		return false;
	fields.data = object.value.data;
	fields.size = object.value.size;
	if (!der_read(&fields, &object))
		return false;
	if (object.tag == 0xa0U && !der_read(&fields, &object))
		return false;
	if (!integer_canonical(&object))
		return false;
	identity->serial = object.value;
	if (!der_expect(&fields, 0x30U, &object) ||
	    !der_expect(&fields, 0x30U, &object))
		return false;
	identity->issuer = object.full;
	return true;
}


enum signed_attributes_result {
	SIGNED_ATTRIBUTES_FORMAT,
	SIGNED_ATTRIBUTES_AUTHENTICATED,
	SIGNED_ATTRIBUTES_VALID,
};

static enum signed_attributes_result parse_signed_attributes(
	const struct der_object *attributes,
	const uint8_t *content_digest, size_t content_digest_size, bool capsule)
{
	static const uint8_t countersignature_oid[] = {
		0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x06,
	};
	struct der_cursor cursor = { attributes->value.data,
		attributes->value.size };
	struct payload_mm_crypto_span previous = { 0 };
	struct der_cursor attribute;
	struct der_cursor values;
	struct der_object object;
	struct der_object oid;
	struct der_object value_set;
	bool content_type = false;
	bool message_digest = false;
	bool signing_time = false;
	bool smime_capabilities = false;
	size_t count = 0U;
	size_t objects = 0U;

	while (cursor.size != 0U) {
		if (++count > PAYLOAD_MM_MAX_CMS_ATTRIBUTES ||
		    !der_expect(&cursor, 0x30U, &object) ||
		    !attribute_size_valid(object.full.size) ||
		    (previous.data != NULL && span_order(&previous, &object.full) >= 0))
			return SIGNED_ATTRIBUTES_FORMAT;
		previous = object.full;
		attribute.data = object.value.data;
		attribute.size = object.value.size;
		if (!der_expect(&attribute, 0x06U, &oid) ||
		    (capsule && !der_oid_canonical(&oid)) ||
		    oid.value.size > PAYLOAD_MM_MAX_CMS_OID_SIZE ||
		    !der_expect(&attribute, 0x31U, &value_set) ||
		    attribute.size != 0U)
			return SIGNED_ATTRIBUTES_FORMAT;
		if (!der_validate(&value_set, 0U, &objects))
			return SIGNED_ATTRIBUTES_FORMAT;
		values.data = value_set.value.data;
		values.size = value_set.value.size;
		if (oid_is(&oid, content_type_oid, sizeof(content_type_oid))) {
			if (content_type || !der_expect(&values, 0x06U, &object) ||
			    !oid_is(&object, data_oid, sizeof(data_oid)) ||
			    values.size != 0U)
				return SIGNED_ATTRIBUTES_FORMAT;
			content_type = true;
		} else if (oid_is(&oid, message_digest_oid,
			sizeof(message_digest_oid))) {
			if (message_digest || !der_expect(&values, 0x04U, &object) ||
			    object.value.size != content_digest_size ||
			    values.size != 0U)
				return SIGNED_ATTRIBUTES_FORMAT;
			if (!bytes_equal(object.value.data, content_digest,
				content_digest_size))
				return SIGNED_ATTRIBUTES_AUTHENTICATED;
			message_digest = true;
		} else if (oid_is(&oid, signing_time_oid,
			sizeof(signing_time_oid))) {
			if (signing_time || !der_read(&values, &object) ||
			    (object.tag != 0x17U && object.tag != 0x18U) ||
			    !der_time_canonical(&object) || values.size != 0U)
				return SIGNED_ATTRIBUTES_FORMAT;
			signing_time = true;
		} else if (oid_is(&oid, smime_capabilities_oid,
			sizeof(smime_capabilities_oid))) {
			if (smime_capabilities || !der_expect(&values, 0x30U, &object) ||
			    values.size != 0U)
				return SIGNED_ATTRIBUTES_FORMAT;
			smime_capabilities = true;
		} else if (!capsule || !values.size ||
			   oid_is(&oid, countersignature_oid, sizeof(countersignature_oid))) {
			return SIGNED_ATTRIBUTES_FORMAT;
		}
	}
	return content_type && message_digest ? SIGNED_ATTRIBUTES_VALID :
		SIGNED_ATTRIBUTES_FORMAT;
}

static enum payload_mm_verify_status parse_cms(
	const struct payload_mm_crypto_span *signed_data,
	payload_mm_cms_content_hash_fn *hash_content, void *hash_context,
	struct payload_mm_crypto_span *certificates,
	size_t *certificate_count, size_t *signer_index,
	struct payload_mm_crypto_span *signed_attributes,
	struct payload_mm_crypto_span *signature,
	enum payload_mm_hash_algorithm *digest_algorithm,
	uint8_t content_digest[PAYLOAD_MM_MAX_DIGEST_SIZE],
	struct payload_mm_capsule_signer_id *capsule_signer)
{
	struct certificate_identity identities[PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES];
	struct payload_mm_crypto_span signer_issuer;
	struct payload_mm_crypto_span signer_serial;
	struct der_cursor cursor = { signed_data->data, signed_data->size };
	struct der_cursor contents;
	struct der_cursor fields;
	struct der_object object;
	struct der_object algorithm;
	struct der_object first;
	struct payload_mm_crypto_span certificate;
	struct certificate_identity identity;
	size_t content_digest_size;
	const bool capsule = capsule_signer != NULL;
	bool key_id = false;
	size_t matches = 0U;
	size_t objects = 0U;
	size_t index;
	int order;
	enum payload_mm_hash_algorithm signer_algorithm;
	enum payload_mm_verify_status status;
	enum signed_attributes_result attributes_result;

	if (!der_expect(&cursor, 0x30U, &object) || cursor.size != 0U ||
	    !der_validate(&object, 0U, &objects) ||
	    !der_only(&object, 0x30U, &contents))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	cursor = contents;
	if (!der_read(&cursor, &first))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (oid_is(&first, signed_data_oid, sizeof(signed_data_oid))) {
		if (!der_expect(&cursor, 0xa0U, &object) || cursor.size != 0U ||
		    !der_only(&object, 0xa0U, &contents) ||
		    !der_expect(&contents, 0x30U, &object) || contents.size != 0U)
			return PAYLOAD_MM_VERIFY_MALFORMED;
		fields.data = object.value.data;
		fields.size = object.value.size;
	} else {
		if (capsule)
			return PAYLOAD_MM_VERIFY_MALFORMED;
		fields = contents;
	}
	if (!der_expect(&fields, 0x02U, &object))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	key_id = capsule && object.value.size == 1U && object.value.data[0] == 3U;
	if ((!key_id && !integer_is_one(&object)) || !der_expect(&fields, 0x31U, &object))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	contents.data = object.value.data;
	contents.size = object.value.size;
	if (!der_expect(&contents, 0x30U, &algorithm) || contents.size != 0U)
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (!hash_algorithm(&algorithm, digest_algorithm))
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	if (capsule && !der_algorithm_oid(&algorithm, sha512_oid, sizeof(sha512_oid), false))
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	content_digest_size = payload_mm_hash_digest_size(*digest_algorithm);
	status = hash_content(hash_context, *digest_algorithm, content_digest);
	if (status != PAYLOAD_MM_VERIFY_OK)
		return status;
	if (!der_expect(&fields, 0x30U, &object))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	contents.data = object.value.data;
	contents.size = object.value.size;
	if (!der_expect(&contents, 0x06U, &object) ||
	    !oid_is(&object, data_oid, sizeof(data_oid)) || contents.size != 0U)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	if (!der_expect(&fields, 0xa0U, &object))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	contents.data = object.value.data;
	contents.size = object.value.size;
	*certificate_count = 0U;
	while (contents.size != 0U) {
		if (*certificate_count ==
		    PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES ||
		    !der_expect(&contents, 0x30U, &object))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		certificate = object.full;
		if (!capsule && !parse_certificate_identity(&certificate, &identity))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		index = *certificate_count;
		while (index != 0U) {
			order = span_order(&certificate, &certificates[index - 1U]);
			if (order == 0 || (capsule && order < 0))
				return PAYLOAD_MM_VERIFY_MALFORMED;
			if (order > 0)
				break;
			certificates[index] = certificates[index - 1U];
			if (!capsule)
				identities[index] = identities[index - 1U];
			index--;
		}
		certificates[index] = certificate;
		if (!capsule)
			identities[index] = identity;
		(*certificate_count)++;
	}
	if (*certificate_count == 0U || !der_expect(&fields, 0x31U, &object) ||
	    fields.size != 0U)
		return PAYLOAD_MM_VERIFY_MALFORMED;
	contents.data = object.value.data;
	contents.size = object.value.size;
	if (!der_expect(&contents, 0x30U, &object) || contents.size != 0U)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	fields.data = object.value.data;
	fields.size = object.value.size;
	if (!der_expect(&fields, 0x02U, &object) || object.value.size != 1U ||
	    object.value.data[0] != (key_id ? 3U : 1U))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (key_id) {
		if (!der_expect(&fields, 0x80U, &object) || !object.value.size)
			return PAYLOAD_MM_VERIFY_MALFORMED;
		capsule_signer->key_id = object.value;
	} else {
		if (!der_expect(&fields, 0x30U, &object))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		contents = (struct der_cursor) { object.value.data, object.value.size };
		if (!der_expect(&contents, 0x30U, &object))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		signer_issuer = object.full;
		if (!der_expect(&contents, 0x02U, &object) ||
		    !integer_canonical(&object) || contents.size != 0U)
			return PAYLOAD_MM_VERIFY_MALFORMED;
		signer_serial = object.value;
		if (capsule) {
			capsule_signer->issuer = signer_issuer;
			capsule_signer->serial = signer_serial;
		}
	}
	if (!der_expect(&fields, 0x30U, &algorithm))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (!hash_algorithm(&algorithm, &signer_algorithm) ||
	    signer_algorithm != *digest_algorithm)
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	if (capsule && !der_algorithm_oid(&algorithm, sha512_oid, sizeof(sha512_oid), false))
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	/* Older authenticated variable updates sign the detached content directly. */
	if (fields.size && fields.data[0] == 0xa0U) {
		if (!der_expect(&fields, 0xa0U, &object))
			return PAYLOAD_MM_VERIFY_MALFORMED;
		attributes_result = parse_signed_attributes(&object, content_digest,
			content_digest_size, capsule);
		if (attributes_result != SIGNED_ATTRIBUTES_VALID)
			return attributes_result == SIGNED_ATTRIBUTES_AUTHENTICATED ?
				PAYLOAD_MM_VERIFY_REJECTED : PAYLOAD_MM_VERIFY_MALFORMED;
		*signed_attributes = object.full;
	} else if (capsule)
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (!der_expect(&fields, 0x30U, &algorithm))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (capsule ? !der_algorithm_oid(&algorithm, mldsa65_oid, sizeof(mldsa65_oid), false) :
	    !der_algorithm_oid(&algorithm, rsa_oid, sizeof(rsa_oid), true))
		return PAYLOAD_MM_VERIFY_UNSUPPORTED;
	if (!der_expect(&fields, 0x04U, &object) || fields.size != 0U)
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (capsule ? object.value.size != CAPSULE_SIGNATURE_SIZE :
	    (!object.value.size || object.value.size > PAYLOAD_MM_CRYPTO_MAX_SIGNATURE_SIZE))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	*signature = object.value;
	if (capsule)
		return PAYLOAD_MM_VERIFY_OK;
	for (index = 0U; index < *certificate_count; index++) {
		if (span_equal(&identities[index].issuer, &signer_issuer) &&
		    span_equal(&identities[index].serial, &signer_serial)) {
			*signer_index = index;
			matches++;
		}
	}
	if (matches != 1U)
		return PAYLOAD_MM_VERIFY_REJECTED;
	return PAYLOAD_MM_VERIFY_OK;
}


static bool authvar_cms_buffers_disjoint(
	const struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *signed_data,
	const struct payload_mm_crypto_span *content, size_t content_count,
	const struct payload_mm_cms_verified_signer *verified)
{
	const void *mutable_data[] = { owner, verified };
	const size_t mutable_sizes[] = { sizeof(*owner), sizeof(*verified) };
	const void *immutable_data[PAYLOAD_MM_HASH_MAX_SPANS + 3U];
	size_t immutable_sizes[PAYLOAD_MM_HASH_MAX_SPANS + 3U];
	size_t immutable_count = 0U;
	size_t left;
	size_t right;

	if (!authvar_range_valid(content, content_count * sizeof(*content)))
		return false;
	immutable_data[immutable_count] = signed_data;
	immutable_sizes[immutable_count++] = sizeof(*signed_data);
	immutable_data[immutable_count] = signed_data->data;
	immutable_sizes[immutable_count++] = signed_data->size;
	immutable_data[immutable_count] = content;
	immutable_sizes[immutable_count++] = content_count * sizeof(*content);
	for (left = 0U; left < content_count; left++) {
		immutable_data[immutable_count] = content[left].data;
		immutable_sizes[immutable_count++] = content[left].size;
	}
	for (left = 0U; left < ARRAY_SIZE(mutable_data); left++) {
		if (!authvar_range_valid(mutable_data[left], mutable_sizes[left]))
			return false;
		for (right = left + 1U; right < ARRAY_SIZE(mutable_data); right++)
			if (authvar_ranges_overlap(mutable_data[left], mutable_sizes[left],
				mutable_data[right], mutable_sizes[right]))
				return false;
		for (right = 0U; right < immutable_count; right++)
			if (authvar_ranges_overlap(mutable_data[left], mutable_sizes[left],
				immutable_data[right], immutable_sizes[right]))
				return false;
	}
	for (left = 0U; left < immutable_count; left++)
		if (!authvar_range_valid(immutable_data[left], immutable_sizes[left]))
			return false;
	return true;
}

enum payload_mm_verify_status payload_mm_cms_verify_streamed_untrusted(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *signed_data,
	payload_mm_cms_content_hash_fn *hash_content, void *hash_context,
	struct payload_mm_cms_verified_signer *verified)
{
	struct payload_mm_cms_verified_signer published = { 0 };
	struct payload_mm_crypto_span attributes = { 0 };
	struct payload_mm_crypto_span signature;
	struct payload_mm_crypto_span hash_spans[2];
	enum payload_mm_verify_status status;
	uint8_t attribute_tag = 0x31U;
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE];
	size_t signer;

	if (!owner || !verified || !signed_data || !hash_content ||
	    !authvar_range_valid(owner, sizeof(*owner)) ||
	    !authvar_range_valid(verified, sizeof(*verified)) ||
	    !authvar_range_valid(signed_data, sizeof(*signed_data)) ||
	    (uintptr_t)owner % _Alignof(*owner) ||
	    (uintptr_t)verified % _Alignof(*verified) ||
	    (uintptr_t)signed_data % _Alignof(*signed_data) ||
	    !signed_data->data ||
	    !signed_data->size || signed_data->size > PAYLOAD_MM_MAX_CMS_SIZE ||
	    !authvar_cms_buffers_disjoint(owner, signed_data, NULL, 0, verified))
		return PAYLOAD_MM_VERIFY_INVALID;
	status = payload_mm_crypto_begin(owner);
	if (status != PAYLOAD_MM_VERIFY_OK)
		return status;
	status = parse_cms(signed_data, hash_content, hash_context, published.certificates,
		&published.certificate_count, &signer, &attributes, &signature,
		&published.digest_algorithm, digest, NULL);
	if (status == PAYLOAD_MM_VERIFY_OK && attributes.size) {
		hash_spans[0].data = &attribute_tag;
		hash_spans[0].size = 1U;
		hash_spans[1].data = attributes.data + 1U;
		hash_spans[1].size = attributes.size - 1U;
		status = payload_mm_hash_spans(published.digest_algorithm,
			hash_spans, 2U, digest);
	}
	if (status == PAYLOAD_MM_VERIFY_OK)
		status = payload_mm_rsa_verify(&published.certificates[signer],
			published.digest_algorithm, digest,
			payload_mm_hash_digest_size(published.digest_algorithm),
			&signature);
	if (status == PAYLOAD_MM_VERIFY_OK)
		published.signer_certificate = published.certificates[signer];
	status = payload_mm_crypto_end(owner, status);
	mbedtls_platform_zeroize(digest, sizeof(digest));
	if (status == PAYLOAD_MM_VERIFY_OK)
		*verified = published;
	return status;
}

#ifdef PAYLOAD_MM_CAPSULE_CRYPTO
static enum payload_mm_verify_status capsule_anchor_der(
	const struct payload_mm_crypto_span *anchor)
{
	if (!anchor || !anchor->size || anchor->size > PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_SIZE ||
	    !authvar_range_valid(anchor->data, anchor->size))
		return PAYLOAD_MM_VERIFY_INVALID;

	struct der_cursor cursor = { anchor->data, anchor->size };
	struct der_object object;
	size_t objects = 0;

	if (!der_expect(&cursor, 0x30, &object) || cursor.size ||
	    !der_validate(&object, 0, &objects))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	return PAYLOAD_MM_VERIFY_OK;
}

bool payload_mm_capsule_anchor_valid(struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *der)
{
	return capsule_anchor_der(der) == PAYLOAD_MM_VERIFY_OK &&
		payload_mm_capsule_x509_anchor_valid(owner, der);
}

enum payload_mm_verify_status payload_mm_capsule_cms_verify(
	struct payload_mm_crypto_owner *owner, const struct payload_mm_crypto_span *cms,
	const struct payload_mm_crypto_span *anchor,
	payload_mm_cms_content_hash_fn *hash_content, void *hash_context,
	void *scratch, size_t scratch_size)
{
	struct payload_mm_crypto_span certificates[PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES];
	struct payload_mm_capsule_signer_id signer = { 0 };
	struct payload_mm_crypto_span attributes = { 0 };
	struct payload_mm_crypto_span signature;
	enum payload_mm_hash_algorithm algorithm;
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE];
	size_t count;
	enum payload_mm_verify_status status;

	if (!owner || !cms || !hash_content ||
	    !cms->size || cms->size > ASS_CAPSULE_CMS_MAX_SIZE ||
	    !authvar_range_valid(cms->data, cms->size) ||
	    !authvar_range_valid(scratch, scratch_size))
		return PAYLOAD_MM_VERIFY_INVALID;
	status = capsule_anchor_der(anchor);
	if (status != PAYLOAD_MM_VERIFY_OK)
		return status;
	status = payload_mm_crypto_begin(owner);
	if (status != PAYLOAD_MM_VERIFY_OK)
		return status;
	status = parse_cms(cms, hash_content, hash_context, certificates, &count, NULL,
		&attributes, &signature, &algorithm, digest, &signer);
	if (status == PAYLOAD_MM_VERIFY_OK)
		status = payload_mm_capsule_x509_verify(certificates, count, &signer, anchor,
			&attributes, &signature, scratch, scratch_size);
	mbedtls_platform_zeroize(digest, sizeof(digest));
	return payload_mm_crypto_end(owner, status);
}
#endif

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

	if (!owner || !verified || !signed_data || !content_spans ||
	    !authvar_range_valid(owner, sizeof(*owner)) ||
	    !authvar_range_valid(verified, sizeof(*verified)) ||
	    !authvar_range_valid(signed_data, sizeof(*signed_data)) ||
	    (uintptr_t)owner % _Alignof(*owner) ||
	    (uintptr_t)verified % _Alignof(*verified) ||
	    (uintptr_t)signed_data % _Alignof(*signed_data) ||
	    (uintptr_t)content_spans % _Alignof(*content_spans) ||
	    !signed_data->data ||
	    !signed_data->size || signed_data->size > PAYLOAD_MM_MAX_CMS_SIZE ||
	    !content_count || content_count > PAYLOAD_MM_HASH_MAX_SPANS ||
	    !authvar_cms_buffers_disjoint(owner, signed_data, content_spans,
		content_count, verified))
		return PAYLOAD_MM_VERIFY_INVALID;
	return payload_mm_cms_verify_streamed_untrusted(owner, signed_data,
		hash_content_spans, &content, verified);
}
