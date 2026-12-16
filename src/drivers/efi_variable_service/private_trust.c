/* SPDX-License-Identifier: GPL-2.0-only */

#include "ass_verify.h"
#include "ass_service.h"

enum ass_verify_status ass_private_trust_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_policy_request *request,
	const struct ass_store_index *index,
	const struct ass_store_entry *certdb, bool existing, bool has_payload,
	struct ass_private_binding *binding)
{
	const uint32_t nv = ASS_ATTR_NON_VOLATILE;
	const uint32_t attributes = (ASS_CERTDB_ATTRIBUTES & ~nv) |
		(request->attributes & nv);
	struct ass_span stored;

	/* An authenticated empty operation on an absent target needs no binding. */
	if (!existing && !has_payload)
		return ASS_VERIFY_OK;
	if (!certdb)
		return ASS_VERIFY_REJECTED;
	if (certdb->attributes != attributes ||
	    !ass_bytes_are(ass_store_timestamp(index, certdb), 16, 0))
		return ASS_VERIFY_MALFORMED;
	const void *data = ass_store_data(index, certdb);

	if (!data)
		return ASS_VERIFY_INVALID;
	enum ass_certdb_result result = ass_certdb_find(data,
		certdb->data_size, request->vendor_guid, request->name,
		request->name_size - sizeof(uint16_t), &stored);
	if (result == ASS_CERTDB_INVALID)
		return ASS_VERIFY_INVALID;
	if (result == ASS_CERTDB_MALFORMED)
		return ASS_VERIFY_MALFORMED;
	if (result != (existing ? ASS_CERTDB_OK :
	    ASS_CERTDB_NOT_FOUND))
		return ASS_VERIFY_REJECTED;
	return existing ? ass_private_binding_match(owner, signer, &stored) :
		ass_private_binding_derive(owner, signer, binding);
}
