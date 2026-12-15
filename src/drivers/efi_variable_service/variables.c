/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <console/console.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <mbedtls/constant_time.h>
#include <Uefi/UefiBaseType.h>
#include <Guid/GlobalVariable.h>
#include <Guid/HardwareErrorVariable.h>
#include <Guid/MemoryOverwriteControl.h>
#include <IndustryStandard/MemoryOverwriteRequestControlLock.h>
#include <string.h>

#include "ass_owner.h"
#include "ass_store.h"
#include "ass_service.h"
#include "ass_capsule.h"
#include "wire.h"

static bool terminated_name(const void *name, size_t size)
{
	return ass_name_valid(name, size) && read_le16(name);
}

enum variable_format {
	VAR_BYTES,
	VAR_ASCII,
	VAR_ARRAY,
	VAR_KEY_OPTION,
	VAR_PATH,
	VAR_LOAD_OPTION,
	VAR_READ_ONLY,
	VAR_DEFAULT,	/* Writable by firmware, read-only in VarCheck */
};

static const EFI_GUID global_variable_guid = EFI_GLOBAL_VARIABLE;

/* The standard global-variable formats. */
static const struct {
	const uint16_t *name;
	uint8_t attributes, min_size, max_size;
	enum variable_format format;
} global_variables[] = {
	{ u"LangCodes", ASS_ATTR_BS_RT, 1, 0, VAR_ASCII },
	{ u"Lang", ASS_ATTR_NV_BS_RT, 1, 0, VAR_ASCII },
	{ u"Timeout", ASS_ATTR_NV_BS_RT, 2, 2, VAR_BYTES },
	{ u"PlatformLangCodes", ASS_ATTR_BS_RT, 1, 0, VAR_ASCII },
	{ u"PlatformLang", ASS_ATTR_NV_BS_RT, 1, 0, VAR_ASCII },
	{ u"ConIn", ASS_ATTR_NV_BS_RT, 4, 0, VAR_PATH },
	{ u"ConOut", ASS_ATTR_NV_BS_RT, 4, 0, VAR_PATH },
	{ u"ErrOut", ASS_ATTR_NV_BS_RT, 4, 0, VAR_PATH },
	{ u"ConInDev", ASS_ATTR_BS_RT, 4, 0, VAR_PATH },
	{ u"ConOutDev", ASS_ATTR_BS_RT, 4, 0, VAR_PATH },
	{ u"ErrOutDev", ASS_ATTR_BS_RT, 4, 0, VAR_PATH },
	{ u"BootOrder", ASS_ATTR_NV_BS_RT, 2, 0, VAR_ARRAY },
	{ u"BootNext", ASS_ATTR_NV_BS_RT, 2, 2, VAR_BYTES },
	{ u"BootCurrent", ASS_ATTR_BS_RT, 2, 2, VAR_BYTES },
	{ u"BootOptionSupport", ASS_ATTR_BS_RT, 4, 4, VAR_BYTES },
	{ u"DriverOrder", ASS_ATTR_NV_BS_RT, 2, 0, VAR_ARRAY },
	{ u"SysPrepOrder", ASS_ATTR_NV_BS_RT, 2, 0, VAR_ARRAY },
	{ u"HwErrRecSupport", ASS_ATTR_NV_BS_RT, 2, 2, VAR_BYTES },
	{ u"OsIndicationsSupported", ASS_ATTR_BS_RT, 8, 8, VAR_BYTES },
	{ u"OsIndications", ASS_ATTR_NV_BS_RT, 8, 8, VAR_BYTES },
	{ u"Boot####", ASS_ATTR_NV_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"Driver####", ASS_ATTR_NV_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"SysPrep####", ASS_ATTR_NV_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"PlatformRecovery####", ASS_ATTR_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"Key####", ASS_ATTR_NV_BS_RT, 10, 22, VAR_KEY_OPTION },
	{ u"SetupMode", ASS_ATTR_BS_RT, 1, 1, VAR_READ_ONLY },
	{ u"SecureBoot", ASS_ATTR_BS_RT, 1, 1, VAR_READ_ONLY },
	{ u"VendorKeys", ASS_ATTR_BS_RT, 1, 1, VAR_READ_ONLY },
	{ u"SignatureSupport", ASS_ATTR_BS_RT, 16, 0, VAR_READ_ONLY },
	{ u"PKDefault", ASS_ATTR_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"KEKDefault", ASS_ATTR_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"dbDefault", ASS_ATTR_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"dbxDefault", ASS_ATTR_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"dbtDefault", ASS_ATTR_BS_RT, 1, 0, VAR_DEFAULT },
};

static bool matches_variable(const uint16_t *pattern, const uint16_t *name)
{
	for (; *pattern; pattern++, name++) {
		if (*pattern == '#') {
			if (!(*name >= '0' && *name <= '9') &&
			    !(*name >= 'A' && *name <= 'F'))
				return false;
		} else if (*pattern != *name) {
			return false;
		}
	}
	return !*name;
}

static bool is_hw_err_rec_support(const void *guid, const uint16_t *name)
{
	return !memcmp(guid, &global_variable_guid, sizeof(global_variable_guid)) &&
		matches_variable(u"HwErrRecSupport", name);
}

