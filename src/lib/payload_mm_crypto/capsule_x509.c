/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/x509_crt.h>
#include <mldsa_native.h>
#include <string.h>

#include "crypto.h"
#include "der.h"
#include "payload_mm_crypto_platform.h"
#include "x509_internal.h"

struct capsule_certificate {
	mbedtls_x509_crt crt;
	const uint8_t *mldsa_key;
};

/*
 * The pinned X.509 parser supplies names, extensions and original TBS bytes.
 * Extend its algorithm parsing only for the objects owned by the capsule
 * verifier, under the existing crypto arena's exclusive ownership.
 */
static struct capsule_certificate *parsing_capsule_cert;

int ass_capsule_parse_subpubkey(unsigned char **p, const unsigned char *end,
	mbedtls_pk_context *key);
int ass_capsule_get_sig_alg(const mbedtls_x509_buf *oid,
	const mbedtls_x509_buf *params, mbedtls_md_type_t *md, mbedtls_pk_type_t *pk,
	void **options);

int ass_capsule_parse_subpubkey(unsigned char **p, const unsigned char *end,
	mbedtls_pk_context *key)
{
	struct der_cursor cursor = { *p, end - *p };
	struct der_cursor algorithm;
	struct der_cursor spki;
	struct der_object object;
	struct der_object oid;

	if (!parsing_capsule_cert || key != &parsing_capsule_cert->crt.pk)
		return mbedtls_pk_parse_subpubkey(p, end, key);
	if (!der_expect(&cursor, 0x30, &object) || !der_only(&object, 0x30, &spki) ||
	    !der_expect(&spki, 0x30, &object) || !der_only(&object, 0x30, &algorithm) ||
	    !der_expect(&algorithm, 0x06, &oid))
		return MBEDTLS_ERR_PK_KEY_INVALID_FORMAT;
	if (!oid_is(&oid, mldsa65_oid, sizeof(mldsa65_oid)))
		return mbedtls_pk_parse_subpubkey(p, end, key);
	if (algorithm.size || !der_expect(&spki, 0x03, &object) || spki.size ||
	    object.value.size != 1 + MLDSA65_PUBLICKEYBYTES || object.value.data[0])
		return MBEDTLS_ERR_PK_INVALID_PUBKEY;
	parsing_capsule_cert->mldsa_key = object.value.data + 1;
	*p = (unsigned char *)cursor.data;
	return 0;
}

int ass_capsule_get_sig_alg(const mbedtls_x509_buf *oid,
	const mbedtls_x509_buf *params, mbedtls_md_type_t *md, mbedtls_pk_type_t *pk,
	void **options)
{
	if (!parsing_capsule_cert || oid != &parsing_capsule_cert->crt.sig_oid ||
	    oid->len != sizeof(mldsa65_oid) || memcmp(oid->p, mldsa65_oid, oid->len))
		return mbedtls_x509_get_sig_alg(oid, params, md, pk, options);
	if (params->tag || params->len || *options)
		return MBEDTLS_ERR_X509_INVALID_ALG;
	*md = MBEDTLS_MD_NONE;
	*pk = MBEDTLS_PK_NONE;
	return 0;
}

