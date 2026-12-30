/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * The mailbox commands, and the rules of the UEFI specification and of the TCG for variables
 * that have a defined meaning.
 */

#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/helpers.h>
#include <console/console.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <string.h>
#include <Guid/GlobalVariable.h>
#include <Guid/ImageAuthentication.h>

#include "ass_capsule.h"
#include "ass_owner.h"

static const EFI_GUID global_guid = EFI_GLOBAL_VARIABLE;
static const EFI_GUID image_security_guid = EFI_IMAGE_SECURITY_DATABASE_GUID;

/*
 * The variables of UEFI 2.10 section 3.3 that EDK2 accepts, without the ones that
 * ass_identify() knows.
 */
static const struct {
	const uint16_t *name;		/* '#' is an upper-case hexadecimal digit */
	uint32_t attributes;
	bool before_ready_only;
} global_variables[] = {
	{ u"Boot####", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"BootCurrent", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"BootNext", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"BootOptionSupport", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"BootOrder", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"ConIn", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"ConInDev", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"ConOut", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"ConOutDev", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"dbDefault", VARIABLE_ATTRIBUTE_BS_RT, true },
	{ u"dbtDefault", VARIABLE_ATTRIBUTE_BS_RT, true },
	{ u"dbxDefault", VARIABLE_ATTRIBUTE_BS_RT, true },
	{ u"Driver####", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"DriverOrder", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"ErrOut", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"ErrOutDev", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"HwErrRecSupport", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"KEKDefault", VARIABLE_ATTRIBUTE_BS_RT, true },
	{ u"Key####", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"Lang", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"LangCodes", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"OsIndications", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"OsIndicationsSupported", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"PKDefault", VARIABLE_ATTRIBUTE_BS_RT, true },
	{ u"PlatformLang", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"PlatformLangCodes", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"PlatformRecovery####", VARIABLE_ATTRIBUTE_BS_RT },
	{ u"SysPrep####", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"SysPrepOrder", VARIABLE_ATTRIBUTE_NV_BS_RT },
	{ u"Timeout", VARIABLE_ATTRIBUTE_NV_BS_RT },
};

/* The specification reserves both of its GUIDs, so nothing else may be created there. */
static uint32_t check_reserved_guids(const struct ass_owner *owner,
				     const struct ass_var *request)
{
	const bool global = !memcmp(request->guid, &global_guid, sizeof(global_guid));
	const uint32_t attributes = request->attributes & ~EFI_VARIABLE_APPEND_WRITE;

	if (!global && memcmp(request->guid, &image_security_guid, sizeof(EFI_GUID)))
		return ASS_STATUS_SUCCESS;

	const bool delete = !attributes ||
		(!request->data_size && attributes == request->attributes);

	for (size_t i = 0; global && i < ARRAY_SIZE(global_variables); i++) {
		if (!ass_name_matches(global_variables[i].name, request->name, false))
			continue;
		if (global_variables[i].before_ready_only && owner->ready)
			return ASS_STATUS_WRITE_PROTECTED;
		return delete || attributes == global_variables[i].attributes ?
			ASS_STATUS_SUCCESS : ASS_STATUS_INVALID_PARAMETER;
	}
	return delete ? ASS_STATUS_SUCCESS : ASS_STATUS_INVALID_PARAMETER;
}

/*
 * MemoryOverwriteRequestControl asks the next boot to clear memory. The TCG Platform Reset
 * Attack Mitigation specification lets the operating system lock it, with or without a key.
 */
enum { MOR_UNLOCKED, MOR_LOCKED, MOR_LOCKED_WITH_KEY };

static struct ass_var known_variable(enum ass_known known, const void *data, size_t size)
{
	const struct ass_known_name *name = &ass_known_names[known];

	return (struct ass_var) {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = data, .data_size = size,
		.attributes = size ? VARIABLE_ATTRIBUTE_NV_BS_RT : 0,
	};
}