static bool valid_device_path(const uint8_t *data, size_t size)
{
	while (size >= 4) {
		const size_t length = read_le16(data + 2);

		if (length < 4 || length > size)
			return false;
		if (data[0] == 0x7f && data[1] == 0xff)
			return length == 4;
		/* A media file-path node must end with a UTF-16 NUL. */
		if (data[0] == 4 && data[1] == 4 &&
		    (length < 6 || length % 2 || read_le16(data + length - 2)))
			return false;
		data += length;
		size -= length;
	}
	return false;
}

static bool valid_load_option(const uint8_t *data, size_t size)
{
	const size_t path_size = read_le16(data + 4);

	for (size_t offset = 6; size - offset >= 2; offset += 2)
		if (!read_le16(data + offset))
			return path_size <= size - offset - 2 &&
				valid_device_path(data + offset + 2, path_size);
	return false;
}

static uint64_t check_uefi_variable(const struct ass_owner *owner, const struct ass_policy *policy,
	const void *guid, const uint16_t *name, size_t name_size, uint32_t attributes,
	const uint8_t *data, size_t size)
{
	static const EFI_GUID hardware_error = EFI_HARDWARE_ERROR_VARIABLE;
	const bool append = attributes & ASS_ATTR_APPEND_WRITE;
	const bool deletion = !attributes || (!size && !append);
	const uint64_t invalid = ASS_STATUS_INVALID_PARAMETER;
	const uint32_t authenticated_database = ASS_ATTR_NON_VOLATILE |
		ASS_ATTR_BOOTSERVICE_ACCESS |
		ASS_ATTR_RUNTIME_ACCESS |
		ASS_ATTR_TIME_AUTHENTICATED;
	bool valid;

	/* ASS does not support hardware error records. */
	if (attributes & ASS_ATTR_HARDWARE_ERROR)
		return invalid;
	if (!memcmp(guid, &hardware_error, sizeof(hardware_error)))
		return deletion ? 0 : invalid;
	if (is_hw_err_rec_support(guid, name) && !deletion &&
	    (append || size != sizeof(uint16_t) || read_le16(data)))
		return invalid;
	attributes &= ~ASS_ATTR_APPEND_WRITE;
	if (ass_route_key_target(guid, name, name_size) !=
	    ASS_TARGET_PRIVATE)
		return deletion || attributes == authenticated_database ? 0 : invalid;
	if (!memcmp(guid, ass_image_guid, sizeof(EFI_GUID)))
		goto registered;
	if (memcmp(guid, &global_variable_guid, sizeof(EFI_GUID)))
		return 0;
	for (size_t i = 0; i < ARRAY_SIZE(global_variables); i++) {
		const typeof(*global_variables) *rule = &global_variables[i];

		if (!matches_variable(rule->name, name))
			continue;
		if (rule->format == VAR_READ_ONLY)
			return ASS_STATUS_WRITE_PROTECTED;
		if (deletion)
			return 0;
		if (attributes != rule->attributes)
			return invalid;
		if (!size && append)
			return 0;
		if (size < rule->min_size || (rule->max_size && size > rule->max_size))
			return invalid;
		/* A nonempty fragment already fills a fixed-size variable. */
		if (append && rule->min_size == rule->max_size) {
			const struct ass_store_index *index = attributes & ASS_ATTR_NON_VOLATILE ?
				&owner->index : &owner->volatile_index;

			if (ass_store_find(index, guid, name, name_size))
				return invalid;
		}
		switch (rule->format) {
		case VAR_ASCII:
			valid = strnlen((const char *)data, size) < size;
			break;
		case VAR_ARRAY:
			valid = size % rule->min_size == 0;
			break;
		case VAR_KEY_OPTION:
			valid = (size - rule->min_size) % 4 == 0;
			break;
		case VAR_PATH:
			valid = valid_device_path(data, size);
			break;
		case VAR_LOAD_OPTION:
			valid = valid_load_option(data, size);
			break;
		case VAR_BYTES:
		case VAR_DEFAULT:
			return 0;
		default:
			return invalid;
		}
		return valid ? 0 : invalid;
	}

registered:
	return deletion || ass_policy_find(policy, name, name_size, guid) ?
		0 : invalid;
}

static const char *language_string(const struct ass_store_index *index,
	const uint16_t *name, size_t name_size)
{
	const void *guid = &global_variable_guid;
	const struct ass_store_entry *entry =
		ass_store_find(index, guid, name, name_size);
	const char *data = ass_store_data(index, entry);

	return entry && data && entry->data_size &&
		strnlen(data, entry->data_size) < entry->data_size ? data : NULL;
}

