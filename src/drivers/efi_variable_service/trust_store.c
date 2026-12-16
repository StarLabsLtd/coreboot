/* SPDX-License-Identifier: GPL-2.0-only */

#include <string.h>

#include "ass_verify.h"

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
	const uint32_t attributes = ASS_ATTR_NON_VOLATILE |
		ASS_ATTR_BOOTSERVICE_ACCESS |
		ASS_ATTR_TIME_AUTHENTICATED;

	for (enum ass_target key = ASS_TARGET_PK;
	     key <= last; key++) {
		const struct ass_store_entry *entry =
			ass_key_find(index, key);

		if (!entry)
			continue;
		if ((entry->attributes & ~ASS_ATTR_RUNTIME_ACCESS) != attributes)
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
