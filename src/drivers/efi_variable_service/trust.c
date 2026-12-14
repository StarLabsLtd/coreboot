/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Check a verified signer against the certificates of a key variable, and
 * against the signer a private authenticated variable is bound to.
 */

#include <commonlib/endian.h>
#include <commonlib/helpers.h>
#include <mbedtls/asn1.h>
#include <mbedtls/constant_time.h>
#include <mbedtls/oid.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/x509_crt.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "ass_crypto.h"
#include "ass_verify.h"

static enum ass_verify_status ass_trust_anchor_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *verified,
	const struct ass_span *trust_anchor)
{
	struct ass_span intermediates[ASS_CRYPTO_MAX_CERTIFICATES];
	struct ass_span leaf = { 0 };
	size_t intermediate_count = 0;

	/* The certificates were located by the CMS parser within signed_data. */
	if (!trust_anchor->size || trust_anchor->size > ASS_CRYPTO_MAX_CERTIFICATE_SIZE ||
	    verified->certificate_count > ASS_CRYPTO_MAX_CERTIFICATES)
		return ASS_VERIFY_INVALID;

	for (size_t i = 0; i < verified->certificate_count; i++) {
		const struct ass_span *cert = &verified->certificates[i];

		if (cert->data == verified->signer_certificate.data &&
		    cert->size == verified->signer_certificate.size)
			leaf = *cert;
		else
			intermediates[intermediate_count++] = *cert;
	}
	if (!leaf.data)
		return ASS_VERIFY_INVALID;

	enum ass_verify_status status = ass_crypto_begin(owner);

	if (status != ASS_VERIFY_OK)
		return status;
	status = ass_x509_chain_verify_detailed(&leaf, intermediates,
		intermediate_count, trust_anchor);
	return ass_crypto_end(owner, status);
}

struct trust_search {
	struct ass_crypto_owner *owner;
	const struct ass_cms_verified_signer *signer;
	enum ass_target key;
};

static enum ass_verify_status verify_certificate(void *context,
	const struct ass_span *certificate)
{
	const struct trust_search *search = context;
	const struct ass_span *signer = &search->signer->signer_certificate;

	/* EDK2 requires the signer itself to be the enrolled PK on every PK route. */
	if (search->key == ASS_TARGET_PK &&
	    (signer->size != certificate->size ||
	     memcmp(signer->data, certificate->data, signer->size)))
		return ASS_VERIFY_REJECTED;

	return ass_trust_anchor_verify(search->owner, search->signer, certificate);
}

enum ass_verify_status ass_trust_store_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_store_index *index,
	enum ass_target target)
{
	/* PK and KEK updates require PK. Image databases also accept KEK. */
	const enum ass_target last = target >= ASS_TARGET_DB ?
		ASS_TARGET_KEK : ASS_TARGET_PK;
	const uint32_t attributes = EFI_VARIABLE_NON_VOLATILE |
		EFI_VARIABLE_BOOTSERVICE_ACCESS |
		EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS;

	for (enum ass_target key = ASS_TARGET_PK;
	     key <= last; key++) {
		const struct ass_store_entry *entry =
			ass_key_find(index, key);

		if (!entry)
			continue;
		if ((entry->attributes & ~EFI_VARIABLE_RUNTIME_ACCESS) != attributes)
			return ASS_VERIFY_MALFORMED;
		const void *data = ass_store_data(index, entry);

		if (!data)
			return ASS_VERIFY_INVALID;
		struct trust_search search = {
			.owner = owner,
			.signer = signer,
			.key = key,
		};
		enum ass_verify_status status =
			ass_signature_db_visit_x509(
			owner, data, entry->data_size, key == ASS_TARGET_PK ?
			ASS_PLATFORM_KEY : ASS_SIGNATURE_DB,
			verify_certificate, &search);

		if (status != ASS_VERIFY_REJECTED)
			return status;
	}
	return ASS_VERIFY_REJECTED;
}