static uint32_t write_mor_lock(struct ass_owner *owner, uint8_t value)
{
	const struct ass_var lock = known_variable(ASS_MOR_LOCK, &value, sizeof(value));
	const uint32_t status = ass_owner_set(owner, &lock);

	if (!status)
		owner->mor_lock = value;
	return status;
}

/* Offer the lock only if firmware provided the request this boot. */
static uint32_t seal_mor(struct ass_owner *owner)
{
	const struct ass_known_name *name = &ass_known_names[ASS_MOR];
	struct ass_var var;
	uint32_t status;

	status = ass_owner_get(owner, &name->guid, name->name, name->name_size, &var);
	if (status == ASS_STATUS_NOT_FOUND)
		owner->mor_absent = true;
	else if (status)
		return status;
	if (owner->defer_writes)
		return ASS_STATUS_SUCCESS;
	if (!owner->mor_absent)
		return write_mor_lock(owner, owner->mor_lock);

	var = known_variable(ASS_MOR_LOCK, NULL, 0);
	status = ass_owner_set(owner, &var);
	return status == ASS_STATUS_NOT_FOUND ? ASS_STATUS_SUCCESS : status;
}

static uint32_t set_mor_lock(struct ass_owner *owner, const struct ass_var *request)
{
	const uint8_t *data = request->data;
	const size_t size = request->data_size;
	uint32_t status;

	if (owner->mor_absent || !request->attributes || !size)
		return ASS_STATUS_WRITE_PROTECTED;
	if (request->attributes != VARIABLE_ATTRIBUTE_NV_BS_RT ||
	    (size != 1 && size != sizeof(owner->mor_key)))
		return ASS_STATUS_INVALID_PARAMETER;

	if (owner->mor_lock == MOR_UNLOCKED) {
		if (size == 1)
			return *data > MOR_LOCKED ? ASS_STATUS_INVALID_PARAMETER :
				write_mor_lock(owner, *data);
		status = write_mor_lock(owner, MOR_LOCKED_WITH_KEY);
		if (!status)
			memcpy(owner->mor_key, data, sizeof(owner->mor_key));
		return status;
	}
	if (owner->mor_lock != MOR_LOCKED_WITH_KEY || size != sizeof(owner->mor_key))
		return ASS_STATUS_ACCESS_DENIED;
	if (memcmp(owner->mor_key, data, sizeof(owner->mor_key))) {
		/* One attempt only, even if the new state can't be stored */
		memset(owner->mor_key, 0, sizeof(owner->mor_key));
		owner->mor_lock = MOR_LOCKED;
		write_mor_lock(owner, MOR_LOCKED);
		return ASS_STATUS_ACCESS_DENIED;
	}
	status = write_mor_lock(owner, MOR_UNLOCKED);
	if (!status)
		memset(owner->mor_key, 0, sizeof(owner->mor_key));
	return status;
}

static uint32_t check_mor(const struct ass_owner *owner, const struct ass_var *request)
{
	if (owner->mor_absent)
		return ASS_STATUS_WRITE_PROTECTED;
	if (request->attributes != VARIABLE_ATTRIBUTE_NV_BS_RT || request->data_size != 1)
		return ASS_STATUS_INVALID_PARAMETER;
	/* Whether it was locked is not known, so a replay may ask for the overwrite only. */
	if (owner->replay && !(*(const uint8_t *)request->data & 1))
		return ASS_STATUS_ACCESS_DENIED;
	return owner->mor_lock == MOR_UNLOCKED ? ASS_STATUS_SUCCESS : ASS_STATUS_ACCESS_DENIED;
}

