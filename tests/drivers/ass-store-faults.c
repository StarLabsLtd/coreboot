/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/authvar_owner.h>
#include <boot/authvar_policy.h>
#include <boot/payload_mm_authvar_authority.h>
#include <boot/payload_mm_authvar_ftw.h>
#include <boot/payload_mm_authvar_private_trust.h>
#include <boot/payload_mm_authvar_signature_db.h>
#include <boot/payload_mm_authvar_trust_store.h>
#include <commonlib/authvar_service.h>
#include <commonlib/payload_mm_authvar_fv.h>
#include <efi_variable_service.h>
#include <mbedtls/constant_time.h>
#include <string.h>
#include <tests/test.h>

#include "native_capsule.h"
#include "native_capsule_source.h"
#include "native_media.h"
#include "native_variables.h"
#include "payload_mm_authvar_private_binding.h"
#include "wire.h"

#define FLASH_SIZE 0x10000
#define BLOCK_SIZE 0x1000
#define NV_BS \
	(PAYLOAD_MM_AUTHVAR_ATTR_NON_VOLATILE | PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS)

static uint8_t flash[FLASH_SIZE], damaged[FLASH_SIZE], newer[FLASH_SIZE];
static _Alignas(16) uint8_t arena[0x100000];
static struct region_device root, device;
static struct ass_native_store store;
static struct ass_native_store_memory memory;
static size_t fail_offset = SIZE_MAX;
static bool persistent, tripped;
static const uint16_t name[] = u"Fixture";
static const uint8_t guid[16] = { 1, 2, 3, 4 };
/* Signatures are refused unless a test accepts every one of them. */
static bool accept_signatures;

/* Key enrolment by presence verifies no signature, so the crypto is stubbed. */
enum payload_mm_verify_status payload_mm_authvar_signature_db_validate(
	struct payload_mm_crypto_owner *owner, const void *data, size_t size,
	enum payload_mm_authvar_signature_db_profile profile)
{
	return PAYLOAD_MM_VERIFY_OK;
}

enum payload_mm_verify_status payload_mm_cms_verify_detached_untrusted(
	struct payload_mm_crypto_owner *owner, const struct payload_mm_crypto_span *signed_data,
	const struct payload_mm_crypto_span *content, size_t content_count,
	struct payload_mm_cms_verified_signer *verified)
{
	return accept_signatures ? PAYLOAD_MM_VERIFY_OK : PAYLOAD_MM_VERIFY_REJECTED;
}

enum payload_mm_verify_status payload_mm_authvar_signature_db_filter_append(
	struct payload_mm_crypto_owner *owner, const void *current, size_t current_size,
	const void *append, size_t append_size, void *output, size_t output_capacity,
	size_t *output_size)
{
	fail();
	return PAYLOAD_MM_VERIFY_INVALID;
}

enum payload_mm_verify_status payload_mm_authvar_trust_store_verify(
	struct payload_mm_crypto_owner *owner, const struct payload_mm_crypto_span *signed_data,
	const struct payload_mm_cms_verified_signer *signer,
	const struct payload_mm_authvar_store_index *index,
	enum payload_mm_authvar_target target)
{
	fail();
	return PAYLOAD_MM_VERIFY_INVALID;
}

enum payload_mm_verify_status payload_mm_authvar_private_trust_verify(
	struct payload_mm_crypto_owner *owner,
	const struct payload_mm_cms_verified_signer *signer,
	const struct payload_mm_authvar_policy_request *request,
	const struct payload_mm_authvar_store_index *index,
	const struct payload_mm_authvar_store_entry *certdb, bool existing, bool has_payload,
	struct payload_mm_authvar_private_binding *binding)
{
	assert_true(accept_signatures);
	binding->size = 32;
	memset(binding->digest, 0x5a, binding->size);
	return PAYLOAD_MM_VERIFY_OK;
}

bool payload_mm_crypto_abort(struct payload_mm_crypto_owner *owner)
{
	fail();
	return false;
}

bool payload_mm_crypto_idle(void)
{
	assert_true(accept_signatures);
	return true;
}

bool payload_mm_crypto_owner_is_clean(const struct payload_mm_crypto_owner *owner)
{
	assert_true(accept_signatures);
	return true;
}

