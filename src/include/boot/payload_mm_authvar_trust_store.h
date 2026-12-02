/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_TRUST_STORE_H
#define BOOT_PAYLOAD_MM_AUTHVAR_TRUST_STORE_H

#include <boot/payload_mm_authvar_route.h>
#include <payload_mm_cms.h>

enum payload_mm_verify_status payload_mm_authvar_trust_store_verify(
	struct payload_mm_crypto_owner *owner, const struct payload_mm_crypto_span *signed_data,
	const struct payload_mm_cms_verified_signer *signer,
	const struct payload_mm_authvar_store_index *index,
	enum payload_mm_authvar_target target);

#endif
