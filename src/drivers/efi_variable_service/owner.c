/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * The variables as SMM serves them. A write appends a record to the bank in use. When that
 * is full, the other bank takes a compacted copy, but only until the operating system starts.
 */

#include <console/console.h>
#include <drivers/efi/efivars.h>
#include <string.h>
#include <Guid/ImageAuthentication.h>

#include "ass_owner.h"
#include "ass_signature.h"

#if CONFIG(ASS_FLASH_RANGES)
#define ASS_POLICY_RECORD_MAX_SIZE \
	ALIGN_UP(sizeof(AUTHENTICATED_VARIABLE_HEADER) + sizeof(ASS_POLICY_VARIABLE_NAME) + \
		 ASS_POLICY_PACKED_MAX_SIZE, HEADER_ALIGNMENT)

_Static_assert(ASS_BANK_SIZE >= EFI_FV_PREFIX_SIZE + ASS_POLICY_RECORD_MAX_SIZE +
				ASS_BOOT_WINDOW_SIZE + ASS_RUNTIME_WINDOW_SIZE +
				ASS_OPTION_WINDOW_SIZE,
	       "SMMSTORE bank too small for ASS flash windows and saved policy");
#endif

/* Space kept free for the OS to write to until the next boot */
#define OS_VARIABLE_RESERVE (ASS_BANK_SIZE / 2)

static const uint8_t no_timestamp[16];

static uint32_t load(struct ass_owner *owner)
{
	if (ass_bank_find(&owner->region, &owner->bank) != CB_SUCCESS ||
	    ass_store_load(&owner->stored, &owner->bank.rdev) != CB_SUCCESS)
		return ASS_STATUS_DEVICE_ERROR;
	owner->failed = false;
	return ASS_STATUS_SUCCESS;
}

/* After a failed write, follow what the flash holds. */
static uint32_t settle(struct ass_owner *owner)
{
	if (!owner->failed)
		return ASS_STATUS_SUCCESS;
	/* From then on the flash lacks the changes in the windows. */
	return owner->store_locked ? ASS_STATUS_DEVICE_ERROR : load(owner);
}

/* Pack a store, leaving out one variable and adding another. Either may be NULL. */
static uint32_t rewrite(struct ass_owner *owner, struct ass_store *store,
			const struct ass_var *old, const struct ass_var *new)
{
	ass_store_compact(&owner->spare, store, old);
	if (new && !ass_store_add(&owner->spare, new))
		return ASS_STATUS_OUT_OF_RESOURCES;
	if (store == &owner->stored &&
	    ass_bank_write(&owner->region, !owner->bank.index, owner->bank.counter + 1,
			   owner->spare.bytes, &owner->bank) != CB_SUCCESS) {
		owner->failed = true;
		return ASS_STATUS_DEVICE_ERROR;
	}
	memcpy(store->bytes, owner->spare.bytes, store->size);
	store->used = owner->spare.used;
	store->clean = true;
	return ASS_STATUS_SUCCESS;
}

static struct ass_window *open_window(struct ass_owner *owner)
{
	return &owner->windows[owner->closed ? ASS_OPTION_WINDOW :
			       owner->runtime ? ASS_RUNTIME_WINDOW : ASS_BOOT_WINDOW];
}

/*
 * Replace old with new in RAM only, after adding the change to the window that is open. The
 * copy in RAM is then what the store will hold after the next boot has replayed the windows.
 */
static uint32_t replace_in_ram(struct ass_owner *owner, const struct ass_var *old,
			       const struct ass_var *new)
{
	struct ass_store *store = &owner->stored;
	const bool fits = store->clean && (!new || ass_store_fits(store, new));

	if (!fits) {
		ass_store_compact(&owner->spare, store, old);
		if (new && !ass_store_add(&owner->spare, new))
			return ASS_STATUS_OUT_OF_RESOURCES;
	}
	if (!owner->replay) {
		const struct ass_var gone = {
			.guid = old ? old->guid : NULL, .name = old ? old->name : NULL,
			.name_size = old ? old->name_size : 0,
		};
		const uint32_t status = ass_window_add(open_window(owner), new ? new : &gone);

		if (status == ASS_STATUS_DEVICE_ERROR)
			owner->unsure = true;
		if (status)
			return status;
	}
	owner->changed = true;
	if (!fits) {
		memcpy(store->bytes, owner->spare.bytes, store->size);
		store->used = owner->spare.used;
		store->clean = true;
		return ASS_STATUS_SUCCESS;
	}
	if (new)
		ass_store_add(store, new);
	if (old)
		ass_store_remove(store, old);
	return ASS_STATUS_SUCCESS;
}