static uint64_t set_language(struct ass_owner *owner, const struct ass_policy *policy,
	bool iso, const char *data, size_t size, uint32_t attributes)
{
	const struct ass_store_index *lists = &owner->volatile_index;
	const char *codes = language_string(lists, u"LangCodes", sizeof(u"LangCodes"));
	const char *tags =
		language_string(lists, u"PlatformLangCodes", sizeof(u"PlatformLangCodes"));
	const uint16_t *name = iso ? u"Lang" : u"PlatformLang";
	size_t length = iso ? MIN(strlen(data), 3) : strcspn(data, ";");
	size_t best = 0, peer_length = 0;
	const char *peer = NULL;

	/* ISO 639 triples and RFC 4646 tags have matching positions. Prefer the
	 * longest matching RFC prefix ending before a subtag (or the full input).
	 */
	while (codes && tags && *tags && strnlen(codes, 3) == 3) {
		size_t n = strcspn(tags, ";");
		const char *candidate = iso ? codes : tags;
		size_t match = 0;

		while (match < MIN(length, iso ? 3 : n) && candidate[match] == data[match])
			match++;
		if (iso && match < length)
			match = 0;
		while (match && match < length && data[match] != '-')
			match--;
		if (n && match > best) {
			best = match;
			peer = iso ? tags : codes;
			peer_length = iso ? n : 3;
			if (best == length)
				break;
		}
		if (n)
			codes += 3;
		tags += n;
		if (*tags)
			tags++;
	}
	if (peer) {
		const uint16_t *peer_name = iso ? u"PlatformLang" : u"Lang";
		uint64_t status = ass_policy_check(policy, owner, peer_name,
			&global_variable_guid, ASS_ATTR_NV_BS_RT, peer_length + 1);
		if (status)
			return status;
		return ass_owner_set_languages(owner, &global_variable_guid,
			iso, data, size, attributes, peer, peer_length);
	}
	return ass_owner_set(owner, name, &global_variable_guid, attributes, size,
		data, false);
}

static uint32_t language_pair_hash(const struct ass_store_index *index)
{
	const uint16_t *names[] = { u"Lang", u"PlatformLang" };
	const size_t sizes[] = { sizeof(u"Lang"), sizeof(u"PlatformLang") };
	uint32_t hash = 5381;

	for (size_t i = 0; i < ARRAY_SIZE(names); i++) {
		const char *value = language_string(index, names[i], sizes[i]);

		hash = hash * 33 + !!value;
		while (value && *value)
			hash = hash * 33 + (uint8_t)*value++;
	}
	return hash;
}

static uint64_t set_language_codes(struct ass_owner *owner,
	const struct ass_policy *policy, const uint16_t *name, const void *data,
	size_t size)
{
	/* Keep the previous RAM bank until the dependent writes succeed. Under
	 * SMM serialization, only language matching and policy reads see the candidate.
	 */
	const struct ass_store_index previous = owner->volatile_index;
	const uint8_t previous_bank = owner->volatile_active;
	uint64_t status = ass_owner_set(owner, name, &global_variable_guid,
		ASS_ATTR_BS_RT, size, data, false);
	if (status)
		return status;
	const uint32_t previous_pair = language_pair_hash(&owner->index);
	const char *saved =
		language_string(&owner->index, u"PlatformLang", sizeof(u"PlatformLang"));
	const bool iso = !saved;

	if (iso)
		saved = language_string(&owner->index, u"Lang", sizeof(u"Lang"));
	if (!saved)
		return 0;
	const size_t saved_size = strlen(saved) + 1;

	status = ass_policy_check(policy, owner, iso ? u"Lang" : u"PlatformLang",
		&global_variable_guid, ASS_ATTR_NV_BS_RT, saved_size);
	if (!status)
		status = set_language(owner, policy, iso, saved, saved_size,
			ASS_ATTR_NV_BS_RT);
	/* A write that reported failure may be durable: keep the list that matches. */
	if (status && (owner->failed || language_pair_hash(&owner->index) == previous_pair)) {
		owner->volatile_index = previous;
		owner->volatile_active = previous_bank;
	}
	return status;
}

static const EFI_GUID mor_guid = MEMORY_ONLY_RESET_CONTROL_GUID;
static const EFI_GUID mor_lock_guid = MEMORY_OVERWRITE_REQUEST_CONTROL_LOCK_GUID;
static const uint16_t mor_name[] = u"MemoryOverwriteRequestControl";
static const uint16_t mor_lock_name[] = u"MemoryOverwriteRequestControlLock";

enum { MOR_UNLOCKED, MOR_LOCKED, MOR_LOCKED_WITH_KEY };

static uint64_t write_mor_lock(struct ass_owner *owner, uint8_t value)
{
	return ass_owner_set(owner, mor_lock_name, &mor_lock_guid, ASS_ATTR_NV_BS_RT,
		sizeof(value), &value, false);
}

/* Lock the memory overwrite request only if firmware provided it this boot. */
static uint64_t seal_mor(struct ass_owner *owner)
{
	size_t size = 0;

	if (owner->mor_sealed)
		return 0;
	uint64_t status = ass_owner_get(owner, mor_name, &mor_guid, NULL, &size, NULL);
	if (status == ASS_STATUS_NOT_FOUND) {
		owner->mor_absent = true;
		status = ass_owner_set(owner, mor_lock_name, &mor_lock_guid, 0, 0,
			NULL, false);
		if (status == ASS_STATUS_NOT_FOUND)
			status = 0;
	} else if (status == ASS_STATUS_BUFFER_TOO_SMALL) {
		status = write_mor_lock(owner, owner->mor_lock);
	}
	if (!status)
		owner->mor_sealed = true;
	return status;
}