static bool extensions_supported(const mbedtls_x509_buf *extensions)
{
	static const uint8_t basic_constraints[] = { 0x55, 0x1d, 0x13 };
	static const uint8_t name_constraints[] = { 0x55, 0x1d, 0x1e };
	struct der_cursor cursor = { extensions->p, extensions->len };
	struct der_cursor fields;
	struct der_object object;

	if (!cursor.size)
		return true;
	if (!der_expect(&cursor, 0x30, &object) || cursor.size ||
	    !der_only(&object, 0x30, &cursor) || !cursor.size)
		return false;
	while (cursor.size) {
		if (!der_expect(&cursor, 0x30, &object) || !der_only(&object, 0x30, &fields) ||
		    !der_expect(&fields, 0x06, &object) ||
		    oid_is(&object, name_constraints, sizeof(name_constraints)))
			return false;
		if (!oid_is(&object, basic_constraints, sizeof(basic_constraints)))
			continue;
		if (fields.size && fields.data[0] == 0x01 &&
		    (!der_expect(&fields, 0x01, &object) ||
		     object.value.size != 1 || object.value.data[0] != 0xff))
			return false;
		if (!der_expect(&fields, 0x04, &object) || fields.size)
			return false;
		fields = (struct der_cursor) { object.value.data, object.value.size };
		if (!der_expect(&fields, 0x30, &object) || fields.size ||
		    !der_only(&object, 0x30, &fields))
			return false;
		/* A path length is meaningful only together with an explicit cA TRUE. */
		if (fields.size &&
		    (!der_expect(&fields, 0x01, &object) ||
		     object.value.size != 1 || object.value.data[0] != 0xff))
			return false;
		if (fields.size &&
		    (!der_expect(&fields, 0x02, &object) || fields.size ||
		     !object.value.size || (object.value.data[0] & 0x80) ||
		     (object.value.size > 1 && !object.value.data[0] &&
		      !(object.value.data[1] & 0x80))))
			return false;
	}
	return true;
}

static bool parse_certificate(struct capsule_certificate *cert,
	const struct payload_mm_crypto_span *der)
{
	parsing_capsule_cert = cert;
	int ret = mbedtls_x509_crt_parse_der_nocopy(&cert->crt, der->data, der->size);
	parsing_capsule_cert = NULL;

	if (ret || cert->crt.raw.len != der->size || cert->crt.serial.tag != MBEDTLS_ASN1_INTEGER ||
	    !extensions_supported(&cert->crt.v3_ext))
		return false;
	if (cert->mldsa_key)
		return true;
	const size_t bits = mbedtls_pk_get_bitlen(&cert->crt.pk);
	return mbedtls_pk_can_do(&cert->crt.pk, MBEDTLS_PK_RSA) &&
		bits >= PAYLOAD_MM_CRYPTO_MIN_RSA_BITS && bits <= PAYLOAD_MM_CRYPTO_MAX_RSA_BITS;
}