/* The fixture sends no capsule requests. */
uint32_t ass_native_capsule_dispatch(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, struct authvar_owner *owner,
	const struct ass_capsule_platform *platform,
	void *message, size_t size, uint8_t *image, size_t *response_size)
{
	fail();
	return 0;
}

/* The fixture only counts the times a notification abandons the capsule. */
static unsigned int capsule_closes;

void ass_native_capsule_close(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source)
{
	capsule_closes++;
}

int mbedtls_ct_memcmp(const void *a, const void *b, size_t n)
{
	return memcmp(a, b, n);
}

bool efi_variable_service_flash_allowed(void)
{
	return true;
}

bool efi_variable_service_spi_begin(struct efi_variable_service_spi_window *window)
{
	return true;
}

bool efi_variable_service_spi_end(const struct efi_variable_service_spi_window *window)
{
	return true;
}

/* The write at fail_offset leaves the first half of its change in the flash. */
static bool fault(size_t offset)
{
	tripped |= offset == fail_offset;
	if (!tripped || (!persistent && offset != fail_offset))
		return false;
	fail_offset = SIZE_MAX;
	tripped = persistent;
	return true;
}

static ssize_t read_flash(const struct region_device *rdev, void *data, size_t offset,
	size_t size)
{
	memcpy(data, flash + offset, size);
	return size;
}

static ssize_t write_flash(const struct region_device *rdev, const void *data,
			   size_t offset, size_t size)
{
	const bool failing = fault(offset);

	for (size_t i = 0; i < (failing ? size / 2 : size); i++)
		flash[offset + i] &= ((const uint8_t *)data)[i];
	return failing ? -1 : size;
}

static ssize_t erase_flash(const struct region_device *rdev, size_t offset, size_t size)
{
	const bool failing = fault(offset);

	memset(flash + offset, 0xff, failing ? size / 2 : size);
	return failing ? -1 : size;
}

static const struct region_device_ops ops = {
	.readat = read_flash,
	.writeat = write_flash,
	.eraseat = erase_flash,
};

static uint64_t open_store(bool tolerate_faults)
{
	memset(arena, 0, sizeof(arena));
	assert_true(ass_native_store_layout(&store, &memory, arena, sizeof(arena),
					    FLASH_SIZE, BLOCK_SIZE));
	store.media.tolerate_faults = tolerate_faults;
	return ass_native_store_open(&store, memory.owner, &device, memory.scratch,
				     memory.workspace, memory.workspace_size, 0x10000);
}

static uint64_t set_value(uint8_t value)
{
	return authvar_owner_set(memory.owner, name, guid, NV_BS, 1, &value, false);
}

static uint64_t get_value(uint8_t *value)
{
	size_t size = 1;

	return authvar_owner_get(memory.owner, name, guid, NULL, &size, value);
}

static void assert_value(uint8_t expected)
{
	uint8_t value = 0;

	assert_int_equal(get_value(&value), 0);
	assert_int_equal(value, expected);
}

/* A 20000 byte value fills most of the store, so the next one reclaims it. */
static uint64_t set_big(uint8_t fill)
{
	static uint8_t data[20000];

	memset(data, fill, sizeof(data));
	return authvar_owner_set(memory.owner, name, guid, NV_BS, sizeof(data), data, false);
}

static void assert_big(uint8_t fill)
{
	static uint8_t data[20000], expected[20000];
	size_t size = sizeof(data);

	memset(expected, fill, sizeof(expected));
	assert_int_equal(authvar_owner_get(memory.owner, name, guid, NULL, &size, data), 0);
	assert_int_equal(size, sizeof(data));
	assert_memory_equal(data, expected, sizeof(data));
}

static void assert_flash_is_view(void)
{
	const struct authvar_media *media = &store.media;

	assert_memory_equal(flash + media->plan.fv_header_size, memory.owner->index.store,
			    media->store_size);
}

static void assert_clean_flash(void)
{
	struct payload_mm_authvar_ftw_plan plan;

	assert_int_equal(payload_mm_authvar_ftw_plan(flash, FLASH_SIZE, BLOCK_SIZE, &plan),
			 CB_SUCCESS);
	assert_int_equal(plan.action, PAYLOAD_MM_AUTHVAR_FTW_CLEAN);
}

/* Fail the record written at the end of the store, after its marker. */
static void fail_next_append(void)
{
	fail_offset = store.media.plan.fv_header_size + memory.owner->index.used_size;
}