static uint64_t set_mor_lock(struct ass_owner *owner, uint32_t attributes,
	const uint8_t *data, size_t size)
{
	uint8_t value;

	if (owner->mor_absent || !attributes || !size)
		return ASS_STATUS_WRITE_PROTECTED;
	if (attributes != 7 || (size != 1 && size != sizeof(owner->mor_key)))
		return ASS_STATUS_INVALID_PARAMETER;
	if (owner->mor_lock != MOR_UNLOCKED) {
		if (owner->mor_lock != MOR_LOCKED_WITH_KEY || size != sizeof(owner->mor_key))
			return ASS_STATUS_ACCESS_DENIED;
		if (mbedtls_ct_memcmp(owner->mor_key, data, sizeof(owner->mor_key))) {
			/* A wrong key consumes the one unlock attempt, even on an I/O error. */
			memset(owner->mor_key, 0, sizeof(owner->mor_key));
			owner->mor_lock = MOR_LOCKED;
			write_mor_lock(owner, MOR_LOCKED);
			return ASS_STATUS_ACCESS_DENIED;
		}
		value = MOR_UNLOCKED;
	} else {
		if (size == 1 && *data > MOR_LOCKED)
			return ASS_STATUS_INVALID_PARAMETER;
		value = size == 1 ? *data : MOR_LOCKED_WITH_KEY;
	}
	uint64_t status = write_mor_lock(owner, value);
	if (status && !owner->failed) {
		/* A write that reported failure may be durable, so follow the re-read. */
		uint8_t stored = 0;
		size_t stored_size = sizeof(stored);

		if (!ass_owner_get(owner, mor_lock_name, &mor_lock_guid, NULL,
		    &stored_size, &stored) && stored_size == sizeof(stored) && stored == value)
			status = 0;
	}
	if (!status) {
		owner->mor_lock = value;
		if (value == MOR_LOCKED_WITH_KEY)
			memcpy(owner->mor_key, data, sizeof(owner->mor_key));
		else
			memset(owner->mor_key, 0, sizeof(owner->mor_key));
	}
	return status;
}

static const uint16_t error_flag_name[] = u"VarErrorFlag";
static const EFI_GUID error_flag_guid = {
	0x04b37fe8, 0xf6ae, 0x480b, { 0xbd, 0xd5, 0x37, 0xd9, 0x8c, 0x5e, 0x89, 0xaa },
};

static void update_error_flag(struct ass_owner *owner)
{
	const uint64_t status = ass_owner_update_flag(owner, error_flag_name,
		&error_flag_guid, owner->store_full ? 0xef : 0xff);

	if (status)
		printk(BIOS_ERR, "ASS: VarErrorFlag update failed: 0x%x\n",
			ass_wire_status(status));
}

static uint64_t ready_to_boot(struct ass_owner *owner)
{
	const uint64_t mor = seal_mor(owner);

	if (mor)
		printk(BIOS_ERR, "ASS: MOR lock failed at ReadyToBoot: 0x%x\n",
			ass_wire_status(mor));
	/* Physical presence ends even if the MOR lock failed. */
	const uint64_t status = ass_owner_ready(owner);

	if (CONFIG(SECURITY_FAIL_CLOSED))
		return mor ? mor : status;
	if (status)
		printk(BIOS_ERR, "ASS: reclaim for the OS failed: 0x%x\n",
		       ass_wire_status(status));
	return 0;
}

static uint64_t set_variable(struct ass_owner *owner,
	const struct ass_policy *policy, const void *guid, const uint16_t *name,
	size_t name_size, uint32_t attributes, const void *data, size_t size)
{
	const uint32_t boot_runtime = ASS_ATTR_BOOTSERVICE_ACCESS |
		ASS_ATTR_RUNTIME_ACCESS;

	if (!memcmp(guid, &error_flag_guid, sizeof(EFI_GUID)) &&
	    matches_variable(error_flag_name, name))
		return ASS_STATUS_WRITE_PROTECTED;
	/* SecureBoot is derived from the keys and SecureBootEnable, so accept a
	 * write of it before ReadyToBoot without storing it, unless the store failed.
	 */
	if (!owner->failed && !owner->ready && !owner->runtime &&
	    attributes == boot_runtime && size == 1 &&
	    !memcmp(guid, &global_variable_guid, sizeof(EFI_GUID)) &&
	    matches_variable(u"SecureBoot", name))
		return ASS_STATUS_SUCCESS;
	size_t payload_size = size;

	uint64_t status = check_uefi_variable(owner, policy, guid, name, name_size, attributes,
		data, size);
	if (status)
		return status;
	if (attributes & ASS_ATTR_TIME_AUTHENTICATED) {
		struct ass_auth2_view auth;

		if (ass_auth2_parse(data, size, &auth) !=
		    ASS_FORMAT_OK)
			return ASS_STATUS_SECURITY_VIOLATION;
		payload_size = auth.payload.size;
	}
	status = ass_policy_check(policy, owner, name, guid,
		attributes, payload_size);
	if (status != ASS_STATUS_SUCCESS)
		return status;
	if (!memcmp(guid, &mor_lock_guid, sizeof(mor_lock_guid)) &&
	    matches_variable(mor_lock_name, name))
		return set_mor_lock(owner, attributes, data, size);
	if (!memcmp(guid, &mor_guid, sizeof(mor_guid)) &&
	    matches_variable(mor_name, name)) {
		if (owner->mor_absent)
			return ASS_STATUS_WRITE_PROTECTED;
		if (attributes != 7 || size != 1)
			return ASS_STATUS_INVALID_PARAMETER;
		if (owner->mor_lock != MOR_UNLOCKED)
			return ASS_STATUS_ACCESS_DENIED;
	}
	if (size && attributes && !memcmp(guid, &global_variable_guid, sizeof(EFI_GUID))) {
		const bool iso = matches_variable(u"Lang", name);

		if (iso || matches_variable(u"PlatformLang", name))
			return set_language(owner, policy, iso, data, size, attributes);
		if (attributes == boot_runtime && (matches_variable(u"LangCodes", name) ||
		    matches_variable(u"PlatformLangCodes", name)))
			return set_language_codes(owner, policy, name, data, size);
	}
	/* Until ReadyToBoot, firmware Setup stands in for a present user, as in EDK2. */
	return ass_owner_set(owner, name, guid, attributes, size, data,
		!owner->ready && !owner->runtime);
}