/* Replace old with new. Either may be NULL. */
static uint32_t replace(struct ass_owner *owner, struct ass_store *store,
			const struct ass_var *old, const struct ass_var *new)
{
	if (CONFIG(ASS_FLASH_RANGES) && store == &owner->stored && owner->lock_status)
		return owner->lock_status;
	if (CONFIG(ASS_FLASH_RANGES) && store == &owner->stored &&
	    (owner->store_locked || owner->replay))
		return replace_in_ram(owner, old, new);
	if (!store->clean || (new && !ass_store_fits(store, new)))
		return owner->runtime ? ASS_STATUS_OUT_OF_RESOURCES :
			rewrite(owner, store, old, new);

	if (store == &owner->stored) {
		struct efi_new_record record;

		if (new)
			record = (struct efi_new_record) {
				.guid = new->guid, .name = new->name, .data = new->data,
				.timestamp = new->timestamp, .name_size = new->name_size,
				.data_size = new->data_size, .attributes = new->attributes,
			};
		if (efi_record_replace(&owner->bank.rdev, true,
				       old ? old->offset : EFI_NO_RECORD, store->used,
				       new ? &record : NULL) != CB_SUCCESS) {
			owner->failed = true;
			return ASS_STATUS_DEVICE_ERROR;
		}
	}
	if (new)
		ass_store_add(store, new);
	if (old)
		ass_store_remove(store, old);
	return ASS_STATUS_SUCCESS;
}

/*
 * The keys from CBFS are used until the payload changes one. A store from older firmware
 * has no CustomKeys. It keeps its keys if its PK, KEK or db has an entry that the same
 * variable in CBFS lacks. A KEK entry may also be in CBFS's db, because older payloads put
 * Microsoft's option ROM CA in KEK. The operating system updates dbx, so that says nothing.
 */
static bool standard_keys(const struct ass_owner *owner)
{
	struct ass_var var;

	if (!owner->keys[ASS_PK].size)
		return false;
	if (ass_store_find_known(&owner->stored, ASS_CUSTOM_KEYS, &var))
		return var.data_size != 1 || !*(const uint8_t *)var.data;
	for (enum ass_known i = ASS_PK; i <= ASS_DB; i++)
		if (ass_store_find_known(&owner->stored, i, &var) &&
		    !ass_signature_lists_known(var.data, var.data_size, &owner->keys[i],
					       i == ASS_KEK ? 2 : 1))
			return false;
	return true;
}

static bool find_key(const struct ass_owner *owner, enum ass_known key, struct ass_var *var)
{
	const struct ass_known_name *name = &ass_known_names[key];

	if (!standard_keys(owner))
		return ass_store_find_known(&owner->stored, key, var);
	if (key > ASS_DBX || !owner->keys[key].size)
		return false;
	*var = (struct ass_var) {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = owner->keys[key].data,
		.data_size = owner->keys[key].size, .timestamp = no_timestamp,
		.attributes = ASS_KEY_ATTRIBUTES,
	};
	return true;
}

static uint32_t set_custom_keys(struct ass_owner *owner, uint8_t value)
{
	const struct ass_known_name *name = &ass_known_names[ASS_CUSTOM_KEYS];
	const struct ass_var new = {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = &value, .data_size = sizeof(value),
		.timestamp = no_timestamp,
		.attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS,
	};
	struct ass_var old;
	const bool exists = ass_store_find_known(&owner->stored, ASS_CUSTOM_KEYS, &old);

	if (exists && old.data_size == 1 && *(const uint8_t *)old.data == value)
		return ASS_STATUS_SUCCESS;
	return replace(owner, &owner->stored, exists ? &old : NULL, &new);
}

