/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef ASS_STORE_H
#define ASS_STORE_H

#include <commonlib/helpers.h>
#include <commonlib/region.h>
#include <limits.h>
#include <types.h>
#include <Uefi/UefiBaseType.h>
#include <Uefi/UefiMultiPhase.h>
#include <Guid/ImageAuthentication.h>
#include <Guid/VariableFormat.h>
#include <Guid/WinCertificate.h>

/*
 * The words this driver uses:
 *
 * record     One variable in a store: header, name and data.
 * store      Headers, then records. One is in flash, and SMRAM or RAM holds a copy of it.
 *            Another holds the volatile variables and is only in SMRAM.
 * bank       One of the two halves of SMMSTORE, each with room for a whole store.
 */

/* EFI_STATUS values as the mailbox returns them: 32 bits, bit 31 marks an error. */
#define ASS_STATUS_ERROR_BIT (1U << 31)
#define ASS_STATUS_SUCCESS 0U
#define ASS_STATUS_INVALID_PARAMETER (ASS_STATUS_ERROR_BIT | 2U)
#define ASS_STATUS_UNSUPPORTED (ASS_STATUS_ERROR_BIT | 3U)
#define ASS_STATUS_BUFFER_TOO_SMALL (ASS_STATUS_ERROR_BIT | 5U)
#define ASS_STATUS_DEVICE_ERROR (ASS_STATUS_ERROR_BIT | 7U)
#define ASS_STATUS_WRITE_PROTECTED (ASS_STATUS_ERROR_BIT | 8U)
#define ASS_STATUS_OUT_OF_RESOURCES (ASS_STATUS_ERROR_BIT | 9U)
#define ASS_STATUS_NOT_FOUND (ASS_STATUS_ERROR_BIT | 14U)
#define ASS_STATUS_ACCESS_DENIED (ASS_STATUS_ERROR_BIT | 15U)
#define ASS_STATUS_ALREADY_STARTED (ASS_STATUS_ERROR_BIT | 20U)
#define ASS_STATUS_SECURITY_VIOLATION (ASS_STATUS_ERROR_BIT | 26U)
#define ASS_STATUS_COMPROMISED_DATA (ASS_STATUS_ERROR_BIT | 33U)

/* The attributes a variable may be stored with. */
#define ASS_ATTR_SUPPORTED \
	(EFI_VARIABLE_NON_VOLATILE | \
	 EFI_VARIABLE_BOOTSERVICE_ACCESS | \
	 EFI_VARIABLE_RUNTIME_ACCESS | \
	 EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS | \
	 EFI_VARIABLE_APPEND_WRITE)

static inline bool ass_range_valid(const void *data, size_t size)
{
	return size == 0U ||
		(data && (uintptr_t)data <= UINTPTR_MAX - size);
}

static inline bool ass_bytes_are(const uint8_t *bytes, size_t size, uint8_t value)
{
	while (size--)
		if (*bytes++ != value)
			return false;
	return true;
}

/* The empty name is valid too, as GET and enumeration can send it */
static inline bool ass_name_valid(const void *name, size_t size)
{
	const uint8_t *bytes = name;

	if (!ass_range_valid(name, size) || size < 2 || size > UINT32_MAX ||
	    (size & 1) || bytes[size - 2] || bytes[size - 1])
		return false;
	for (size_t i = 0; i < size - 2; i += 2)
		if (!bytes[i] && !bytes[i + 1])
			return false;
	return true;
}

struct ass_span {
	const uint8_t *data;
	size_t size;
};

/* A store in RAM. The bytes are laid out as in flash, headers included. */
struct ass_store {
	uint8_t *bytes;
	size_t size;
	/* Where the next record goes. */
	size_t used;
	/* False if an interrupted write left anything that only a rewrite removes. */
	bool clean;
};

/* Points into the store, so it is only valid until the store changes */
struct ass_var {
	const uint8_t *guid;
	const void *name;
	const void *data;
	const uint8_t *timestamp;
	/* In bytes, and includes the terminator. */
	uint32_t name_size;
	uint32_t data_size;
	uint32_t attributes;
	/* Where the record starts in its store. */
	size_t offset;
};

/* Start with an offset of 0. Returns false after the last variable. */
bool ass_store_next(const struct ass_store *store, size_t *offset, struct ass_var *var);

void ass_store_init(struct ass_store *store, void *bytes, size_t size);
enum cb_err ass_store_load(struct ass_store *store, const struct region_device *bank);
bool ass_store_find(const struct ass_store *store, const void *guid, const void *name,
		    size_t name_size, struct ass_var *var);
/* Compare the variables of a vendor, or all of them if guid is NULL. */
bool ass_store_differs(const struct ass_store *a, const struct ass_store *b, const void *guid);
bool ass_store_fits(const struct ass_store *store, const struct ass_var *var);
/* Returns false if there is no room left. */
bool ass_store_add(struct ass_store *store, const struct ass_var *var);
void ass_store_remove(struct ass_store *store, const struct ass_var *var);
/* Copy every variable but omit, which may be NULL, without the deleted records */
void ass_store_compact(struct ass_store *to, const struct ass_store *from,
		       const struct ass_var *omit);

/* Largest variable value the service reads or writes */
#define ASS_MAX_DATA_SIZE (64U * KiB)

/*
 * The variables that the service treats by name. ASS_PK to ASS_DBT are the signed ones.
 * ASS_SETUP_MODE to ASS_CUSTOM_MODE are never stored; the service works out their values.
 */
#define ASS_POLICY_VARIABLE_NAME u"LockedNames"

enum ass_known {
	ASS_PK,
	ASS_KEK,
	ASS_DB,
	ASS_DBX,
	ASS_DBT,
	ASS_SETUP_MODE,
	ASS_SIGNATURE_SUPPORT,
	ASS_SECURE_BOOT,
	ASS_VENDOR_KEYS,
	ASS_CUSTOM_MODE,
	ASS_SECURE_BOOT_ENABLE,
	ASS_CUSTOM_KEYS,
	ASS_MOR,
	ASS_MOR_LOCK,
	ASS_LOCKED_NAMES,
	ASS_UNKNOWN,
};

struct ass_known_name {
	EFI_GUID guid;
	const uint16_t *name;
	uint32_t name_size;
};

extern const struct ass_known_name ass_known_names[ASS_UNKNOWN];

/* Match name to pattern, where '#' is a hex digit; UEFI names use upper case only */
bool ass_name_matches(const uint16_t *pattern, const uint16_t *name, bool lower_case);
enum ass_known ass_identify(const void *guid, const void *name, size_t name_size);
bool ass_store_find_known(const struct ass_store *store, enum ass_known known,
			  struct ass_var *var);

static inline bool ass_is_key(enum ass_known known)
{
	return known <= ASS_DBT;
}

static inline bool ass_is_derived(enum ass_known known)
{
	return known >= ASS_SETUP_MODE && known <= ASS_CUSTOM_MODE;
}

/* The attributes of every signed variable. */
#define ASS_KEY_ATTRIBUTES (VARIABLE_ATTRIBUTE_NV_BS_RT | \
	EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS)

#endif