static int setup(void **unused)
{
	region_device_init(&root, &ops, 0, sizeof(flash));
	assert_int_equal(rdev_chain(&device, &root, 0, sizeof(flash)), 0);
	memset(flash, 0xff, sizeof(flash));
	fail_offset = SIZE_MAX;
	persistent = tripped = accept_signatures = false;
	assert_int_equal(open_store(true), 0);
	assert_int_equal(set_value(1), 0);
	return 0;
}

static void discard_unusable_workspace(void **unused)
{
	struct payload_mm_authvar_fv_geometry geometry;

	assert_true(payload_mm_authvar_fv_geometry(&geometry, FLASH_SIZE, BLOCK_SIZE));
	memset(flash + geometry.working_offset, 0, PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE);
	memcpy(damaged, flash, sizeof(flash));

	assert_true(open_store(false) & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));

	assert_int_equal(open_store(true), 0);
	assert_value(1);
	assert_clean_flash();
}

/* Tear a store rewrite while its primary is half programmed, then refuse all writes. */
static void tear_rewrite(void)
{
	assert_int_equal(set_big(1), 0);
	fail_offset = 3 * BLOCK_SIZE;
	persistent = true;
	assert_true(set_big(2) & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT);
	fail_offset = SIZE_MAX;
	persistent = tripped = false;
}

static void latch_when_journal_cannot_be_settled(void **unused)
{
	uint8_t value;

	tear_rewrite();
	assert_int_equal(get_value(&value), PAYLOAD_MM_AUTHVAR_STATUS_DEVICE_ERROR);
}

/* The interrupted rewrite leaves the spare as the only complete store. */
static void keep_spare_that_may_be_the_only_store(void **unused)
{
	struct payload_mm_authvar_fv_geometry geometry;
	struct payload_mm_authvar_ftw_plan plan;

	assert_true(payload_mm_authvar_fv_geometry(&geometry, FLASH_SIZE, BLOCK_SIZE));
	tear_rewrite();
	memcpy(damaged, flash, sizeof(flash));

	/* The journal replays the spare. */
	assert_int_equal(open_store(true), 0);
	assert_big(2);
	memcpy(flash, damaged, sizeof(flash));

	/* A journal record that does not describe the store must leave the spare alone. */
	assert_int_equal(payload_mm_authvar_ftw_plan(flash, FLASH_SIZE, BLOCK_SIZE, &plan),
			 CB_SUCCESS);
	flash[geometry.working_offset + plan.queue_offset +
	      PAYLOAD_MM_AUTHVAR_FTW_WRITE_HEADER_SIZE + 24] = 0;
	memcpy(damaged, flash, sizeof(flash));
	assert_true(open_store(true) & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));
}

/* With no valid workspace, a spare that holds a store must not be erased. */
static void keep_spare_when_no_workspace_is_valid(void **unused)
{
	struct payload_mm_authvar_fv_geometry geometry;

	assert_true(payload_mm_authvar_fv_geometry(&geometry, FLASH_SIZE, BLOCK_SIZE));
	memcpy(flash + geometry.spare_offset, flash + geometry.variable_offset,
	       geometry.variable_size);
	memset(flash + geometry.working_offset, 0, PAYLOAD_MM_AUTHVAR_FTW_WORK_HEADER_SIZE);
	memcpy(damaged, flash, sizeof(flash));
	assert_true(open_store(true) & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));
}

static void failed_commit_keeps_old_value(void **unused)
{
	memcpy(damaged, flash, sizeof(flash));
	fail_next_append();
	assert_true(set_value(2) & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT);
	assert_memory_not_equal(flash, damaged, sizeof(flash));
	assert_value(1);
	assert_flash_is_view();

	/* A power cut after the failure. */
	memcpy(damaged, flash, sizeof(flash));
	assert_int_equal(open_store(true), 0);
	assert_value(1);
	assert_clean_flash();

	memcpy(flash, damaged, sizeof(flash));
	assert_int_equal(open_store(true), 0);
	assert_int_equal(set_value(3), 0);
	assert_value(3);
	assert_flash_is_view();
}