/* Store a copy of the keys from CBFS, so that the payload can change them. */
static uint32_t take_keys(struct ass_owner *owner)
{
	struct ass_var key, old;
	uint32_t status;

	for (enum ass_known i = ASS_PK; i <= ASS_DBX; i++) {
		if (!find_key(owner, i, &key))
			continue;
		status = replace(owner, &owner->stored,
				 ass_store_find_known(&owner->stored, i, &old) ? &old : NULL, &key);
		if (status)
			return status;
	}
	return set_custom_keys(owner, 1);
}

/* Go back to the keys from CBFS. CustomKeys goes first, so that a power cut finishes it. */
static uint32_t drop_keys(struct ass_owner *owner)
{
	struct ass_var key;
	uint32_t status = set_custom_keys(owner, 0);

	for (enum ass_known i = ASS_PK; !status && i <= ASS_DBT; i++)
		if (ass_store_find_known(&owner->stored, i, &key))
			status = replace(owner, &owner->stored, &key, NULL);
	return status;
}

uint32_t ass_owner_open(struct ass_owner *owner)
{
	uint32_t status;

	if (region_device_sz(&owner->region) != 2 * ASS_BANK_SIZE)
		return ASS_STATUS_INVALID_PARAMETER;
	ass_store_init(&owner->stored, owner->stored_bytes, sizeof(owner->stored_bytes));
	ass_store_init(&owner->temporary, owner->temporary_bytes,
		       sizeof(owner->temporary_bytes));
	ass_store_init(&owner->spare, owner->spare_bytes, sizeof(owner->spare_bytes));
	for (enum ass_known i = ASS_PK; i <= ASS_DBX; i++) {
		if (owner->keys[i].size && !ass_signature_lists_valid(owner->keys[i].data,
						owner->keys[i].size, i == ASS_PK)) {
			printk(BIOS_ERR, "ASS: %s in CBFS is not a signature list\n", i == ASS_PK ?
			       "PK" : i == ASS_KEK ? "KEK" : i == ASS_DB ? "db" : "dbx");
			owner->keys[i].size = 0;
		}
	}
	status = load(owner);
	/* Replay has no CBFS keys and must leave key enrollment to the SMM owner. */
	if (status || owner->replay || owner->defer_writes)
		return status;
	if (!owner->keys[ASS_PK].size) {
		/* Without keys in CBFS, a CustomKeys left from them would stop the payload's own */
		struct ass_var var;

		if (ass_store_find_known(&owner->stored, ASS_CUSTOM_KEYS, &var) &&
		    replace(owner, &owner->stored, &var, NULL))
			printk(BIOS_WARNING, "ASS: CustomKeys was not removed\n");
		return settle(owner);
	}
	if (standard_keys(owner) ? drop_keys(owner) : set_custom_keys(owner, 1))
		printk(BIOS_WARNING, "ASS: the stored Secure Boot keys were not settled\n");
	return settle(owner);
}

uint32_t ass_owner_write_replay(struct ass_owner *owner)
{
	return rewrite(owner, &owner->stored, NULL, NULL);
}

static size_t free_space(const struct ass_store *store, bool after_rewrite)
{
	size_t offset = 0, used = EFI_FV_PREFIX_SIZE, size;
	struct ass_var var;

	if (!after_rewrite)
		return store->clean ? store->size - store->used : 0;
	while (ass_store_next(store, &offset, &var))
		if (efi_variable_record_bounds(sizeof(AUTHENTICATED_VARIABLE_HEADER),
					       var.name_size, var.data_size, &size))
			used += size;
	return store->size - used;
}

uint32_t ass_owner_keep_policy(struct ass_owner *owner, const struct ass_policy_list *policy,
			       uint8_t *buffer)
{
	const struct ass_known_name *name = &ass_known_names[ASS_LOCKED_NAMES];
	const struct ass_var new = {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = buffer,
		.data_size = ass_policy_pack(policy, buffer, ASS_MAILBOX_SIZE),
		.timestamp = no_timestamp,
		.attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS,
	};
	struct ass_var old;
	const bool exists = ass_store_find_known(&owner->stored, ASS_LOCKED_NAMES, &old);

	if (!new.data_size)
		return ASS_STATUS_OUT_OF_RESOURCES;
	if (exists && old.data_size == new.data_size &&
	    !memcmp(old.data, new.data, new.data_size))
		return ASS_STATUS_SUCCESS;
	return replace(owner, &owner->stored, exists ? &old : NULL, &new);
}

