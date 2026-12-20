/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_SIGNATURE_H
#define ASS_SIGNATURE_H

#include "ass_store.h"

/* The data of a signed write: EFI_VARIABLE_AUTHENTICATION_2, then the new contents. */
struct ass_signed {
	const uint8_t *timestamp;
	struct ass_span signature;
	struct ass_span payload;
};

/* Returns false unless the request has the layout UEFI requires */
bool ass_signed_parse(struct ass_signed *request, const void *data, size_t size);
/* Compare two timestamps like memcmp(): below zero if left is older */
int ass_timestamp_compare(const uint8_t *left, const uint8_t *right);

#define ASS_SIGNATURE_LIST_HEADER 28U
/* Each signature starts with the GUID of whoever added it. */
#define ASS_SIGNATURE_OWNER 16U

struct ass_signature_list {
	const uint8_t *bytes;		/* Starts with the GUID of the type */
	uint32_t signature_size;	/* Includes the owner */
	uint32_t count;
	bool x509;
};

static inline const uint8_t *ass_signature(const struct ass_signature_list *list, size_t i)
{
	return list->bytes + ASS_SIGNATURE_LIST_HEADER + i * list->signature_size;
}

/* Split the first signature list from lists; false if it's malformed or of unknown type */
bool ass_signature_list_next(struct ass_span *lists, struct ass_signature_list *list);
/* Check the layout of one or more lists; a platform key must be a single certificate */
bool ass_signature_lists_valid(const void *data, size_t size, bool platform_key);
/* Whether known has every signature in data, whoever is named as their owner */
bool ass_signature_lists_known(const void *data, size_t size, const struct ass_span *known,
			       size_t count);
/* Add the signatures that data does not hold yet. Returns false if they do not fit. */
bool ass_signature_lists_append(uint8_t *data, size_t capacity, size_t *size,
				const struct ass_span *added);

/* keys.c */

/*
 * Work out a key's new value from an update and the stored key, without checking the
 * signature. value holds ASS_MAX_DATA_SIZE bytes, and a size of 0 deletes the key.
 */
uint32_t ass_key_result(const struct ass_var *old, enum ass_known key, uint32_t attributes,
			const struct ass_signed *update, uint8_t *value, struct ass_var *result);
/* Check everything about an update but its signature and its timestamp. */
uint32_t ass_key_check(enum ass_known key, uint32_t attributes, const void *data, size_t size,
		       struct ass_signed *update);

#endif