static uint64_t record_write_result(struct ass_owner *owner, uint32_t attributes,
	uint64_t status)
{
	if (status == ASS_STATUS_OUT_OF_RESOURCES &&
	    (attributes & ASS_ATTR_NON_VOLATILE)) {
		owner->store_full = true;
		if (owner->end_of_dxe && !owner->failed)
			update_error_flag(owner);
	}
	return status;
}

static uint64_t write_variable(struct ass_owner *owner, const struct ass_policy *policy,
	const void *guid, const uint16_t *name, size_t name_size, uint32_t attributes,
	const void *data, size_t size)
{
	return record_write_result(owner, attributes,
		set_variable(owner, policy, guid, name, name_size, attributes, data, size));
}

enum cb_err ass_option(struct ass_owner *owner, const struct ass_policy *policy,
	const char *name, uint32_t *value, bool write)
{
	/* Keep the name limit of the former 256-byte private option message. */
	uint16_t wide[108];
	const size_t length = strnlen(name, ARRAY_SIZE(wide));

	if (!length || length == ARRAY_SIZE(wide))
		return write ? CB_ERR_ARG : CB_ERR_NOT_IMPLEMENTED;
	for (size_t i = 0; i <= length; i++)
		wide[i] = (uint8_t)name[i];

	uint32_t attributes, data;
	size_t size = sizeof(data);
	const uint64_t status = ass_owner_get_firmware(owner, wide, &efi_coreboot_nv_data_guid,
		&attributes, &size, &data);

	if (write) {
		const uint32_t boot_attributes = ASS_ATTR_NON_VOLATILE |
			ASS_ATTR_BOOTSERVICE_ACCESS;
		const uint32_t runtime_attributes = boot_attributes |
			ASS_ATTR_RUNTIME_ACCESS;

		if (status == ASS_STATUS_NOT_FOUND)
			attributes = runtime_attributes;
		else if ((status && status != ASS_STATUS_BUFFER_TOO_SMALL) ||
			 (attributes != boot_attributes && attributes != runtime_attributes))
			return CB_EFI_ACCESS_ERROR;
		if (ass_policy_check(policy, owner, wide, &efi_coreboot_nv_data_guid,
		    attributes, sizeof(*value)))
			return CB_EFI_ACCESS_ERROR;
		return record_write_result(owner, attributes,
			ass_owner_set_option(owner, wide, attributes, *value)) ?
			CB_EFI_ACCESS_ERROR : CB_SUCCESS;
	}

	if (status == ASS_STATUS_NOT_FOUND)
		return CB_EFI_OPTION_NOT_FOUND;
	if (status && status != ASS_STATUS_BUFFER_TOO_SMALL)
		return CB_EFI_ACCESS_ERROR;
	if (!(attributes & ASS_ATTR_NON_VOLATILE))
		return CB_ERR_NOT_IMPLEMENTED;
	if (status)
		return CB_EFI_BUFFER_TOO_SMALL;
	if (size != sizeof(data))
		return CB_EFI_ACCESS_ERROR;
	*value = data;
	return CB_SUCCESS;
}

static uint64_t access_variable(struct ass_owner *owner,
	const struct ass_policy *policy,
	void *data, size_t size, bool write)
{
	struct smm_variable_access32 *access = data;
	uint32_t attributes = 0;
	size_t name_size, data_size;

	if (size < sizeof(*access))
		return ASS_STATUS_INVALID_PARAMETER;
	size -= sizeof(*access);
	name_size = access->name_size;
	data_size = access->data_size;
	void *name = (uint8_t *)access + sizeof(*access);
	if (name_size > size || data_size > size - name_size ||
	    !terminated_name(name, name_size))
		return ASS_STATUS_INVALID_PARAMETER;

	void *value = (uint8_t *)name + name_size;
	if (write)
		return write_variable(owner, policy, &access->guid, name, name_size,
			access->attributes, value, data_size);
	const bool hw_err_rec_support = is_hw_err_rec_support(&access->guid, name);
	if (hw_err_rec_support)
		data_size = 0;
	uint64_t status = ass_owner_get(owner, name, &access->guid, &attributes,
		&data_size, value);
	if (status && status != ASS_STATUS_BUFFER_TOO_SMALL)
		return status;
	/* ASS does not support hardware error records, so report HwErrRecSupport as zero. */
	if (hw_err_rec_support) {
		data_size = sizeof(uint16_t);
		status = ASS_STATUS_BUFFER_TOO_SMALL;
		if (access->data_size >= data_size) {
			write_le16(value, 0);
			status = 0;
		}
	}
	access->attributes = attributes;
	access->data_size = data_size;
	return status;
}