uint32_t ass_owner_ready(struct ass_owner *owner)
{
	struct ass_store *store = &owner->stored;
	uint32_t status = settle(owner);

	owner->ready = true;
	if (status || owner->defer_writes)
		return status;
	if (store->clean && (free_space(store, false) >= OS_VARIABLE_RESERVE ||
			     free_space(store, true) == free_space(store, false)))
		return ASS_STATUS_SUCCESS;
	return rewrite(owner, store, NULL, NULL);
}

static bool secure_boot(const struct ass_owner *owner)
{
	struct ass_var var;

	if (owner->runtime)
		return owner->secure_boot;
	if (!find_key(owner, ASS_PK, &var))
		return false;
	return !ass_store_find_known(&owner->stored, ASS_SECURE_BOOT_ENABLE, &var) ||
		var.data_size != 1 || *(const uint8_t *)var.data;
}

void ass_owner_enter_runtime(struct ass_owner *owner)
{
	settle(owner);
	owner->secure_boot = secure_boot(owner);
	owner->ready = true;
	owner->runtime = true;
}

/*
 * The payload's driver and SMM then fill their windows without knowing what the other adds,
 * so the store must have room for both. Otherwise ASS keeps serving and checks each change.
 */
uint32_t ass_owner_close(struct ass_owner *owner)
{
	const struct ass_window *window = &owner->windows[ASS_RUNTIME_WINDOW];
	const size_t reserve = region_device_sz(&window->region) +
		region_device_sz(&owner->windows[ASS_OPTION_WINDOW].region);

	if (!owner->runtime || !owner->store_locked || !window->ready ||
	    window->cursor.index || owner->unsure)
		return ASS_STATUS_WRITE_PROTECTED;
	if (free_space(&owner->stored, true) < reserve)
		return ASS_STATUS_OUT_OF_RESOURCES;
	owner->closed = true;
	return ASS_STATUS_SUCCESS;
}

/* The value of a derived variable, in static memory */
static void derive(const struct ass_owner *owner, enum ass_known known, struct ass_var *var)
{
	static const EFI_GUID signature_support[] = {
		EFI_CERT_SHA1_GUID, EFI_CERT_SHA256_GUID, EFI_CERT_SHA384_GUID,
		EFI_CERT_SHA512_GUID, EFI_CERT_RSA2048_GUID, EFI_CERT_X509_GUID,
	};
	static const uint8_t flags[] = { 0, 1 };
	const struct ass_known_name *name = &ass_known_names[known];
	struct ass_var key;
	bool flag = false;

	*var = (struct ass_var) {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .attributes = VARIABLE_ATTRIBUTE_BS_RT,
	};
	if (known == ASS_SIGNATURE_SUPPORT) {
		var->data = signature_support;
		var->data_size = sizeof(signature_support);
		return;
	}
	if (known == ASS_SETUP_MODE) {
		flag = !find_key(owner, ASS_PK, &key);
	} else if (known == ASS_SECURE_BOOT) {
		flag = secure_boot(owner);
	} else if (known == ASS_VENDOR_KEYS) {
		flag = standard_keys(owner);
	} else if (known == ASS_CUSTOM_MODE) {
		flag = owner->custom_mode;
		var->attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS;
	}
	var->data = &flags[flag];
	var->data_size = 1;
}

static bool find(struct ass_owner *owner, const void *guid, const void *name,
		 size_t name_size, struct ass_var *var, struct ass_store **store)
{
	*store = &owner->stored;
	if (ass_store_find(*store, guid, name, name_size, var))
		return true;
	*store = &owner->temporary;
	return ass_store_find(*store, guid, name, name_size, var);
}