/* A refused write that programmed nothing leaves the durable store readable. */
static void refused_write_keeps_reading(void **unused)
{
	const struct payload_mm_authvar_store_entry *entry = payload_mm_authvar_store_find(
		&memory.owner->index, guid, name, sizeof(name));

	memcpy(damaged, flash, sizeof(flash));
	fail_offset = store.media.plan.fv_header_size + entry->record_offset + 2;
	persistent = true;
	assert_true(set_value(2) & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));
	assert_value(1);
}

/* A store another writer has already updated is not overwritten by our view. */
static void newer_flash_is_not_overwritten(void **unused)
{
	memcpy(damaged, flash, sizeof(flash));
	assert_int_equal(set_value(2), 0);
	memcpy(newer, flash, sizeof(flash));

	memcpy(flash, damaged, sizeof(flash));
	assert_int_equal(open_store(true), 0);
	memcpy(flash, newer, sizeof(flash));
	assert_true(set_value(3) & PAYLOAD_MM_AUTHVAR_STATUS_ERROR_BIT);
	assert_memory_equal(flash, newer, sizeof(flash));
	assert_value(2);
	assert_flash_is_view();
}

/* Two interrupted EDK2 updates leave two older copies in transition, then the newest. */
static void edk2_transitions_are_stale(void **unused)
{
	const struct payload_mm_authvar_store_entry *entry = payload_mm_authvar_store_find(
		&memory.owner->index, guid, name, sizeof(name));
	uint8_t *first = flash + store.media.plan.fv_header_size + entry->record_offset;
	const size_t size = memory.owner->index.used_size - entry->record_offset;

	memcpy(first + size, first, size);
	memcpy(first + 2 * size, first, size);
	first[2] = first[size + 2] = PAYLOAD_MM_AUTHVAR_STATE_ADDED_IN_DELETED_TRANSITION;
	first[2 * size + entry->data_offset - entry->record_offset] = 3;
	assert_int_equal(open_store(true), 0);
	assert_value(3);

	uint8_t value;

	assert_int_equal(authvar_owner_set(memory.owner, name, guid, NV_BS, 0, NULL, false), 0);
	assert_int_equal(get_value(&value), PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND);
	assert_int_equal(open_store(true), 0);
	assert_int_equal(get_value(&value), PAYLOAD_MM_AUTHVAR_STATUS_NOT_FOUND);
}

/* An EDK2 reclaim can leave two added copies, and EDK2 reads the first one. */
static void edk2_reads_first_added_copy(void **unused)
{
	const struct payload_mm_authvar_store_entry *entry = payload_mm_authvar_store_find(
		&memory.owner->index, guid, name, sizeof(name));
	uint8_t *first = flash + store.media.plan.fv_header_size + entry->record_offset;
	const size_t size = memory.owner->index.used_size - entry->record_offset;

	memcpy(first + size, first, size);
	first[size + entry->data_offset - entry->record_offset] = 2;
	if (CONFIG(SECURITY_FAIL_CLOSED)) {
		assert_int_equal(open_store(true), PAYLOAD_MM_AUTHVAR_STATUS_VOLUME_CORRUPTED);
		return;
	}
	assert_int_equal(open_store(true), 0);
	assert_value(1);
	assert_int_equal(set_value(3), 0);
	assert_int_equal(open_store(true), 0);
	assert_value(3);
}

#define NV_BS_RT_AUTH (NV_BS | PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS | \
	PAYLOAD_MM_AUTHVAR_ATTR_TIME_AUTHENTICATED)
#define BS_RT \
	(PAYLOAD_MM_AUTHVAR_ATTR_BOOTSERVICE_ACCESS | PAYLOAD_MM_AUTHVAR_ATTR_RUNTIME_ACCESS)
#define BOOT_WINDOW_STATUS(status) ((uint32_t)(status) | (uint32_t)((status) >> 32 & BIT(31)))

