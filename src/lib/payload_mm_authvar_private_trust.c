/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/payload_mm_authvar_private_trust.h>

#include "payload_mm_authvar_private_binding.h"
#include "payload_mm_authvar_ranges.h"

enum payload_mm_verify_status payload_mm_authvar_private_trust_verify(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_cms_verified_signer *signer,
	const struct payload_mm_authvar_policy_request *request,
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_store_entry *certdb, bool existing, bool has_payload,
	struct payload_mm_authvar_private_binding *binding)
{
	const uint32_t nv = PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE;
	const uint32_t attributes = (AUTHVAR_CERTDB_ATTRIBUTES & ~nv) |
		(request->attributes & nv);
	struct payload_mm_authvar_certdb_binding stored;

	/* An authenticated empty operation on an absent target needs no binding. */
	if (!existing && !has_payload)
		return PAYLOAD_MM_VERIFY_OK;
	if (!certdb)
		return PAYLOAD_MM_VERIFY_REJECTED;
	if (certdb->attributes != attributes ||
	    !authvar_bytes_are(index->store + certdb->record_offset + 16, 16, 0))
		return PAYLOAD_MM_VERIFY_MALFORMED;
	const void *data = payload_mm_authvar_store_data(index, certdb);

	if (!data)
		return PAYLOAD_MM_VERIFY_INVALID;
	enum payload_mm_authvar_certdb_result result = payload_mm_authvar_certdb_find(data,
		certdb->data_size, request->vendor_guid, request->name,
		request->name_size - sizeof(uint16_t), &stored);
	if (result == PAYLOAD_MM_AUTHVAR_CERTDB_INVALID)
		return PAYLOAD_MM_VERIFY_INVALID;
	if (result == PAYLOAD_MM_AUTHVAR_CERTDB_MALFORMED)
		return PAYLOAD_MM_VERIFY_MALFORMED;
	if (result != (existing ? PAYLOAD_MM_AUTHVAR_CERTDB_OK :
	    PAYLOAD_MM_AUTHVAR_CERTDB_NOT_FOUND))
		return PAYLOAD_MM_VERIFY_REJECTED;
	return existing ? payload_mm_authvar_private_binding_match(owner, signer, &stored) :
		payload_mm_authvar_private_binding_derive(owner, signer, binding);
}