static bool capsule_signer_allowed(const struct capsule_certificate *cert)
{
	return cert->mldsa_key &&
		!mbedtls_x509_crt_check_key_usage(&cert->crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
}

static bool issuer_can_sign(const mbedtls_x509_crt *crt, bool trusted)
{
	const bool legacy_ca = trusted && crt->version == 1 &&
		payload_mm_x509_name_equal(&crt->issuer, &crt->subject);

	return (crt->MBEDTLS_PRIVATE(ca_istrue) || legacy_ca) &&
		!mbedtls_x509_crt_check_key_usage(crt, MBEDTLS_X509_KU_KEY_CERT_SIGN);
}

bool payload_mm_capsule_x509_anchor_valid(struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *der)
{
	struct capsule_certificate anchor = { 0 };

	if (payload_mm_crypto_begin(owner))
		return false;
	const bool valid = parse_certificate(&anchor, der) &&
		(capsule_signer_allowed(&anchor) || issuer_can_sign(&anchor.crt, true));

	mbedtls_x509_crt_free(&anchor.crt);
	return payload_mm_crypto_end(owner, valid ? PAYLOAD_MM_VERIFY_OK :
		PAYLOAD_MM_VERIFY_MALFORMED) == PAYLOAD_MM_VERIFY_OK;
}

static bool mldsa_verify(const uint8_t *key, const uint8_t *signature,
	const void *message, size_t size, const struct ass_mldsa_scratch *workspace)
{
	struct ass_mldsa_scratch scratch = *workspace;

	return PQCP_MLDSA_NATIVE_MLDSA65_verify(signature, message, size, NULL, 0, key,
		&scratch) == 0;
}

static bool certificate_signature_valid(const struct capsule_certificate *child,
	struct capsule_certificate *parent, const struct ass_mldsa_scratch *scratch)
{
	const mbedtls_x509_buf *sig = &child->crt.MBEDTLS_PRIVATE(sig);
	const mbedtls_x509_buf *tbs = &child->crt.tbs;
	const mbedtls_pk_type_t pk = child->crt.MBEDTLS_PRIVATE(sig_pk);
	const mbedtls_md_type_t md = child->crt.MBEDTLS_PRIVATE(sig_md);
	uint8_t digest[PAYLOAD_MM_MAX_DIGEST_SIZE];

	if (parent->mldsa_key)
		return pk == MBEDTLS_PK_NONE && sig->len == MLDSA65_BYTES &&
			mldsa_verify(parent->mldsa_key, sig->p, tbs->p, tbs->len, scratch);
	if (pk != MBEDTLS_PK_RSA || (md != MBEDTLS_MD_SHA256 &&
	    md != MBEDTLS_MD_SHA384 && md != MBEDTLS_MD_SHA512))
		return false;

	const mbedtls_md_info_t *info = mbedtls_md_info_from_type(md);
	return info && !mbedtls_md(info, tbs->p, tbs->len, digest) &&
		!mbedtls_pk_verify(&parent->crt.pk, md, digest, mbedtls_md_get_size(info),
			sig->p, sig->len);
}

static bool buffer_equal(const mbedtls_x509_buf *left, const mbedtls_x509_buf *right)
{
	return left->len == right->len && bytes_equal(left->p, right->p, left->len);
}

static bool authority_matches(const mbedtls_x509_crt *child, const mbedtls_x509_crt *parent)
{
	const mbedtls_x509_authority *aki = &child->authority_key_id;

	if (aki->keyIdentifier.p && parent->subject_key_id.p &&
	    !buffer_equal(&aki->keyIdentifier, &parent->subject_key_id))
		return false;
	if (aki->authorityCertSerialNumber.p &&
	    !buffer_equal(&aki->authorityCertSerialNumber, &parent->serial))
		return false;
	for (const mbedtls_x509_sequence *name = &aki->authorityCertIssuer; name;
	     name = name->next) {
		/* directoryName is explicit and contains a complete DER Name. */
		if (name->buf.tag == 0xa4)
			return buffer_equal(&name->buf, &parent->issuer_raw);
	}
	return true;
}

static bool issuer_allowed(const struct capsule_certificate *child,
	const struct capsule_certificate *parent, size_t ca_below, bool trusted)
{
	const mbedtls_x509_crt *crt = &parent->crt;
	const int max_pathlen = crt->MBEDTLS_PRIVATE(max_pathlen);

	return issuer_can_sign(crt, trusted) &&
		(!max_pathlen || ca_below < (size_t)max_pathlen) &&
		payload_mm_x509_name_equal(&child->crt.issuer, &crt->subject) &&
		authority_matches(&child->crt, crt);
}

static bool chain_trusted(struct capsule_certificate *certs, size_t count,
	size_t signer, struct capsule_certificate *anchor,
	const struct ass_mldsa_scratch *scratch)
{
	size_t ca_below[PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES];
	bool checked[PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES] = { 0 };

	for (size_t i = 0; i < count; i++)
		ca_below[i] = SIZE_MAX;
	ca_below[signer] = 0;

	/* Try paths with fewer non-self-issued intermediates first. */
	for (;;) {
		size_t child = count;
		for (size_t i = 0; i < count; i++)
			if (!checked[i] && ca_below[i] != SIZE_MAX &&
			    (child == count || ca_below[i] < ca_below[child]))
				child = i;
		if (child == count)
			return false;
		checked[child] = true;

		const mbedtls_x509_crt *crt = &certs[child].crt;
		if (buffer_equal(&crt->raw, &anchor->crt.raw))
			return true;

		size_t depth = ca_below[child];
		if (child != signer && !payload_mm_x509_name_equal(&crt->issuer, &crt->subject))
			depth++;
		if (issuer_allowed(&certs[child], anchor, depth, true) &&
		    certificate_signature_valid(&certs[child], anchor, scratch))
			return true;
		for (size_t i = 0; i < count; i++)
			if (!checked[i] && depth < ca_below[i] &&
			    issuer_allowed(&certs[child], &certs[i], depth, false) &&
			    certificate_signature_valid(&certs[child], &certs[i], scratch))
				ca_below[i] = depth;
	}
}

static bool signer_matches(const struct payload_mm_capsule_signer_id *id,
	const mbedtls_x509_name *issuer, const mbedtls_x509_crt *cert)
{
	if (id->key_id.size)
		return cert->subject_key_id.len == id->key_id.size &&
			bytes_equal(cert->subject_key_id.p, id->key_id.data, id->key_id.size);
	return cert->serial.len == id->serial.size &&
		bytes_equal(cert->serial.p, id->serial.data, id->serial.size) &&
		payload_mm_x509_name_equal(&cert->issuer, issuer);
}

enum payload_mm_verify_status payload_mm_capsule_x509_verify(
	const struct payload_mm_crypto_span *certificates, size_t count,
	const struct payload_mm_capsule_signer_id *signer_id,
	const struct payload_mm_crypto_span *anchor_der,
	const struct payload_mm_crypto_span *attributes,
	const struct payload_mm_crypto_span *signature, void *buffer, size_t buffer_size)
{
	struct capsule_certificate anchor = { 0 };
	mbedtls_x509_name issuer = { 0 };
	size_t signer = count;
	enum payload_mm_verify_status status = PAYLOAD_MM_VERIFY_MALFORMED;

	if (buffer_size < MLD_TOTAL_ALLOC_65_VERIFY)
		return PAYLOAD_MM_VERIFY_NO_MEMORY;
	const struct ass_mldsa_scratch scratch = {
		.next = buffer, .available = buffer_size,
	};
	struct capsule_certificate *certs = payload_mm_crypto_calloc(count, sizeof(*certs));
	uint8_t *signed_set = payload_mm_crypto_calloc(1, attributes->size);
	if (!certs || !signed_set)
		return PAYLOAD_MM_VERIFY_NO_MEMORY;

	if (signer_id->issuer.size) {
		struct der_cursor name = { signer_id->issuer.data, signer_id->issuer.size };
		struct der_object object;
		if (!der_expect(&name, 0x30, &object) || name.size)
			goto out;
		unsigned char *p = (unsigned char *)object.value.data;
		const unsigned char *end = p + object.value.size;
		if (mbedtls_x509_get_name(&p, end, &issuer) || p != end)
			goto out;
	}
	if (!parse_certificate(&anchor, anchor_der))
		goto out;
	for (size_t i = 0; i < count; i++) {
		if (!parse_certificate(&certs[i], &certificates[i]))
			goto out;
		if (!signer_matches(signer_id, &issuer, &certs[i].crt))
			continue;
		if (signer != count) {
			status = PAYLOAD_MM_VERIFY_REJECTED;
			goto out;
		}
		signer = i;
	}

	status = PAYLOAD_MM_VERIFY_REJECTED;
	if (signer == count || !capsule_signer_allowed(&certs[signer]))
		goto out;
	/* SignedAttrs is carried with an implicit tag and signed as a DER SET OF. */
	memcpy(signed_set, attributes->data, attributes->size);
	signed_set[0] = 0x31;
	if (mldsa_verify(certs[signer].mldsa_key, signature->data, signed_set,
			 attributes->size, &scratch) &&
	    chain_trusted(certs, count, signer, &anchor, &scratch))
		status = PAYLOAD_MM_VERIFY_OK;
out:
	for (size_t i = 0; i < count; i++)
		mbedtls_x509_crt_free(&certs[i].crt);
	mbedtls_x509_crt_free(&anchor.crt);
	mbedtls_asn1_free_named_data_list_shallow(issuer.next);
	return status;
}