static const EFI_GUID secure_boot_enable_guid = {
	0xf0a30bc7, 0xaf08, 0x4556, { 0x99, 0xc4, 0x00, 0x10, 0x09, 0xc9, 0x3a, 0x44 },
};
static const EFI_GUID custom_guid = {
	0xc076ec0c, 0x7028, 0x4399, { 0xa0, 0x72, 0x71, 0xee, 0x5c, 0x44, 0x8b, 0x9f },
};
static const EFI_GUID global_guid = {
	0x8be4df61, 0x93ca, 0x11d2, { 0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c },
};
static const uint16_t enable_name[] = u"SecureBootEnable";
static const uint16_t custom_name[] = u"CustomMode";
static const uint16_t secure_boot_name[] = u"SecureBoot";
static const uint16_t setup_mode_name[] = u"SetupMode";
static const uint16_t pk_name[] = u"PK";
/* A timestamp and PKCS#7 certificate header, then one payload byte. */
static const uint8_t pk_auth[] = {
	0xe8, 0x07, 1, 1, [16] = 24, [21] = 2, [22] = 0xf1, [23] = 0x0e,
	0x9d, 0xd2, 0xaf, 0x4a, 0xdf, 0x68, 0xee, 0x49,
	0x8a, 0xa9, 0x34, 0x7d, 0x37, 0x56, 0x65, 0xa7, [40] = 1,
};
static struct authvar_policy policy;
static enum ass_mm_phase phase;

static _Alignas(8) uint8_t wire_buffer[0x200];

static uint32_t dispatch(const EFI_GUID *guid, size_t size)
{
	struct mm_communication_header32 *wire = (void *)wire_buffer;

	wire->guid = *guid;
	wire->message_length = size;
	static struct ass_capsule_transaction transaction;
	static struct ass_capsule_source source;
	const struct ass_mm_capsule capsule = {
		.transaction = &transaction, .source = &source,
	};

	return ass_native_mm_dispatch(memory.owner, &policy, &phase, &capsule, wire,
				      sizeof(wire_buffer) - sizeof(*wire));
}

static uint32_t write_variable(const EFI_GUID *guid, const uint16_t *name, size_t name_size,
			       uint32_t attributes, const void *data, size_t size)
{
	static const EFI_GUID service = ASS_VARIABLE_GUID;
	struct mm_communication_header32 *wire = (void *)wire_buffer;
	struct smm_variable_header32 *header = (void *)wire->data;
	struct smm_variable_access32 *access = (void *)header->data;

	header->function = SMM_VARIABLE_FUNCTION_SET_VARIABLE;
	access->guid = *guid;
	access->data_size = size;
	access->name_size = name_size;
	access->attributes = attributes;
	memcpy(access->name, name, name_size);
	memcpy((uint8_t *)access->name + name_size, data, size);
	assert_int_equal(dispatch(&service, sizeof(*header) + sizeof(*access) + name_size +
				  size),
			 0);
	return header->return_status;
}

static void ready_to_boot(void)
{
	static const EFI_GUID events[] = { ASS_END_OF_DXE_GUID, ASS_READY_TO_LOCK_GUID,
					   ASS_READY_TO_BOOT_GUID };

	for (size_t i = 0; i < ARRAY_SIZE(events); i++) {
		((struct mm_communication_header32 *)wire_buffer)->data[0] = 0;
		assert_int_equal(dispatch(&events[i], 1), 0);
	}
}


static uint8_t read_byte(const EFI_GUID *vendor, const uint16_t *variable)
{
	uint8_t value = 0xaa;
	size_t size = 1;

	assert_int_equal(authvar_owner_get(memory.owner, variable, vendor, NULL, &size, &value),
			 0);
	return value;
}

#define READ_BYTE(vendor, variable) read_byte(&(vendor), variable)

static uint32_t write_byte(const EFI_GUID *vendor, const uint16_t *variable,
			   size_t variable_size, uint32_t attributes, uint8_t value)
{
	return write_variable(vendor, variable, variable_size, attributes, &value, 1);
}

#define WRITE_BYTE(vendor, variable, attributes, value) \
	write_byte(&(vendor), variable, sizeof(variable), attributes, value)

static void begin_boot(void)
{
	memset(&policy, 0, sizeof(policy));
	phase = ASS_MM_WAIT_END_OF_DXE;
}