static uint32_t set_variable(struct ass_owner *owner, const struct ass_policy_list *policy,
			     const void *data, size_t size)
{
	const struct ass_params_variable *params = data;
	const uint16_t *name = (const void *)(params + 1);
	enum ass_known known;
	uint32_t status;

	if (size < sizeof(*params) || params->name_size > size - sizeof(*params) ||
	    params->data_size != size - sizeof(*params) - params->name_size ||
	    !ass_name_valid(name, params->name_size) || !name[0])
		return ASS_STATUS_INVALID_PARAMETER;

	const struct ass_var request = {
		.guid = params->guid, .name = name, .name_size = params->name_size,
		.data = (const uint8_t *)name + params->name_size,
		.data_size = params->data_size, .attributes = params->attributes,
	};

	if (ass_policy_locks(policy, request.guid, name))
		return ASS_STATUS_WRITE_PROTECTED;

	known = ass_identify(request.guid, name, request.name_size);
	/* The lock on the overwrite request ended with the boot that set it. */
	if (CONFIG(ASS_FLASH_RANGES) &&
	    (known == ASS_LOCKED_NAMES || (owner->replay && known == ASS_MOR_LOCK)))
		return ASS_STATUS_WRITE_PROTECTED;
	if (known == ASS_MOR_LOCK)
		return set_mor_lock(owner, &request);
	if (known == ASS_MOR)
		status = check_mor(owner, &request);
	else if (known == ASS_UNKNOWN)
		status = check_reserved_guids(owner, &request);
	else
		status = ASS_STATUS_SUCCESS;
	/* EDK2 writes SecureBoot as it starts. The value is worked out from the keys here. */
	if (known == ASS_SECURE_BOOT && !owner->ready && request.data_size == 1 &&
	    request.attributes == VARIABLE_ATTRIBUTE_BS_RT)
		return ASS_STATUS_SUCCESS;
	return status ? status : ass_owner_set(owner, &request);
}

uint32_t ass_replay_request(struct ass_owner *owner, const struct ass_policy_list *policy,
			    const void *request, size_t size)
{
	const struct ass_params_variable *params = request;

	/* Live appends have already been turned into whole values by the window writer. */
	if (size < sizeof(*params) || size > sizeof(*params) + ASS_MAX_VARIABLE ||
	    (params->attributes & EFI_VARIABLE_APPEND_WRITE) ||
	    (params->data_size ? !(params->attributes & EFI_VARIABLE_NON_VOLATILE) :
	     params->attributes != 0))
		return ASS_STATUS_INVALID_PARAMETER;
	return set_variable(owner, policy, request, size);
}

static uint32_t get_variable(struct ass_owner *owner, void *data, size_t size,
			     size_t *response)
{
	struct ass_params_variable *params = data;
	uint16_t *name = (void *)(params + 1);
	struct ass_var var;
	uint32_t status;

	if (size < sizeof(*params) || params->name_size != size - sizeof(*params) ||
	    !ass_name_valid(name, params->name_size) || !name[0])
		return ASS_STATUS_INVALID_PARAMETER;
	status = ass_owner_get(owner, params->guid, name, params->name_size, &var);
	if (status)
		return status;
	if (owner->runtime && !(var.attributes & EFI_VARIABLE_RUNTIME_ACCESS))
		return ASS_STATUS_NOT_FOUND;

	/* The caller may offer more room than the mailbox has. */
	const size_t capacity = MIN(params->data_size, ASS_MAX_VARIABLE - params->name_size);

	params->attributes = var.attributes;
	params->data_size = var.data_size;
	*response = sizeof(*params);
	if (var.data_size > capacity)
		return ASS_STATUS_BUFFER_TOO_SMALL;
	memcpy((uint8_t *)name + params->name_size, var.data, var.data_size);
	*response += params->name_size + var.data_size;
	return ASS_STATUS_SUCCESS;
}

static uint32_t get_next_variable_name(struct ass_owner *owner, void *data, size_t size,
				       size_t *response)
{
	struct ass_params_next *params = data;
	void *name = params + 1;
	struct ass_var var;
	uint32_t status;

	if (size < sizeof(*params) || !ass_name_valid(name, size - sizeof(*params)) ||
	    params->name_size < size - sizeof(*params))
		return ASS_STATUS_INVALID_PARAMETER;
	status = ass_owner_next(owner, params->guid, name, size - sizeof(*params), &var);
	if (status)
		return status;

	/* The caller may offer more room than the mailbox has. */
	const size_t capacity = MIN(params->name_size, ASS_MAILBOX_SIZE -
				    sizeof(struct ass_mailbox) - sizeof(*params));

	params->name_size = var.name_size;
	*response = sizeof(*params);
	if (var.name_size > capacity)
		return ASS_STATUS_BUFFER_TOO_SMALL;
	memcpy(params->guid, var.guid, sizeof(params->guid));
	memcpy(name, var.name, var.name_size);
	*response += var.name_size;
	return ASS_STATUS_SUCCESS;
}