uint32_t ass_owner_get(struct ass_owner *owner, const void *guid, const void *name,
		       size_t name_size, struct ass_var *var)
{
	const enum ass_known known = ass_identify(guid, name, name_size);
	const uint32_t status = settle(owner);
	struct ass_store *store;

	if (status)
		return status;
	if (known == ASS_LOCKED_NAMES)
		return ASS_STATUS_NOT_FOUND;
	if (ass_is_derived(known))
		derive(owner, known, var);
	else if (ass_is_key(known) && standard_keys(owner))
		return find_key(owner, known, var) ? ASS_STATUS_SUCCESS : ASS_STATUS_NOT_FOUND;
	else if (!find(owner, guid, name, name_size, var, &store))
		return ASS_STATUS_NOT_FOUND;
	return ASS_STATUS_SUCCESS;
}

uint32_t ass_owner_next(struct ass_owner *owner, const void *guid, const void *name,
			size_t name_size, struct ass_var *var)
{
	const struct ass_store *stores[] = { &owner->stored, &owner->temporary };
	const uint32_t status = settle(owner);
	const bool standard = standard_keys(owner);
	bool found = name_size == sizeof(uint16_t);
	size_t i = standard ? ASS_PK : ASS_SETUP_MODE, offset = 0;
	enum ass_known known;

	if (status)
		return status;
	/* The keys from CBFS, the derived variables, then the stores. */
	while (i <= ASS_CUSTOM_MODE + ARRAY_SIZE(stores)) {
		if (ass_is_key(i)) {
			if (!find_key(owner, i++, var))
				continue;
		} else if (i <= ASS_CUSTOM_MODE) {
			derive(owner, i++, var);
		} else if (!ass_store_next(stores[i - ASS_CUSTOM_MODE - 1], &offset, var)) {
			offset = 0;
			i++;
			continue;
		} else {
			known = ass_identify(var->guid, var->name, var->name_size);
			if (ass_is_derived(known) || known == ASS_LOCKED_NAMES ||
			    (standard && ass_is_key(known)))
				continue;
		}
		if (owner->runtime && !(var->attributes & EFI_VARIABLE_RUNTIME_ACCESS))
			continue;
		if (found)
			return ASS_STATUS_SUCCESS;
		found = var->name_size == name_size && !memcmp(var->guid, guid, 16) &&
			!memcmp(var->name, name, name_size);
	}
	return found ? ASS_STATUS_NOT_FOUND : ASS_STATUS_INVALID_PARAMETER;
}

uint32_t ass_owner_query(struct ass_owner *owner, uint32_t attributes,
			 struct ass_params_query *result)
{
	const struct ass_store *store = attributes & EFI_VARIABLE_NON_VOLATILE ?
		&owner->stored : &owner->temporary;
	const uint32_t status = settle(owner);
	size_t available;

	if (status)
		return status;
	if (attributes & ~ASS_ATTR_SUPPORTED)
		return ASS_STATUS_UNSUPPORTED;
	if (!(attributes & EFI_VARIABLE_BOOTSERVICE_ACCESS) ||
	    (owner->runtime && !(attributes & EFI_VARIABLE_RUNTIME_ACCESS)))
		return ASS_STATUS_INVALID_PARAMETER;

	if (CONFIG(ASS_FLASH_RANGES) && store == &owner->stored &&
	    (owner->store_locked || owner->lock_status)) {
		const struct ass_window *window = open_window(owner);

		available = MIN(ass_window_free(window), free_space(store, true));
		result->maximum_storage = region_device_sz(&window->region);
	} else {
		available = free_space(store, !owner->runtime);
		result->maximum_storage = store->size - EFI_FV_PREFIX_SIZE;
	}
	if (store == &owner->stored && owner->defer_writes)
		available = 0;
	result->remaining_storage = available;
	result->maximum_variable = MIN(ASS_MAX_DATA_SIZE, available -
		MIN(available, sizeof(AUTHENTICATED_VARIABLE_HEADER)));
	return ASS_STATUS_SUCCESS;
}

