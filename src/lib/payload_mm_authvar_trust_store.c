/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_signature_db.h>
#include <boot/payload_mm_authvar_trust_store.h>
#include <string.h>

struct trust_search {
	struct payload_mm_crypto_owner *owner;
	const struct payload_mm_crypto_span *signed_data;
	const struct payload_mm_cms_verified_signer *signer;
	enum payload_mm_authvar_target key;
};

static bool same_certificate(const struct payload_mm_crypto_span *left,
	const struct payload_mm_crypto_span *right)
{
	return left->size == right->size && !memcmp(left->data, right->data, left->size);
}

static enum payload_mm_verify_status verify_certificate(void *context,
	const struct payload_mm_crypto_span *certificate)
{
	const struct trust_search *search = context;
	const struct payload_mm_cms_verified_signer *signer = search->signer;
	size_t matches = 0;

	if (search->key == PAYLOAD_MM_AUTHVAR_TARGET_KEK)
		return payload_mm_authvar_trust_anchor_verify(search->owner,
			search->signed_data, signer, certificate);

	/* PK authorizes by exact signer identity, not by certificate chain. */
	if (!same_certificate(&signer->signer_certificate, certificate))
		return PAYLOAD_MM_VERIFY_REJECTED;
	for (size_t i = 0; i < signer->certificate_count; i++)
		matches += same_certificate(&signer->certificates[i], certificate);
	return matches == 1 ? PAYLOAD_MM_VERIFY_OK : PAYLOAD_MM_VERIFY_REJECTED;
}

enum payload_mm_verify_status payload_mm_authvar_trust_store_verify(
	struct payload_mm_crypto_owner *owner, const struct payload_mm_crypto_span *signed_data,
	const struct payload_mm_cms_verified_signer *signer,
	const struct payload_mm_authvar_store_index *index,
	enum payload_mm_authvar_target target)
{
	/* PK and KEK updates require PK. Image databases also accept KEK. */
	const enum payload_mm_authvar_target last = target >= PAYLOAD_MM_AUTHVAR_TARGET_DB ?
		PAYLOAD_MM_AUTHVAR_TARGET_KEK : PAYLOAD_MM_AUTHVAR_TARGET_PK;
	const uint32_t attributes = PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE |
		PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS |
		PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED;

	for (enum payload_mm_authvar_target key = PAYLOAD_MM_AUTHVAR_TARGET_PK;
	     key <= last; key++) {
		const struct payload_mm_authvar_store_entry *entry =
			payload_mm_authvar_key_find(index, key);

		if (!entry)
			continue;
		if ((entry->attributes & ~PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS) != attributes)
			return PAYLOAD_MM_VERIFY_MALFORMED;
		const void *data = payload_mm_authvar_store_data(index, entry);

		if (!data)
			return PAYLOAD_MM_VERIFY_INVALID;
		struct trust_search search = { owner, signed_data, signer, key };
		enum payload_mm_verify_status status =
			payload_mm_authvar_signature_db_visit_x509(
			owner, data, entry->data_size, key == PAYLOAD_MM_AUTHVAR_TARGET_PK ?
			PAYLOAD_MM_AUTHVAR_PLATFORM_KEY : PAYLOAD_MM_AUTHVAR_SIGNATURE_DB,
			verify_certificate, &search);

		if (status != PAYLOAD_MM_VERIFY_REJECTED)
			return status;
	}
	return PAYLOAD_MM_VERIFY_REJECTED;
}
