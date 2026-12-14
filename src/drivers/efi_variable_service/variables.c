/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Serve the mailbox commands. This is where a request enters: it is checked
 * here against the UEFI rules for known variables and the variable policies.
 */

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
#include <Protocol/DevicePath.h>
#include <string.h>

#include "ass_owner.h"
#include "ass_store.h"
#include "ass_capsule.h"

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
	VAR_DEFAULT,	/* Writable by firmware until ReadyToBoot */
};

static const EFI_GUID global_variable_guid = EFI_GLOBAL_VARIABLE;

/* The standard global-variable formats. */
static const struct {
	const uint16_t *name;
	uint8_t attributes, min_size, max_size;
	enum variable_format format;
} global_variables[] = {
	{ u"LangCodes", VARIABLE_ATTRIBUTE_BS_RT, 1, 0, VAR_ASCII },
	{ u"Lang", VARIABLE_ATTRIBUTE_NV_BS_RT, 1, 0, VAR_ASCII },
	{ u"Timeout", VARIABLE_ATTRIBUTE_NV_BS_RT, 2, 2, VAR_BYTES },
	{ u"PlatformLangCodes", VARIABLE_ATTRIBUTE_BS_RT, 1, 0, VAR_ASCII },
	{ u"PlatformLang", VARIABLE_ATTRIBUTE_NV_BS_RT, 1, 0, VAR_ASCII },
	{ u"ConIn", VARIABLE_ATTRIBUTE_NV_BS_RT, 4, 0, VAR_PATH },
	{ u"ConOut", VARIABLE_ATTRIBUTE_NV_BS_RT, 4, 0, VAR_PATH },
	{ u"ErrOut", VARIABLE_ATTRIBUTE_NV_BS_RT, 4, 0, VAR_PATH },
	{ u"ConInDev", VARIABLE_ATTRIBUTE_BS_RT, 4, 0, VAR_PATH },
	{ u"ConOutDev", VARIABLE_ATTRIBUTE_BS_RT, 4, 0, VAR_PATH },
	{ u"ErrOutDev", VARIABLE_ATTRIBUTE_BS_RT, 4, 0, VAR_PATH },
	{ u"BootOrder", VARIABLE_ATTRIBUTE_NV_BS_RT, 2, 0, VAR_ARRAY },
	{ u"BootNext", VARIABLE_ATTRIBUTE_NV_BS_RT, 2, 2, VAR_BYTES },
	{ u"BootCurrent", VARIABLE_ATTRIBUTE_BS_RT, 2, 2, VAR_BYTES },
	{ u"BootOptionSupport", VARIABLE_ATTRIBUTE_BS_RT, 4, 4, VAR_BYTES },
	{ u"DriverOrder", VARIABLE_ATTRIBUTE_NV_BS_RT, 2, 0, VAR_ARRAY },
	{ u"SysPrepOrder", VARIABLE_ATTRIBUTE_NV_BS_RT, 2, 0, VAR_ARRAY },
	{ u"HwErrRecSupport", VARIABLE_ATTRIBUTE_NV_BS_RT, 2, 2, VAR_BYTES },
	{ u"OsIndicationsSupported", VARIABLE_ATTRIBUTE_BS_RT, 8, 8, VAR_BYTES },
	{ u"OsIndications", VARIABLE_ATTRIBUTE_NV_BS_RT, 8, 8, VAR_BYTES },
	{ u"Boot####", VARIABLE_ATTRIBUTE_NV_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"Driver####", VARIABLE_ATTRIBUTE_NV_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"SysPrep####", VARIABLE_ATTRIBUTE_NV_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"PlatformRecovery####", VARIABLE_ATTRIBUTE_BS_RT, 6, 0, VAR_LOAD_OPTION },
	{ u"Key####", VARIABLE_ATTRIBUTE_NV_BS_RT, 10, 22, VAR_KEY_OPTION },
	{ u"SetupMode", VARIABLE_ATTRIBUTE_BS_RT, 1, 1, VAR_READ_ONLY },
	{ u"SecureBoot", VARIABLE_ATTRIBUTE_BS_RT, 1, 1, VAR_READ_ONLY },
	{ u"VendorKeys", VARIABLE_ATTRIBUTE_BS_RT, 1, 1, VAR_READ_ONLY },
	{ u"SignatureSupport", VARIABLE_ATTRIBUTE_BS_RT, 16, 0, VAR_READ_ONLY },
	{ u"PKDefault", VARIABLE_ATTRIBUTE_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"KEKDefault", VARIABLE_ATTRIBUTE_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"dbDefault", VARIABLE_ATTRIBUTE_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"dbxDefault", VARIABLE_ATTRIBUTE_BS_RT, 1, 0, VAR_DEFAULT },
	{ u"dbtDefault", VARIABLE_ATTRIBUTE_BS_RT, 1, 0, VAR_DEFAULT },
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
		if (data[0] == END_DEVICE_PATH_TYPE &&
		    data[1] == END_ENTIRE_DEVICE_PATH_SUBTYPE)
			return length == 4;
		/* A media file-path node must end with a UTF-16 NUL. */
		if (data[0] == MEDIA_DEVICE_PATH && data[1] == MEDIA_FILEPATH_DP &&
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

static uint32_t check_uefi_variable(const struct ass_owner *owner,
	const struct ass_policy *policy,
	const void *guid, const uint16_t *name, size_t name_size, uint32_t attributes,
	const uint8_t *data, size_t size)
{
	static const EFI_GUID hardware_error = EFI_HARDWARE_ERROR_VARIABLE;
	const bool append = attributes & EFI_VARIABLE_APPEND_WRITE;
	const bool deletion = !attributes || (!size && !append);
	const uint32_t invalid = ASS_STATUS_INVALID_PARAMETER;
	const uint32_t authenticated_database = EFI_VARIABLE_NON_VOLATILE |
		EFI_VARIABLE_BOOTSERVICE_ACCESS |
		EFI_VARIABLE_RUNTIME_ACCESS |
		EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS;
	bool valid;

	/* ASS does not support hardware error records. */
	if (attributes & EFI_VARIABLE_HARDWARE_ERROR_RECORD)
		return invalid;
	if (!memcmp(guid, &hardware_error, sizeof(hardware_error)))
		return deletion ? 0 : invalid;
	if (is_hw_err_rec_support(guid, name) && !deletion &&
	    (append || size != sizeof(uint16_t) || read_le16(data)))
		return invalid;
	attributes &= ~EFI_VARIABLE_APPEND_WRITE;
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
		/* A key option is a single record with its own key count. */
		if (append &&
		    (rule->min_size == rule->max_size || rule->format == VAR_KEY_OPTION)) {
			const struct ass_store_index *index =
				attributes & EFI_VARIABLE_NON_VOLATILE ?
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
	/* A name with no rule is refused. A locked one goes on to the policy check. */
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

static uint32_t set_language(struct ass_owner *owner, const struct ass_policy *policy,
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
		const uint32_t status = ass_policy_check(policy, peer_name,
			&global_variable_guid);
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

static uint32_t set_language_codes(struct ass_owner *owner,
	const struct ass_policy *policy, const uint16_t *name, const void *data,
	size_t size)
{
	/* Keep the previous RAM bank until the dependent writes succeed. Under
	 * SMM serialization, only language matching and policy reads see the candidate.
	 */
	const struct ass_store_index previous = owner->volatile_index;
	const uint8_t previous_bank = owner->volatile_active;
	uint32_t status = ass_owner_set(owner, name, &global_variable_guid,
		VARIABLE_ATTRIBUTE_BS_RT, size, data, false);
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

	status = ass_policy_check(policy, iso ? u"Lang" : u"PlatformLang",
		&global_variable_guid);
	if (!status)
		status = set_language(owner, policy, iso, saved, strlen(saved) + 1,
			VARIABLE_ATTRIBUTE_NV_BS_RT);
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

static uint32_t write_mor_lock(struct ass_owner *owner, uint8_t value)
{
	return ass_owner_set(owner, mor_lock_name, &mor_lock_guid, VARIABLE_ATTRIBUTE_NV_BS_RT,
		sizeof(value), &value, false);
}

/* Lock the memory overwrite request only if firmware provided it this boot. */
static uint32_t seal_mor(struct ass_owner *owner)
{
	size_t size = 0;

	if (owner->mor_sealed)
		return 0;
	uint32_t status = ass_owner_get(owner, mor_name, &mor_guid, NULL, &size, NULL);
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

static uint32_t set_mor_lock(struct ass_owner *owner, uint32_t attributes,
	const uint8_t *data, size_t size)
{
	uint8_t value;

	if (owner->mor_absent || !attributes || !size)
		return ASS_STATUS_WRITE_PROTECTED;
	if (attributes != VARIABLE_ATTRIBUTE_NV_BS_RT ||
	    (size != 1 && size != sizeof(owner->mor_key)))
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
	uint32_t status = write_mor_lock(owner, value);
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

/* EDK2's VarErrorFlag values. A cleared bit reports an error. */
#define VAR_ERROR_FLAG_NO_ERROR		0xff
#define VAR_ERROR_FLAG_SYSTEM_ERROR	0xef

static void update_error_flag(struct ass_owner *owner)
{
	const uint32_t status = ass_owner_update_flag(owner, error_flag_name, &error_flag_guid,
		owner->store_full ? VAR_ERROR_FLAG_SYSTEM_ERROR : VAR_ERROR_FLAG_NO_ERROR);

	if (status)
		printk(BIOS_ERR, "ASS: VarErrorFlag update failed: 0x%x\n", status);
}

/* Seal the memory overwrite request, start VarErrorFlag and reclaim for the OS. */
static uint32_t ready_to_boot(struct ass_owner *owner)
{
	const uint32_t sealed = seal_mor(owner);

	if (sealed)
		printk(BIOS_ERR, "ASS: memory overwrite lock failed at ReadyToBoot: 0x%x\n",
		       sealed);
	update_error_flag(owner);
	/* Physical presence ends even if the memory overwrite lock failed. */
	const uint32_t status = ass_owner_ready(owner);

	if (CONFIG(SECURITY_FAIL_CLOSED))
		return sealed ? sealed : status;
	if (status)
		printk(BIOS_ERR, "ASS: reclaim for the OS failed: 0x%x\n", status);
	return 0;
}

static uint32_t set_variable(struct ass_owner *owner,
	const struct ass_policy *policy, const void *guid, const uint16_t *name,
	size_t name_size, uint32_t attributes, const void *data, size_t size)
{
	const uint32_t boot_runtime = EFI_VARIABLE_BOOTSERVICE_ACCESS |
		EFI_VARIABLE_RUNTIME_ACCESS;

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
	struct ass_auth2_view auth;

	uint32_t status = check_uefi_variable(owner, policy, guid, name, name_size, attributes,
		data, size);
	if (status)
		return status;
	if ((attributes & EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS) &&
	    ass_auth2_parse(data, size, &auth) != ASS_FORMAT_OK)
		return ASS_STATUS_SECURITY_VIOLATION;
	status = ass_policy_check(policy, name, guid);
	if (status != ASS_STATUS_SUCCESS)
		return status;
	if (!memcmp(guid, &mor_lock_guid, sizeof(mor_lock_guid)) &&
	    matches_variable(mor_lock_name, name))
		return set_mor_lock(owner, attributes, data, size);
	if (!memcmp(guid, &mor_guid, sizeof(mor_guid)) &&
	    matches_variable(mor_name, name)) {
		if (owner->mor_absent)
			return ASS_STATUS_WRITE_PROTECTED;
		if (attributes != VARIABLE_ATTRIBUTE_NV_BS_RT || size != 1)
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

static uint32_t record_write_result(struct ass_owner *owner, uint32_t attributes,
	uint32_t status)
{
	if (status == ASS_STATUS_OUT_OF_RESOURCES &&
	    (attributes & EFI_VARIABLE_NON_VOLATILE)) {
		owner->store_full = true;
		if (owner->ready && !owner->failed)
			update_error_flag(owner);
	}
	return status;
}

static uint32_t write_variable(struct ass_owner *owner, const struct ass_policy *policy,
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
	const uint32_t status = ass_owner_get_firmware(owner, wide, &efi_coreboot_nv_data_guid,
		&attributes, &size, &data);

	if (write) {
		const uint32_t boot_attributes = EFI_VARIABLE_NON_VOLATILE |
			EFI_VARIABLE_BOOTSERVICE_ACCESS;
		const uint32_t runtime_attributes = boot_attributes |
			EFI_VARIABLE_RUNTIME_ACCESS;

		if (status == ASS_STATUS_NOT_FOUND)
			attributes = runtime_attributes;
		else if ((status && status != ASS_STATUS_BUFFER_TOO_SMALL) ||
			 (attributes != boot_attributes && attributes != runtime_attributes))
			return CB_EFI_ACCESS_ERROR;
		if (ass_policy_check(policy, wide, &efi_coreboot_nv_data_guid))
			return CB_EFI_ACCESS_ERROR;
		return record_write_result(owner, attributes,
			ass_owner_set_option(owner, wide, attributes, *value)) ?
			CB_EFI_ACCESS_ERROR : CB_SUCCESS;
	}

	if (status == ASS_STATUS_NOT_FOUND)
		return CB_EFI_OPTION_NOT_FOUND;
	if (status && status != ASS_STATUS_BUFFER_TOO_SMALL)
		return CB_EFI_ACCESS_ERROR;
	if (!(attributes & EFI_VARIABLE_NON_VOLATILE))
		return CB_ERR_NOT_IMPLEMENTED;
	if (status)
		return CB_EFI_BUFFER_TOO_SMALL;
	if (size != sizeof(data))
		return CB_EFI_ACCESS_ERROR;
	*value = data;
	return CB_SUCCESS;
}

static uint32_t get_variable(struct ass_owner *owner, void *data, size_t size,
	size_t *response)
{
	struct ass_params_variable *params = data;
	uint16_t *name = (void *)(params + 1);
	uint32_t attributes = 0;

	if (size < sizeof(*params) || params->name_size != size - sizeof(*params) ||
	    !terminated_name(name, params->name_size))
		return ASS_STATUS_INVALID_PARAMETER;
	uint8_t *value = (uint8_t *)name + params->name_size;
	/* The caller may offer more room than the mailbox has. */
	const size_t capacity = MIN(params->data_size, ASS_MAX_VARIABLE - params->name_size);
	const bool hw_err_rec_support = is_hw_err_rec_support(params->guid, name);
	size_t data_size = hw_err_rec_support ? 0 : capacity;
	uint32_t status = ass_owner_get(owner, name, params->guid, &attributes,
		&data_size, value);

	if (status && status != ASS_STATUS_BUFFER_TOO_SMALL)
		return status;
	/* ASS does not support hardware error records, so report HwErrRecSupport as zero. */
	if (hw_err_rec_support) {
		data_size = sizeof(uint16_t);
		status = ASS_STATUS_BUFFER_TOO_SMALL;
		if (capacity >= data_size) {
			write_le16(value, 0);
			status = ASS_STATUS_SUCCESS;
		}
	}
	params->attributes = attributes;
	params->data_size = data_size;
	*response = sizeof(*params) + (status ? 0 : params->name_size + data_size);
	return status;
}

static uint32_t set_variable_request(struct ass_owner *owner,
	const struct ass_policy *policy, const void *data, size_t size)
{
	const struct ass_params_variable *params = data;
	const uint16_t *name = (const void *)(params + 1);

	if (size < sizeof(*params) || params->name_size > size - sizeof(*params) ||
	    params->data_size != size - sizeof(*params) - params->name_size ||
	    !terminated_name(name, params->name_size))
		return ASS_STATUS_INVALID_PARAMETER;
	return write_variable(owner, policy, params->guid, name, params->name_size,
		params->attributes, (const uint8_t *)name + params->name_size,
		params->data_size);
}

static uint32_t get_next_variable_name(struct ass_owner *owner, void *data, size_t size,
	size_t *response)
{
	struct ass_params_next *params = data;
	void *name = params + 1;

	if (size < sizeof(*params) || !ass_name_valid(name, size - sizeof(*params)) ||
	    params->name_size < size - sizeof(*params))
		return ASS_STATUS_INVALID_PARAMETER;
	/* The caller may offer more room than the mailbox has. */
	size_t name_size = MIN(params->name_size,
		ASS_MAILBOX_SIZE - sizeof(struct ass_mailbox) - sizeof(*params));
	const uint32_t status = ass_owner_next(owner, &name_size, name, params->guid);

	if (status && status != ASS_STATUS_BUFFER_TOO_SMALL)
		return status;
	params->name_size = name_size;
	*response = sizeof(*params) + (status ? 0 : name_size);
	return status;
}

static uint32_t query_variable_info(struct ass_owner *owner, void *data, size_t size,
	size_t *response)
{
	struct ass_params_query *params = data;
	uint64_t maximum_storage, remaining_storage, maximum_variable;

	if (size != sizeof(*params))
		return ASS_STATUS_INVALID_PARAMETER;
	const uint32_t status = ass_owner_query(owner, params->attributes,
		&maximum_storage, &remaining_storage, &maximum_variable);

	if (status)
		return status;
	params->maximum_storage = maximum_storage;
	params->remaining_storage = remaining_storage;
	params->maximum_variable = maximum_variable;
	*response = sizeof(*params);
	return ASS_STATUS_SUCCESS;
}

/*
 * Phases only move forward. Asking for a phase that has passed changes
 * nothing, and asking for RUNTIME first runs READY_TO_BOOT. A phase applies
 * its restrictions even when its work fails.
 */
static uint32_t set_phase(struct ass_owner *owner, const struct ass_capsule_service *capsule,
	const void *data, size_t size)
{
	const struct ass_params_phase *params = data;
	uint32_t status = ASS_STATUS_SUCCESS;

	if (size != sizeof(*params) || (params->phase != ASS_PHASE_READY_TO_BOOT &&
	    params->phase != ASS_PHASE_RUNTIME))
		return ASS_STATUS_INVALID_PARAMETER;
	/* Either phase ends capsule programming before anything can fail. */
	if (capsule)
		ass_capsule_close(capsule->transaction, capsule->source);
	/* Without fail-closed, a failed store must not stop the locks. */
	if (owner->failed && CONFIG(SECURITY_FAIL_CLOSED))
		status = ASS_STATUS_DEVICE_ERROR;
	else if (!owner->ready && !owner->runtime)
		status = ready_to_boot(owner);
	owner->ready = true;
	if (params->phase == ASS_PHASE_RUNTIME)
		ass_owner_enter_runtime(owner);
	return status;
}

static uint32_t add_policy(const struct ass_owner *owner, struct ass_policy *policy,
	const void *data, size_t size)
{
	const struct ass_params_policy *params = data;

	/* READY_TO_BOOT ends policy registration. */
	if (owner->ready || owner->runtime)
		return ASS_STATUS_WRITE_PROTECTED;
	if (size < sizeof(*params) || params->name_size != size - sizeof(*params))
		return ASS_STATUS_INVALID_PARAMETER;
	return ass_policy_register(policy, params);
}

/*
 * The mailbox is ordinary RAM. A CPU that has not entered SMM yet, or a device
 * doing DMA, can change it while this runs. So read the header once, copy the
 * request into SMRAM and use only the copy.
 */
uint32_t ass_dispatch(struct ass_owner *owner, struct ass_policy *policy,
	const struct ass_capsule_service *capsule, struct ass_mailbox *mailbox, void *copy)
{
	const volatile struct ass_mailbox *header = mailbox;
	const uint32_t command = header->command;
	const size_t size = header->size;
	size_t response = 0;
	uint32_t status;

	if (!CONFIG(DRIVERS_EFI_UPDATE_CAPSULES))
		capsule = NULL;
	if (size > ASS_MAILBOX_SIZE - sizeof(*mailbox))
		return ASS_STATUS_INVALID_PARAMETER;
	memcpy(copy, mailbox->data, size);
	switch (command) {
	case ASS_CMD_GET_VARIABLE:
		status = get_variable(owner, copy, size, &response);
		break;
	case ASS_CMD_GET_NEXT_VARIABLE_NAME:
		status = get_next_variable_name(owner, copy, size, &response);
		break;
	case ASS_CMD_SET_VARIABLE:
		status = set_variable_request(owner, policy, copy, size);
		break;
	case ASS_CMD_QUERY_VARIABLE_INFO:
		status = query_variable_info(owner, copy, size, &response);
		break;
	case ASS_CMD_SET_PHASE:
		status = set_phase(owner, capsule, copy, size);
		break;
	case ASS_CMD_ADD_POLICY:
		status = add_policy(owner, policy, copy, size);
		break;
	case ASS_CMD_CAPSULE_INFO ... ASS_CMD_CAPSULE_LAST:
		status = capsule ? ass_capsule_dispatch(capsule->transaction, capsule->source,
			owner, capsule->platform, command, copy, size, capsule->image,
			&response) : ASS_STATUS_UNSUPPORTED;
		break;
	default:
		status = ASS_STATUS_UNSUPPORTED;
		break;
	}
	memcpy(mailbox->data, copy, response);
	mailbox->size = response;
	/* A trigger without a new request finds no command, so nothing runs twice. */
	mailbox->command = 0;
	/* Leave nothing of the request or the answer in SMRAM. */
	for (volatile uint8_t *p = copy; p < (uint8_t *)copy + MAX(size, response); p++)
		*p = 0;
	return status;
}