/* Follow EnrollDefaultKeys from a blank store for the given default. */
static void enrol_default_keys(uint8_t secure_boot_default)
{
	begin_boot();
	assert_int_equal(READ_BYTE(global_guid, setup_mode_name), 1);
	assert_int_equal(WRITE_BYTE(custom_guid, custom_name, NV_BS, 1), 0);
	assert_int_equal(write_variable(&global_guid, pk_name, sizeof(pk_name), NV_BS_RT_AUTH,
					pk_auth, sizeof(pk_auth)), 0);
	assert_int_equal(WRITE_BYTE(custom_guid, custom_name, NV_BS, 0), 0);
	assert_int_equal(WRITE_BYTE(secure_boot_enable_guid, enable_name, NV_BS,
				    secure_boot_default), 0);
	/* The payload then writes SecureBoot, but ASS derives the value itself. */
	assert_int_equal(WRITE_BYTE(global_guid, secure_boot_name, BS_RT, !secure_boot_default),
		0);
	assert_int_equal(READ_BYTE(global_guid, setup_mode_name), 0);
	assert_int_equal(READ_BYTE(global_guid, secure_boot_name), secure_boot_default);
	assert_int_equal(READ_BYTE(secure_boot_enable_guid, enable_name), secure_boot_default);
	assert_int_equal(READ_BYTE(custom_guid, custom_name), 0);
}

static void assert_default_keys(uint8_t secure_boot_default)
{
	assert_int_equal(READ_BYTE(global_guid, setup_mode_name), 0);
	assert_int_equal(READ_BYTE(global_guid, secure_boot_name), secure_boot_default);
	assert_int_equal(READ_BYTE(secure_boot_enable_guid, enable_name), secure_boot_default);
}

static void first_boot_enrols_default_keys(void **state)
{
	const uint8_t secure_boot_default = (uintptr_t)*state;

	assert_int_equal(open_store(true), 0);
	enrol_default_keys(secure_boot_default);
	ready_to_boot();
	/* Setting SecureBoot is only accepted while the payload is present. */
	assert_int_equal(WRITE_BYTE(global_guid, secure_boot_name, BS_RT, !secure_boot_default),
			 BOOT_WINDOW_STATUS(PAYLOAD_MM_AUTHVAR_STATUS_WRITE_PROTECTED));
	assert_default_keys(secure_boot_default);

	assert_int_equal(open_store(true), 0);
	assert_default_keys(secure_boot_default);
}

static void oversized_preference_is_not_corruption(void **unused)
{
	assert_int_equal(open_store(true), 0);
	enrol_default_keys(1);
	assert_int_equal(WRITE_BYTE(secure_boot_enable_guid, enable_name, NV_BS, 2), 0);
	assert_int_equal(WRITE_BYTE(custom_guid, custom_name, NV_BS, 2), 0);
	assert_int_equal(READ_BYTE(global_guid, secure_boot_name), 0);

	assert_int_equal(open_store(true), 0);
	assert_int_equal(READ_BYTE(global_guid, setup_mode_name), 0);
	assert_int_equal(READ_BYTE(global_guid, secure_boot_name), 0);
	assert_int_equal(READ_BYTE(custom_guid, custom_name), 0);
}

static void ready_to_boot_ends_presence(void **unused)
{
	assert_int_equal(open_store(true), 0);
	enrol_default_keys(1);
	capsule_closes = 0;
	ready_to_boot();
	/* Only ReadyToBoot ends capsule programming, not the earlier events. */
	assert_int_equal(capsule_closes, 1);
	assert_int_equal(WRITE_BYTE(secure_boot_enable_guid, enable_name, NV_BS, 0),
			 BOOT_WINDOW_STATUS(PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION));
	assert_int_equal(write_variable(&global_guid, pk_name, sizeof(pk_name), NV_BS_RT_AUTH,
					pk_auth, sizeof(pk_auth)),
			 BOOT_WINDOW_STATUS(PAYLOAD_MM_AUTHVAR_STATUS_SECURITY_VIOLATION));
}

/* Without fail-closed, a store that cannot be used does not stop the boot locks. */
static void latched_store_still_locks(void **unused)
{
	begin_boot();
	tear_rewrite();
	assert_true(memory.owner->failed);

	capsule_closes = 0;
	ready_to_boot();
	assert_int_equal(capsule_closes, 1);
	assert_true(policy.locked);
	assert_true(memory.owner->end_of_dxe);
	assert_true(memory.owner->ready);
}