static uint32_t query_variable_info(struct ass_owner *owner, void *data, size_t size,
				    size_t *response)
{
	struct ass_params_query *params = data;

	if (size != sizeof(*params))
		return ASS_STATUS_INVALID_PARAMETER;
	const uint32_t status = ass_owner_query(owner, params->attributes, params);

	*response = status ? 0 : sizeof(*params);
	return status;
}

static uint32_t ready_to_boot(struct ass_owner *owner, bool ranges)
{
	const uint32_t sealed = seal_mor(owner);
	const uint32_t status = ass_owner_ready(owner);

	if (sealed)
		printk(BIOS_ERR, "ASS: cannot store the memory overwrite lock: 0x%x\n",
		       sealed);
	if (status)
		printk(BIOS_ERR, "ASS: cannot make room for the OS: 0x%x\n", status);
	if (ranges || CONFIG(SECURITY_FAIL_CLOSED))
		return sealed ? sealed : status;
	return ASS_STATUS_SUCCESS;
}

/* Do not replace the saved policy while either window still awaits replay. */
static uint32_t lock_store(struct ass_owner *owner, const struct ass_policy_list *policy,
			   uint8_t *copy, uint32_t status)
{
	_Static_assert(ASS_POLICY_PACKED_MAX_SIZE <= ASS_MAILBOX_SIZE,
		       "The phase request buffer must hold every policy");

	if (!owner->defer_writes) {
		for (size_t i = 0; !status && i < ASS_WINDOWS; i++)
			if (!ass_window_prepare(&owner->windows[i]))
				status = ASS_STATUS_DEVICE_ERROR;
		if (!status)
			status = ass_owner_keep_policy(owner, policy, copy);
	}

	owner->store_locked = ass_soc_lock_store();
	if (!owner->store_locked)
		return ASS_STATUS_DEVICE_ERROR;
	if (!status && !owner->defer_writes)
		for (size_t i = 0; i < ASS_WINDOWS; i++)
			owner->windows[i].ready = true;
	return status;
}

/*
 * Asking for RUNTIME first runs READY_TO_BOOT. Even a failed preparation must lock the
 * store, and the payload's later checks must see the same failure.
 */
static uint32_t set_phase(struct ass_owner *owner, const struct ass_policy_list *policy,
			  void *copy, size_t size)
{
	const struct ass_params_phase *params = copy;
	uint32_t status = ASS_STATUS_SUCCESS;

	if (size != sizeof(*params) || (params->phase != ASS_PHASE_READY_TO_BOOT &&
	    params->phase != ASS_PHASE_RUNTIME))
		return ASS_STATUS_INVALID_PARAMETER;

	/* The policy can now reuse the private copy of the phase request. */
	const bool runtime = params->phase == ASS_PHASE_RUNTIME;
	const bool ranges = CONFIG(ASS_FLASH_RANGES) && ass_soc_ranges_active();

	if (!owner->ready) {
		status = ready_to_boot(owner, ranges);
		if (ranges) {
			ass_soc_trace(0x10, runtime, 0);
			owner->lock_status = lock_store(owner, policy, copy, status);
			ass_soc_trace(0x11, owner->store_locked, owner->lock_status);
		}
	}
	if (runtime && !owner->runtime) {
		ass_owner_enter_runtime(owner);
		if (ranges) {
			const bool sealed = owner->store_locked && ass_soc_seal_flash();

			ass_soc_trace(0x12, sealed, 0);
			if (!sealed)
				ass_soc_reset();
		}
	}
	return ranges ? owner->lock_status : status;
}

