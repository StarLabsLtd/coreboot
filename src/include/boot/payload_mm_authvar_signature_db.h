/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_SIGNATURE_DB_H
#define BOOT_PAYLOAD_MM_AUTHVAR_SIGNATURE_DB_H

#include <payload_mm_cms.h>

enum payload_mm_authvar_signature_db_profile {
	PAYLOAD_MM_AUTHVAR_SIGNATURE_DB = 0,
	PAYLOAD_MM_AUTHVAR_PLATFORM_KEY,
};

/*
 * Validate one immutable protected snapshot against the signature types that
 * EDK2 SecurityPkg/Library/AuthVariableLib/AuthService.c supports. Every X.509
 * entry must contain one exact RSA DER certificate. A native PK is exactly one
 * list containing one X.509 entry.
 */
enum payload_mm_verify_status payload_mm_authvar_signature_db_validate(
	struct payload_mm_crypto_owner *owner, const void *data, size_t size,
	enum payload_mm_authvar_signature_db_profile profile);

typedef enum payload_mm_verify_status payload_mm_authvar_x509_visitor(
	void *context, const struct payload_mm_crypto_span *certificate);

/*
 * Validate the structure of the immutable snapshot, then visit the X.509
 * entries that hold a usable certificate in list order. Return the first
 * visitor status other than REJECTED, without parsing the entries after it,
 * or REJECTED when the entries are exhausted. A null visitor only validates
 * the snapshot, and every certificate must then be usable.
 */
enum payload_mm_verify_status payload_mm_authvar_signature_db_visit_x509(
	struct payload_mm_crypto_owner *owner, const void *data, size_t size,
	enum payload_mm_authvar_signature_db_profile profile,
	payload_mm_authvar_x509_visitor *visit, void *context);

/*
 * Emit only append entries absent from current. Equality is the complete
 * EFI_SIGNATURE_DATA (owner and data), and is considered only between lists
 * with equal type and stride. Inputs and output must be disjoint protected
 * ranges. output_size and output bytes are changed only on success.
 */
enum payload_mm_verify_status payload_mm_authvar_signature_db_filter_append(
	struct payload_mm_crypto_owner *owner,
	const void *current, size_t current_size,
	const void *append, size_t append_size,
	void *output, size_t output_capacity, size_t *output_size);

#endif
