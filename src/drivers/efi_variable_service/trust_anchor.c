/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/helpers.h>

#include "ass_cms.h"
#include "ass_verify.h"
#include "ass_crypto.h"

enum ass_verify_status ass_trust_anchor_verify(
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