/* Enumeration takes a buffer capacity, while locking takes an exact name. */
static uint64_t next_or_lock(struct ass_owner *owner, struct ass_policy *policy,
	struct smm_variable_next32 *request, size_t size, bool lock_name)
{
	if (lock_name && (policy->locked || owner->ready || owner->runtime))
		return ASS_STATUS_ACCESS_DENIED;
	if (size < sizeof(*request) || request->name_size > size - sizeof(*request))
		return ASS_STATUS_INVALID_PARAMETER;
	void *name = (uint8_t *)request + sizeof(*request);
	size_t name_size = request->name_size;

	if (!lock_name) {
		if (name_size < sizeof(uint16_t))
			return ASS_STATUS_INVALID_PARAMETER;
		const uint64_t status =
			ass_owner_next(owner, &name_size, name, &request->guid);

		if (!status || status == ASS_STATUS_BUFFER_TOO_SMALL)
			request->name_size = name_size;
		return status;
	}
	struct {
		struct ass_policy_entry entry;
		uint16_t name[(ASS_POLICY_BYTES - sizeof(struct ass_policy_entry)) / 2];
	} lock = {
		.entry = {
			.version = ASS_POLICY_REVISION,
			.offset_to_name = sizeof(lock.entry),
			.max_size = UINT32_MAX,
			.lock_policy_type = 1,
		},
	};

	if (!name_size || name_size != size - sizeof(*request) || name_size > sizeof(lock.name))
		return ASS_STATUS_INVALID_PARAMETER;
	lock.entry.size = sizeof(lock.entry) + name_size;
	memcpy(lock.entry.name_space, &request->guid, sizeof(request->guid));
	memcpy(lock.name, name, name_size);
	uint64_t status = ass_policy_register(policy, &lock.entry);
	if (status == ASS_STATUS_ALREADY_STARTED) {
		status = ass_policy_check(policy, owner, lock.name, lock.entry.name_space,
			0, 0);
		return status == ASS_STATUS_WRITE_PROTECTED ?
			ASS_STATUS_SUCCESS :
			ASS_STATUS_ACCESS_DENIED;
	}
	return status;
}

static uint64_t query_variables(struct ass_owner *owner, void *data, size_t size)
{
	struct smm_variable_query32 *query = data;
	uint64_t storage[3];

	if (size != sizeof(*query))
		return ASS_STATUS_INVALID_PARAMETER;
	const uint64_t status = ass_owner_query(owner, query->attributes,
		&storage[0], &storage[1], &storage[2]);
	if (!status)
		memcpy(query, storage, sizeof(storage));
	return status;
}

/* A notice that fails or comes out of order still ends the phase it announces. */
static uint64_t end_phase(struct ass_owner *owner, struct ass_policy *policy,
	enum ass_mm_phase event, uint64_t status)
{
	owner->end_of_dxe = true;
	policy->locked = true;
	if (event == ASS_MM_WAIT_EXIT_BOOT_SERVICES)
		ass_owner_enter_runtime(owner);
	else if (event == ASS_MM_WAIT_READY_TO_BOOT)
		owner->ready = true;
	return status;
}

/* Legacy variable notifications update the owner, while GUID events also advance
 * the ordered MM phase.
 */
static uint64_t boot_notification(struct ass_owner *owner, struct ass_policy *policy,
	enum ass_mm_phase phase, bool exit, bool legacy)
{
	if (!exit) {
		if (legacy) {
			if (owner->runtime)
				return ASS_STATUS_UNSUPPORTED;
			policy->locked = true;
			/* As in EDK2, a client that sent no EndOfDxe event ends DXE here. */
			if (!owner->end_of_dxe) {
				update_error_flag(owner);
				owner->end_of_dxe = true;
			}
		}
		const uint64_t status = ready_to_boot(owner);

		return status ? end_phase(owner, policy, ASS_MM_WAIT_READY_TO_BOOT, status) : 0;
	}

	/* EDK2 may exit a built-in image before signalling ReadyToBoot. */
	if (phase == ASS_MM_WAIT_READY_TO_BOOT && (!legacy || !owner->ready)) {
		const uint64_t status = ready_to_boot(owner);

		if (status)
			return end_phase(owner, policy, ASS_MM_WAIT_EXIT_BOOT_SERVICES, status);
	}
	if (legacy && (!owner->ready || (owner->failed && CONFIG(SECURITY_FAIL_CLOSED))))
		return end_phase(owner, policy, ASS_MM_WAIT_EXIT_BOOT_SERVICES,
			ASS_STATUS_ACCESS_DENIED);
	ass_owner_enter_runtime(owner);
	return 0;
}