static uint32_t set_key(struct ass_owner *owner, enum ass_known key,
			const struct ass_var *request)
{
	struct ass_store *store = &owner->stored;
	const struct ass_known_name *name;
	struct ass_signed update;
	struct ass_var pk, old, new, enable;
	const uint8_t on = 1;
	bool enable_exists, taken = false;
	uint32_t status;

	/* Only the payload can change keys, in Setup Mode or Custom Mode, until ReadyToBoot */
	if (owner->ready || (!owner->custom_mode && find_key(owner, ASS_PK, &pk)))
		return ASS_STATUS_SECURITY_VIOLATION;

	bool exists = find_key(owner, key, &old);
	status = ass_key_check(key, request->attributes, request->data, request->data_size,
			       &update);
	if (status)
		return status;
	if (owner->defer_writes)
		return ASS_STATUS_DEVICE_ERROR;
	if (!update.payload.size) {
		if (request->attributes & EFI_VARIABLE_APPEND_WRITE)
			return ASS_STATUS_SUCCESS;
		if (!exists)
			return ASS_STATUS_NOT_FOUND;
	}
	if (standard_keys(owner)) {
		status = take_keys(owner);
		if (status)
			return status;
		exists = ass_store_find_known(store, key, &old);
		taken = true;
	}

	status = ass_key_result(exists ? &old : NULL, key, request->attributes, &update,
				owner->value, &new);
	if (status)
		goto unchanged;
	if (exists && new.data_size == old.data_size &&
	    !memcmp(new.data, old.data, new.data_size) &&
	    !ass_timestamp_compare(new.timestamp, old.timestamp))
		goto unchanged;
	enable_exists = ass_store_find_known(store, ASS_SECURE_BOOT_ENABLE, &enable);

	if (key == ASS_PK && !new.data_size && enable_exists) {
		/* The next platform key turns Secure Boot on again. */
		status = replace(owner, store, &enable, NULL);
		if (status)
			goto unchanged;
		ass_store_find_known(store, key, &old);
	}
	status = replace(owner, store, exists ? &old : NULL, new.data_size ? &new : NULL);
	if (status)
		goto unchanged;
	if (key != ASS_PK || !new.data_size || enable_exists)
		return ASS_STATUS_SUCCESS;

	/* A missing SecureBootEnable means the same, but firmware menus expect to find it. */
	name = &ass_known_names[ASS_SECURE_BOOT_ENABLE];
	new = (struct ass_var) {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = &on, .data_size = sizeof(on),
		.timestamp = no_timestamp, .attributes = EFI_VARIABLE_NON_VOLATILE |
							 EFI_VARIABLE_BOOTSERVICE_ACCESS,
	};
	if (replace(owner, store, NULL, &new))
		printk(BIOS_WARNING, "ASS: SecureBootEnable was not stored\n");
	return ASS_STATUS_SUCCESS;

unchanged:
	/* Keys taken from CBFS for a write that changed nothing go back to CBFS */
	if (taken && !owner->failed && drop_keys(owner))
		printk(BIOS_WARNING, "ASS: the stored Secure Boot keys were not settled\n");
	return status;
}

/* The two switches of the firmware's Secure Boot menu. */
static uint32_t check_switch(const struct ass_owner *owner, const struct ass_var *request)
{
	if (owner->ready)
		return ASS_STATUS_SECURITY_VIOLATION;
	if (request->attributes != (EFI_VARIABLE_NON_VOLATILE |
				    EFI_VARIABLE_BOOTSERVICE_ACCESS) ||
	    request->data_size != 1 || *(const uint8_t *)request->data > 1)
		return ASS_STATUS_INVALID_PARAMETER;
	return ASS_STATUS_SUCCESS;
}

