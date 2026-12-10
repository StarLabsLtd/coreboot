/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_PRIVATE_TRUST_H
#define BOOT_PAYLOAD_MM_AUTHVAR_PRIVATE_TRUST_H

#include <boot/payload_mm_authvar_authority.h>

struct payload_mm_authvar_private_binding;

enum payload_mm_verify_status payload_mm_authvar_private_trust_verify(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_cms_verified_signer *signer,
	const struct payload_mm_authvar_policy_request *request,
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_store_entry *certdb, bool existing, bool has_payload,
	struct payload_mm_authvar_private_binding *binding);

#endif