/* Report the built-in rules. There is nothing to register, so refuse SET. */
static uint64_t varcheck_get(struct smm_variable_property32 *request, size_t size)
{
	const uint16_t *name = request->name;
	struct ass_varcheck_property *property = &request->property;

	if (size < sizeof(*request) || request->name_size > size - sizeof(*request) ||
	    !terminated_name(name, request->name_size))
		return ASS_STATUS_INVALID_PARAMETER;
	*property = (struct ass_varcheck_property) { .revision = 1, .max_size = UINT32_MAX };
	if (!memcmp(&request->guid, &global_variable_guid, sizeof(EFI_GUID))) {
		for (size_t i = 0; i < ARRAY_SIZE(global_variables); i++) {
			const typeof(*global_variables) *rule = &global_variables[i];

			if (!matches_variable(rule->name, name))
				continue;
			property->flags = rule->format == VAR_READ_ONLY ||
				rule->format == VAR_DEFAULT;
			property->attributes = rule->attributes;
			property->min_size = rule->min_size;
			if (rule->max_size)
				property->max_size = rule->max_size;
			return 0;
		}
	}
	if (ass_route_key_target((const void *)&request->guid, name,
	    request->name_size) != ASS_TARGET_PRIVATE) {
		property->attributes = ASS_ATTR_NON_VOLATILE |
			ASS_ATTR_BOOTSERVICE_ACCESS |
			ASS_ATTR_RUNTIME_ACCESS |
			ASS_ATTR_TIME_AUTHENTICATED;
		property->min_size = 1;
		return 0;
	}
	if (!memcmp(&request->guid, &error_flag_guid, sizeof(EFI_GUID)) &&
	    matches_variable(error_flag_name, name)) {
		*property = (struct ass_varcheck_property) {
			.revision = 1, .flags = 1, .attributes = ASS_ATTR_NV_BS_RT,
			.min_size = 1, .max_size = 1,
		};
		return 0;
	}
	return ASS_STATUS_NOT_FOUND;
}

static uint64_t variable_command(struct ass_owner *owner, struct ass_policy *policy,
	enum ass_mm_phase phase, struct smm_variable_header32 *variable, size_t size)
{
	void *data = variable->data;

	switch (variable->function) {
	case SMM_VARIABLE_FUNCTION_GET_VARIABLE:
	case SMM_VARIABLE_FUNCTION_SET_VARIABLE:
		return access_variable(owner, policy, data, size,
			variable->function == SMM_VARIABLE_FUNCTION_SET_VARIABLE);
	case SMM_VARIABLE_FUNCTION_GET_NEXT_VARIABLE_NAME:
	case SMM_VARIABLE_FUNCTION_LOCK_VARIABLE:
		return next_or_lock(owner, policy, data, size,
			variable->function == SMM_VARIABLE_FUNCTION_LOCK_VARIABLE);
	case SMM_VARIABLE_FUNCTION_QUERY_VARIABLE_INFO:
		return query_variables(owner, data, size);
	case SMM_VARIABLE_FUNCTION_VAR_CHECK_VARIABLE_PROPERTY_GET:
		return varcheck_get(data, size);
	case SMM_VARIABLE_FUNCTION_READY_TO_BOOT:
	case SMM_VARIABLE_FUNCTION_EXIT_BOOT_SERVICE:
		if (!size)
			return boot_notification(owner, policy, phase,
				variable->function == SMM_VARIABLE_FUNCTION_EXIT_BOOT_SERVICE,
				true);
		break;
	case SMM_VARIABLE_FUNCTION_GET_PAYLOAD_SIZE:
		if (size == sizeof(uint32_t)) {
			write_le32(data, EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY -
				sizeof(struct mm_communication_header32) - sizeof(*variable));
			return 0;
		}
		break;
	default:
		return ASS_STATUS_UNSUPPORTED;
	}
	return ASS_STATUS_INVALID_PARAMETER;
}

static uint64_t dispatch_policy(struct ass_policy *policy, void *data, size_t size)
{
	struct smm_variable_policy32 *message = data;
	uint64_t status = ASS_STATUS_INVALID_PARAMETER;

	if (size < sizeof(*message) || size > ASS_POLICY_MAX_PAYLOAD ||
	    message->signature != ASS_VARIABLE_POLICY_SIGNATURE ||
	    message->revision != ASS_VARIABLE_POLICY_REVISION)
		return status;
	size -= sizeof(*message);
	/* EDK2 sends its buffer capacity, not just the initialized command bytes. */
	switch (message->command) {
	case ASS_POLICY_ENABLED:
		if (size >= 1) {
			message->data[0] = 1;
			status = ASS_STATUS_SUCCESS;
		}
		break;
	case ASS_POLICY_REGISTER: {
		const struct ass_policy_entry *entry = (const void *)message->data;

		if (size >= sizeof(*entry) && entry->size <= size)
			status = ass_policy_register(policy, entry);
		break;
	}
	case ASS_POLICY_LOCK:
		status = policy->locked ? ASS_STATUS_WRITE_PROTECTED :
			ASS_STATUS_SUCCESS;
		policy->locked = true;
		break;
	case ASS_POLICY_DISABLE:
		status = policy->locked ? ASS_STATUS_WRITE_PROTECTED :
			ASS_STATUS_UNSUPPORTED;
		break;
	default:
		status = ASS_STATUS_UNSUPPORTED;
	}
	message->result = ass_wire_status(status);
	return ASS_STATUS_SUCCESS;
}