static uint32_t set_ordinary(struct ass_owner *owner, const struct ass_var *request,
			     bool firmware)
{
	const uint32_t access = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
	const bool append = request->attributes & EFI_VARIABLE_APPEND_WRITE;
	const bool delete = !(request->attributes & access) ||
		(!request->data_size && !append);
	struct ass_var old, new = *request;
	struct ass_store *store;
	const bool exists = find(owner, request->guid, request->name, request->name_size,
				 &old, &store);

	if (request->attributes & EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS)
		return ASS_STATUS_UNSUPPORTED;
	new.attributes &= ~EFI_VARIABLE_APPEND_WRITE;
	new.timestamp = no_timestamp;
	if (exists) {
		if (old.attributes & EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS)
			return ASS_STATUS_WRITE_PROTECTED;
		if (owner->runtime && !firmware &&
		    (store == &owner->temporary ||
		     !(old.attributes & EFI_VARIABLE_RUNTIME_ACCESS)))
			return ASS_STATUS_WRITE_PROTECTED;
		if (!delete && new.attributes != old.attributes)
			return ASS_STATUS_INVALID_PARAMETER;
	} else {
		if (delete)
			return owner->unsure ? ASS_STATUS_DEVICE_ERROR : ASS_STATUS_NOT_FOUND;
		if (owner->runtime && !firmware &&
		    (new.attributes & VARIABLE_ATTRIBUTE_NV_BS_RT) != VARIABLE_ATTRIBUTE_NV_BS_RT)
			return ASS_STATUS_INVALID_PARAMETER;
		store = new.attributes & EFI_VARIABLE_NON_VOLATILE ?
			&owner->stored : &owner->temporary;
	}
	if (store == &owner->stored && owner->defer_writes)
		return ASS_STATUS_DEVICE_ERROR;
	if (delete)
		return replace(owner, store, &old, NULL);

	if (append) {
		if (!new.data_size)
			return ASS_STATUS_SUCCESS;
		if (exists) {
			if (old.data_size > sizeof(owner->value) ||
			    new.data_size > sizeof(owner->value) - old.data_size ||
			    /* The result must still fit in the mailbox to be read. */
			    new.name_size + old.data_size + new.data_size > ASS_MAX_VARIABLE)
				return ASS_STATUS_OUT_OF_RESOURCES;
			memcpy(owner->value, old.data, old.data_size);
			memcpy(owner->value + old.data_size, new.data, new.data_size);
			new.data = owner->value;
			new.data_size += old.data_size;
		}
	}
	if (exists && !owner->unsure && new.data_size == old.data_size &&
	    !memcmp(new.data, old.data, new.data_size))
		return ASS_STATUS_SUCCESS;
	return replace(owner, store, exists ? &old : NULL, &new);
}

uint32_t ass_owner_set(struct ass_owner *owner, const struct ass_var *request, bool firmware)
{
	const uint32_t attributes = request->attributes;
	const enum ass_known known = ass_identify(request->guid, request->name,
						  request->name_size);
	uint32_t status = settle(owner);

	if (status)
		return status;
	if (attributes & EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS)
		return ASS_STATUS_UNSUPPORTED;
	if ((attributes & ~ASS_ATTR_SUPPORTED) ||
	    request->data_size > ASS_MAX_DATA_SIZE ||
	    ((attributes & EFI_VARIABLE_RUNTIME_ACCESS) &&
	     !(attributes & EFI_VARIABLE_BOOTSERVICE_ACCESS)) ||
	    (attributes & VARIABLE_ATTRIBUTE_NV_BS_RT) == EFI_VARIABLE_NON_VOLATILE)
		return ASS_STATUS_INVALID_PARAMETER;
	if (ass_is_key(known))
		return set_key(owner, known, request);
	if (known == ASS_CUSTOM_KEYS && !owner->keys[ASS_PK].size)
		return ASS_STATUS_UNSUPPORTED;
	if (known == ASS_CUSTOM_MODE || known == ASS_SECURE_BOOT_ENABLE ||
	    known == ASS_CUSTOM_KEYS) {
		status = check_switch(owner, request);
		if (status)
			return status;
	}
	if (known == ASS_CUSTOM_MODE) {
		owner->custom_mode = *(const uint8_t *)request->data;
		return ASS_STATUS_SUCCESS;
	}
	if (known == ASS_CUSTOM_KEYS) {
		if (owner->defer_writes)
			return ASS_STATUS_DEVICE_ERROR;
		if (!*(const uint8_t *)request->data)
			return drop_keys(owner);
		return standard_keys(owner) ? take_keys(owner) : ASS_STATUS_SUCCESS;
	}
	if (ass_is_derived(known))
		return ASS_STATUS_WRITE_PROTECTED;
	return set_ordinary(owner, request, firmware);
}