/* Every route to ReadyToBoot or ExitBootServices abandons the capsule first. */
static void notifications_abandon_capsule(void **unused)
{
	static const EFI_GUID service = ASS_VARIABLE_GUID, ready = ASS_READY_TO_BOOT_GUID;
	struct mm_communication_header32 *wire = (void *)wire_buffer;
	struct smm_variable_header32 *header = (void *)wire->data;

	assert_int_equal(open_store(true), 0);
	begin_boot();
	capsule_closes = 0;
	/* Out of order, so the phase refuses it, but the capsule is already closed. */
	wire->data[0] = 0;
	assert_int_equal(dispatch(&ready, 1),
			 BOOT_WINDOW_STATUS(PAYLOAD_MM_AUTHVAR_STATUS_ACCESS_DENIED));
	assert_int_equal(capsule_closes, 1);
	/* The refused notice still ends the boot window. */
	assert_true(memory.owner->ready);
	assert_true(memory.owner->end_of_dxe);
	for (uint32_t function = SMM_VARIABLE_FUNCTION_READY_TO_BOOT;
	     function <= SMM_VARIABLE_FUNCTION_EXIT_BOOT_SERVICE; function++) {
		header->function = function;
		assert_int_equal(dispatch(&service, sizeof(*header)), 0);
		assert_int_equal(capsule_closes,
			2 + function - SMM_VARIABLE_FUNCTION_READY_TO_BOOT);
	}
}

/* An appended variable can keep a zero timestamp, and deleting it is not corruption. */
static void delete_after_zero_timestamp(void **unused)
{
	static const EFI_GUID vendor = { 0x5a5a5a5a, 1, 2, { 3, 4, 5, 6, 7, 8, 9, 10 } };
	static const uint16_t private_name[] = u"Private";
	uint8_t data[sizeof(pk_auth)];

	begin_boot();
	accept_signatures = true;
	memcpy(data, pk_auth, sizeof(data));
	memset(data, 0, 16);
	assert_int_equal(write_variable(&vendor, private_name, sizeof(private_name),
		NV_BS_RT_AUTH | PAYLOAD_MM_AUTHVAR_ATTR_APPEND_WRITE, data, sizeof(data)), 0);
	assert_int_equal(write_variable(&vendor, private_name, sizeof(private_name),
		NV_BS_RT_AUTH, pk_auth, sizeof(pk_auth) - 1), 0);
	assert_false(memory.owner->failed);
	assert_int_equal(set_value(2), 0);
	assert_value(2);
}

static int setup_blank(void **unused)
{
	region_device_init(&root, &ops, 0, sizeof(flash));
	assert_int_equal(rdev_chain(&device, &root, 0, sizeof(flash)), 0);
	memset(flash, 0xff, sizeof(flash));
	fail_offset = SIZE_MAX;
	persistent = tripped = accept_signatures = false;
	return 0;
}

/* Fail-closed media sets up a blank store without the tolerated recovery. */
static void strict_first_boot(void **unused)
{
	assert_int_equal(open_store(false), 0);
	assert_int_equal(set_value(1), 0);
	assert_int_equal(open_store(false), 0);
	assert_value(1);
	assert_clean_flash();
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test_setup(discard_unusable_workspace, setup),
		cmocka_unit_test_setup(keep_spare_that_may_be_the_only_store, setup),
		cmocka_unit_test_setup(keep_spare_when_no_workspace_is_valid, setup),
		cmocka_unit_test_setup(failed_commit_keeps_old_value, setup),
		cmocka_unit_test_setup(refused_write_keeps_reading, setup),
		cmocka_unit_test_setup(latch_when_journal_cannot_be_settled, setup),
		cmocka_unit_test_setup(newer_flash_is_not_overwritten, setup),
		cmocka_unit_test_setup(edk2_transitions_are_stale, setup),
		cmocka_unit_test_setup(edk2_reads_first_added_copy, setup),
		cmocka_unit_test_setup(latched_store_still_locks, setup),
		cmocka_unit_test_setup(delete_after_zero_timestamp, setup),
		cmocka_unit_test_prestate_setup_teardown(first_boot_enrols_default_keys,
							 setup_blank, NULL, (void *)0),
		cmocka_unit_test_prestate_setup_teardown(first_boot_enrols_default_keys,
							 setup_blank, NULL, (void *)1),
		cmocka_unit_test_setup(oversized_preference_is_not_corruption, setup_blank),
		cmocka_unit_test_setup(ready_to_boot_ends_presence, setup_blank),
		cmocka_unit_test_setup(notifications_abandon_capsule, setup_blank),
		cmocka_unit_test_setup(strict_first_boot, setup_blank),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