static uint64_t dispatch_event(struct ass_owner *owner, struct ass_policy *policy,
	enum ass_mm_phase *phase, enum ass_mm_phase event)
{
	/* Without fail-closed, a failed store must not stop the locks. */
	if (owner->failed && CONFIG(SECURITY_FAIL_CLOSED))
		return end_phase(owner, policy, event, ASS_STATUS_DEVICE_ERROR);
	if (event < *phase)
		return 0;
	if (event != *phase && !(event == ASS_MM_WAIT_EXIT_BOOT_SERVICES &&
	    *phase == ASS_MM_WAIT_READY_TO_BOOT))
		return end_phase(owner, policy, event, ASS_STATUS_ACCESS_DENIED);

	if (event == ASS_MM_WAIT_END_OF_DXE) {
		const uint64_t status = seal_mor(owner);

		if (status && CONFIG(SECURITY_FAIL_CLOSED))
			return end_phase(owner, policy, event, status);
		update_error_flag(owner);
		if (owner->failed && CONFIG(SECURITY_FAIL_CLOSED))
			return end_phase(owner, policy, event,
				ASS_STATUS_DEVICE_ERROR);
		if (status || owner->failed)
			printk(BIOS_ERR,
				"ASS: MOR lock failed or store unusable at EndOfDxe\n");
		owner->end_of_dxe = true;
		policy->locked = true;
	} else if (event >= ASS_MM_WAIT_READY_TO_BOOT) {
		const uint64_t status = boot_notification(owner, policy, *phase,
			event == ASS_MM_WAIT_EXIT_BOOT_SERVICES, false);

		if (status)
			return status;
	}
	*phase = event + 1;
	return 0;
}

uint32_t ass_mm_dispatch(struct ass_owner *owner, struct ass_policy *policy,
	enum ass_mm_phase *phase, const struct ass_mm_capsule *capsule,
	struct mm_communication_header32 *wire, size_t capacity)
{
	enum { READY = ASS_MM_RUNTIME, VARIABLE, POLICY };
	static const EFI_GUID guids[] = {
		[ASS_MM_WAIT_END_OF_DXE] = ASS_END_OF_DXE_GUID,
		[ASS_MM_WAIT_READY_TO_LOCK] = ASS_READY_TO_LOCK_GUID,
		[ASS_MM_WAIT_READY_TO_BOOT] = ASS_READY_TO_BOOT_GUID,
		[ASS_MM_WAIT_EXIT_BOOT_SERVICES] = ASS_EXIT_BOOT_SERVICES_GUID,
		[READY] = ASS_SERVICE_READY_GUID,
		[VARIABLE] = ASS_VARIABLE_GUID,
		[POLICY] = ASS_VARIABLE_POLICY_GUID,
	};
	static const uint8_t capsule_guid[] = ASS_CAPSULE_GUID_BYTES;
	const size_t size = wire->message_length;
	void *data = wire->data;

	if (!CONFIG(DRIVERS_EFI_UPDATE_CAPSULES))
		capsule = NULL;
	if (size > capacity)
		return ass_wire_status(ASS_STATUS_INVALID_PARAMETER);
	if (!memcmp(&wire->guid, capsule_guid, sizeof(capsule_guid))) {
		if (!capsule)
			return ass_wire_status(ASS_STATUS_UNSUPPORTED);
		size_t response_size = size;
		uint32_t status = ass_capsule_dispatch(capsule->transaction,
			capsule->source, owner, capsule->platform, data, size, capsule->image,
			&response_size);
		wire->message_length = response_size;
		return status;
	}
	size_t route = 0;

	while (route < ARRAY_SIZE(guids) &&
	       memcmp(&wire->guid, &guids[route], sizeof(wire->guid)))
		route++;
	if (route == VARIABLE) {
		struct smm_variable_header32 *variable = data;

		if (size < sizeof(*variable))
			return ass_wire_status(ASS_STATUS_INVALID_PARAMETER);
		/* Either route ends capsule programming before anything can fail. */
		if (capsule && (variable->function == SMM_VARIABLE_FUNCTION_READY_TO_BOOT ||
		    variable->function == SMM_VARIABLE_FUNCTION_EXIT_BOOT_SERVICE))
			ass_capsule_close(capsule->transaction, capsule->source);
		variable->return_status = ass_wire_status(variable_command(owner, policy,
			*phase, variable, size - sizeof(*variable)));
		return 0;
	}
	if (route == POLICY)
		return ass_wire_status(dispatch_policy(policy, data, size));
	if (route == ARRAY_SIZE(guids))
		return ass_wire_status(ASS_STATUS_UNSUPPORTED);
	/* Only zero is a public notification payload. */
	if (size != 1 || wire->data[0])
		return ass_wire_status(ASS_STATUS_INVALID_PARAMETER);
	if (route == READY) {
		struct ass_view view;

		return ass_wire_status(ass_owner_view(owner, &view));
	}
	if (capsule && route >= ASS_MM_WAIT_READY_TO_BOOT)
		ass_capsule_close(capsule->transaction, capsule->source);
	return ass_wire_status(dispatch_event(owner, policy, phase, route));
}
