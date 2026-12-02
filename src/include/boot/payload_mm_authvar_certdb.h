/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef BOOT_PAYLOAD_MM_AUTHVAR_CERTDB_H
#define BOOT_PAYLOAD_MM_AUTHVAR_CERTDB_H

#include <commonlib/authvar_service.h>
#include <stddef.h>
#include <stdint.h>

#define AUTHVAR_CERTDB_ATTRIBUTES (PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE | \
	PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS | PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS | \
	PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED)

extern const uint8_t authvar_certdb_guid[16];
extern const uint16_t authvar_certdb_name[sizeof(u"certdb") / sizeof(uint16_t)];
extern const uint16_t authvar_certdbv_name[sizeof(u"certdbv") / sizeof(uint16_t)];

enum payload_mm_authvar_certdb_result {
	PAYLOAD_MM_AUTHVAR_CERTDB_OK = 0,
	PAYLOAD_MM_AUTHVAR_CERTDB_INVALID,
	PAYLOAD_MM_AUTHVAR_CERTDB_MALFORMED,
	PAYLOAD_MM_AUTHVAR_CERTDB_NOT_FOUND,
	PAYLOAD_MM_AUTHVAR_CERTDB_EXISTS,
	PAYLOAD_MM_AUTHVAR_CERTDB_NO_SPACE,
};

enum payload_mm_authvar_certdb_operation {
	PAYLOAD_MM_AUTHVAR_CERTDB_ADD = 0,
	PAYLOAD_MM_AUTHVAR_CERTDB_REMOVE,
};

struct payload_mm_authvar_certdb_binding {
	const uint8_t *data;
	size_t size;
};

struct payload_mm_authvar_store_index;

/* Rebuild a validated certdb, retaining only bindings with live time-auth variables. */
enum payload_mm_authvar_certdb_result payload_mm_authvar_certdb_prune(
	const struct payload_mm_authvar_store_index *index, const void *source,
	size_t source_size, void *output, size_t output_capacity, size_t *output_size);

/*
 * Find the signer binding for a variable in a certdb in the format of EDK2
 * SecurityPkg/Library/AuthVariableLib/AuthService.c. name is UTF-16LE without
 * the trailing NUL. Nothing is written on failure.
 */
enum payload_mm_authvar_certdb_result payload_mm_authvar_certdb_find(
	const void *source, size_t source_size, const uint8_t vendor_guid[16],
	const void *name, size_t name_size,
	struct payload_mm_authvar_certdb_binding *binding);

/* Build a certdb with one binding added or removed. Nothing is written on failure. */
enum payload_mm_authvar_certdb_result payload_mm_authvar_certdb_compose(
	const void *source, size_t source_size,
	enum payload_mm_authvar_certdb_operation operation,
	const uint8_t vendor_guid[16], const void *name, size_t name_size,
	const void *binding, size_t binding_size,
	void *output, size_t output_capacity, size_t *output_size);

#endif