enum cb_err ass_option(struct ass_owner *owner, const struct ass_policy_list *policy,
	const char *name, uint32_t *value, bool write)
{
	uint16_t wide[EFI_MAX_OPTION_NAME];
	const size_t length = strnlen(name, ARRAY_SIZE(wide));
	struct ass_var var;
	uint32_t status;

	if (!length || length == ARRAY_SIZE(wide))
		return CB_ERR_ARG;
	for (size_t i = 0; i <= length; i++)
		wide[i] = (uint8_t)name[i];

	const size_t name_size = (length + 1) * sizeof(wide[0]);

	status = ass_owner_get(owner, &efi_coreboot_nv_data_guid, wide, name_size, &var);
	if (status && status != ASS_STATUS_NOT_FOUND)
		return CB_EFI_ACCESS_ERROR;
	if (!write) {
		if (status)
			return CB_EFI_OPTION_NOT_FOUND;
		if (var.data_size != sizeof(*value))
			return CB_EFI_ACCESS_ERROR;
		memcpy(value, var.data, sizeof(*value));
		return CB_SUCCESS;
	}

	const struct ass_var request = {
		.guid = (const uint8_t *)&efi_coreboot_nv_data_guid, .name = wide,
		.name_size = name_size, .data = value, .data_size = sizeof(*value),
		.attributes = status ? VARIABLE_ATTRIBUTE_NV_BS_RT : var.attributes,
	};

	if (!(request.attributes & EFI_VARIABLE_NON_VOLATILE) ||
	    ass_policy_locks(policy, request.guid, wide) ||
	    ass_owner_set(owner, &request))
		return CB_EFI_ACCESS_ERROR;
	return CB_SUCCESS;
}

/*
 * The mailbox is ordinary RAM. A CPU that has not entered SMM yet, or a device
 * doing DMA, can change it while this runs. So read the header once, copy the
 * request into SMRAM and use only the copy.
 */
uint32_t ass_dispatch(struct ass_owner *owner, struct ass_policy_list *policy,
	const struct ass_capsule_service *capsule, struct ass_mailbox *mailbox, void *copy)
{
	const volatile struct ass_mailbox *header = mailbox;
	const uint32_t command = header->command;
	const size_t size = header->size;
	size_t response = 0, clear = size;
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
		status = set_variable(owner, policy, copy, size);
		if (CONFIG(ASS_FLASH_RANGES_ONE_BOOT) && status && owner->store_locked &&
		    size >= sizeof(struct ass_params_variable) + 4 * sizeof(uint16_t)) {
			const struct ass_params_variable *params = copy;
			const uint16_t *name = (const void *)(params + 1);

			if (params->name_size >= 4 * sizeof(*name))
				ass_soc_trace(0x20, status, name[0] | name[1] << 8 |
					      (uint32_t)name[2] << 16 | (uint32_t)name[3] << 24);
		}
		break;
	case ASS_CMD_QUERY_VARIABLE_INFO:
		status = query_variable_info(owner, copy, size, &response);
		break;
	case ASS_CMD_SET_PHASE:
		if (CONFIG(ASS_FLASH_RANGES) && !owner->ready)
			clear = ASS_MAILBOX_SIZE;
		status = set_phase(owner, policy, copy, size);
		break;
	case ASS_CMD_ADD_POLICY:
		/* ReadyToBoot ends the registration of policies. */
		status = owner->ready ? ASS_STATUS_WRITE_PROTECTED :
			ass_policy_add(policy, copy, size);
		break;
	case ASS_CMD_CAPSULE_INFO ... ASS_CMD_CAPSULE_CLOSE:
		status = capsule ? ass_capsule_dispatch(capsule->transaction, owner,
			capsule->platform, command, copy, size, capsule->image, &response) :
			ASS_STATUS_UNSUPPORTED;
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
	for (volatile uint8_t *p = copy; p < (uint8_t *)copy + MAX(clear, response); p++)
		*p = 0;
	return status;
}
