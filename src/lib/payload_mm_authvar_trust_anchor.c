/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>
#include <payload_mm_cms.h>

#include "payload_mm_authvar_authority.h"
#include "payload_mm_crypto/crypto.h"

enum payload_mm_verify_status payload_mm_authvar_trust_anchor_verify(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_crypto_span *signed_data,
	const struct payload_mm_cms_verified_signer *verified,
	const struct payload_mm_crypto_span *trust_anchor)
{
	struct payload_mm_crypto_span intermediates[PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES];
	struct payload_mm_crypto_span leaf = { 0 };
	size_t intermediate_count = 0;

	if (!authvar_range_valid(owner, sizeof(*owner)) ||
	    !authvar_range_valid(signed_data, sizeof(*signed_data)) ||
	    !authvar_range_valid(verified, sizeof(*verified)) ||
	    !authvar_range_valid(trust_anchor, sizeof(*trust_anchor)) ||
	    (uintptr_t)owner % _Alignof(*owner) ||
	    (uintptr_t)signed_data % _Alignof(*signed_data) ||
	    (uintptr_t)verified % _Alignof(*verified) ||
	    (uintptr_t)trust_anchor % _Alignof(*trust_anchor) ||
	    !signed_data->size || signed_data->size > PAYLOAD_MM_MAX_CMS_SIZE ||
	    !trust_anchor->size ||
	    trust_anchor->size > PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_SIZE ||
	    !verified->certificate_count ||
	    verified->certificate_count > PAYLOAD_MM_CRYPTO_MAX_CERTIFICATES)
		return PAYLOAD_MM_VERIFY_INVALID;

	const struct payload_mm_authvar_record_span spans[] = {
		{ owner, sizeof(*owner) }, { signed_data, sizeof(*signed_data) },
		{ verified, sizeof(*verified) }, { trust_anchor, sizeof(*trust_anchor) },
		{ signed_data->data, signed_data->size },
		{ trust_anchor->data, trust_anchor->size },
	};
	if (!authvar_spans_disjoint(spans, ARRAY_SIZE(spans)))
		return PAYLOAD_MM_VERIFY_INVALID;

	const uintptr_t base = (uintptr_t)signed_data->data;

	for (size_t i = 0; i < verified->certificate_count; i++) {
		const struct payload_mm_crypto_span *cert = &verified->certificates[i];
		const uintptr_t start = (uintptr_t)cert->data;

		if (start < base || start - base > signed_data->size ||
		    !cert->size || cert->size > signed_data->size - (start - base) ||
		    cert->size > PAYLOAD_MM_CRYPTO_MAX_CERTIFICATE_SIZE)
			return PAYLOAD_MM_VERIFY_INVALID;
		for (size_t j = 0; j < i; j++)
			if (authvar_ranges_overlap(cert->data, cert->size,
			    verified->certificates[j].data, verified->certificates[j].size))
				return PAYLOAD_MM_VERIFY_INVALID;

		if (cert->data == verified->signer_certificate.data &&
		    cert->size == verified->signer_certificate.size)
			leaf = *cert;
		else
			intermediates[intermediate_count++] = *cert;
	}
	if (!leaf.data)
		return PAYLOAD_MM_VERIFY_INVALID;

	enum payload_mm_verify_status status = payload_mm_crypto_begin(owner);

	if (status != PAYLOAD_MM_VERIFY_OK)
		return status;
	status = payload_mm_authvar_x509_chain_verify_detailed(&leaf, intermediates,
		intermediate_count, trust_anchor);
	return payload_mm_crypto_end(owner, status);
}
