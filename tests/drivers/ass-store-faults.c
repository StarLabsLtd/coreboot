/* SPDX-License-Identifier: GPL-2.0-only */

#include "ass_owner.h"
#include "ass_verify.h"
#include "ass_media.h"
#include "ass_service.h"
#include <drivers/efi/efivars.h>
#include <drivers/efi/option.h>
#include <efi_variable_service.h>
#include <mbedtls/constant_time.h>
#include <romstage_handoff.h>
#include <smmstore.h>
#include <string.h>
#include <tests/test.h>

#include "ass_capsule.h"
#include "wire.h"

#define FLASH_SIZE 0x10000
#define BLOCK_SIZE 0x1000
#define LEGACY_SIZE (4 * EFI_STORE_OLD_BLOCK)
#define FLASH_CAPACITY (2 * LEGACY_SIZE)
#define NV_BS \
	(ASS_ATTR_NON_VOLATILE | ASS_ATTR_BOOTSERVICE_ACCESS)

static uint8_t flash[FLASH_CAPACITY], damaged[FLASH_CAPACITY], newer[FLASH_CAPACITY];
static struct {
	struct ass_owner owner;
	_Alignas(16) uint8_t workspace[ASS_OWNER_WORKSPACE_SIZE(FLASH_CAPACITY / 2,
		ASS_OWNER_RECORDS(FLASH_CAPACITY / 2))];
	_Alignas(16) uint8_t image[FLASH_CAPACITY], candidate[FLASH_CAPACITY];
	_Alignas(16) uint8_t verify[EFI_STORE_OLD_BLOCK], journal[EFI_STORE_OLD_BLOCK];
	_Alignas(16) uint8_t scratch[EFI_STORE_OLD_BLOCK];
} memory;
static struct region_device root, device;
static struct ass_flash store;
static size_t fail_offset = SIZE_MAX;
static bool persistent, tripped, fail_before_erase, fail_readback;
static const uint16_t name[] = u"Fixture";
static const uint8_t guid[16] = { 1, 2, 3, 4 };
/* Signatures are refused unless a test accepts every one of them. */
static bool accept_signatures;
static bool resume;
static size_t bytes_read, programs, erases;

bool romstage_handoff_is_resume(void)
{
	return resume;
}

int smmstore_lookup_region(struct region_device *rdev)
{
	return rdev_chain_full(rdev, &device);
}

static void *map_flash(const struct region_device *rdev, size_t offset, size_t size)
{
	return flash + offset;
}

/* Key enrolment by presence verifies no signature, so the crypto is stubbed. */
enum ass_verify_status ass_signature_db_validate(
	struct ass_crypto_owner *owner, const void *data, size_t size,
	enum ass_signature_db_profile profile)
{
	return ASS_VERIFY_OK;
}

enum ass_verify_status ass_cms_verify_detached_untrusted(
	struct ass_crypto_owner *owner, const struct ass_span *signed_data,
	const struct ass_span *content, size_t content_count,
	struct ass_cms_verified_signer *verified)
{
	return accept_signatures ? ASS_VERIFY_OK : ASS_VERIFY_REJECTED;
}

enum ass_verify_status ass_signature_db_filter_append(
	struct ass_crypto_owner *owner, const void *current, size_t current_size,
	const void *append, size_t append_size, void *output, size_t output_capacity,
	size_t *output_size)
{
	/* Model a duplicate-only result for the single-entry KEK fixture. */
	assert_int_equal(append_size, current_size);
	assert_memory_equal(append, current, current_size);
	*output_size = 0;
	return ASS_VERIFY_OK;
}

enum ass_verify_status ass_trust_store_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_store_index *index,
	enum ass_target target)
{
	fail();
	return ASS_VERIFY_INVALID;
}

enum ass_verify_status ass_private_trust_verify(
	struct ass_crypto_owner *owner,
	const struct ass_cms_verified_signer *signer,
	const struct ass_policy_request *request,
	const struct ass_store_index *index,
	const struct ass_store_entry *certdb, bool existing, bool has_payload,
	struct ass_private_binding *binding)
{
	assert_true(accept_signatures);
	binding->size = 32;
	memset(binding->digest, 0x5a, binding->size);
	return ASS_VERIFY_OK;
}

/* The fixture sends no capsule requests. */
uint32_t ass_capsule_dispatch(struct ass_capsule_transaction *transaction,
	struct ass_capsule_source *source, struct ass_owner *owner,
	const struct ass_capsule_platform *platform,
	void *message, size_t size, uint8_t *image, size_t *response_size)
{
	fail();
	return 0;
}

/* The fixture only counts the times a notification abandons the capsule. */
static unsigned int capsule_closes;

void ass_capsule_close(struct ass_capsule_transaction *transaction,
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
	/* The append's final readback starts at the variable store header. */
	if (fail_readback && offset == EFI_FV_HEADER_SIZE) {
		fail_readback = false;
		return -1;
	}
	bytes_read += size;
	memcpy(data, flash + offset, size);
	return size;
}

static ssize_t write_flash(const struct region_device *rdev, const void *data,
			   size_t offset, size_t size)
{
	const bool failing = fault(offset);

	programs++;
	for (size_t i = 0; i < (failing ? size / 2 : size); i++)
		flash[offset + i] &= ((const uint8_t *)data)[i];
	return failing ? -1 : size;
}

static ssize_t erase_flash(const struct region_device *rdev, size_t offset, size_t size)
{
	const bool failing = fault(offset);

	erases++;
	if (failing && fail_before_erase)
		return -1;
	memset(flash + offset, 0xff, failing ? size / 2 : size);
	return failing ? -1 : size;
}

static const struct region_device_ops ops = {
	.mmap = map_flash,
	.readat = read_flash,
	.writeat = write_flash,
	.eraseat = erase_flash,
};

static uint64_t open_store_at(bool tolerate_faults, size_t block_size)
{
	memset(&memory, 0, sizeof(memory));
	store = (struct ass_flash) {
		.media = {
			.image = memory.image, .candidate = memory.candidate,
			.verify = memory.verify, .workspace = memory.journal,
			.image_size = region_device_sz(&device),
			.candidate_size = sizeof(memory.candidate),
			.block_size = block_size, .tolerate_faults = tolerate_faults,
		},
		.scratch = memory.scratch,
	};
	return ass_owner_open(&memory.owner, &store, &device, memory.workspace,
		sizeof(memory.workspace), 0x10000, BLOCK_SIZE);
}

static uint64_t open_store(bool tolerate_faults)
{
	return open_store_at(tolerate_faults, BLOCK_SIZE);
}

static uint64_t set_value(uint8_t value)
{
	return ass_owner_set(&memory.owner, name, guid, NV_BS, 1, &value, false);
}

static uint64_t get_value(uint8_t *value)
{
	size_t size = 1;

	return ass_owner_get(&memory.owner, name, guid, NULL, &size, value);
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
	return ass_owner_set(&memory.owner, name, guid, NV_BS, sizeof(data), data, false);
}

static void assert_big(uint8_t fill)
{
	static uint8_t data[20000], expected[20000];
	size_t size = sizeof(data);

	memset(expected, fill, sizeof(expected));
	assert_int_equal(ass_owner_get(&memory.owner, name, guid, NULL, &size, data), 0);
	assert_int_equal(size, sizeof(data));
	assert_memory_equal(data, expected, sizeof(data));
}

static void assert_flash_is_view(void)
{
	const struct ass_media *media = &store.media;

	assert_memory_equal(flash + media->plan.fv_header_size, memory.owner.index.store,
			    media->store_size);
}

static void assert_clean_flash(void)
{
	struct ass_ftw_plan plan;

	assert_int_equal(ass_ftw_plan(flash, FLASH_SIZE, BLOCK_SIZE, &plan),
			 CB_SUCCESS);
	assert_int_equal(plan.action, ASS_FTW_CLEAN);
}

/* Fail the record written at the end of the store, after its marker. */
static void fail_next_append(void)
{
	fail_offset = store.media.plan.fv_header_size + memory.owner.index.used_size;
}

static int setup(void **unused)
{
	region_device_init(&root, &ops, 0, sizeof(flash));
	assert_int_equal(rdev_chain(&device, &root, 0, FLASH_SIZE), 0);
	memset(flash, 0xff, sizeof(flash));
	fail_offset = SIZE_MAX;
	persistent = tripped = accept_signatures = false;
	assert_int_equal(open_store(true), 0);
	assert_int_equal(set_value(1), 0);
	return 0;
}

static void discard_unusable_workspace(void **unused)
{
	struct efi_fv_geometry geometry;

	assert_true(efi_fv_geometry(&geometry, FLASH_SIZE, BLOCK_SIZE));
	memset(flash + geometry.working_offset, 0, ASS_FTW_WORK_HEADER_SIZE);
	memcpy(damaged, flash, sizeof(flash));

	assert_true(open_store(false) & ASS_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));

	assert_int_equal(open_store(true), 0);
	assert_false(store.media.replayed_primary);
	assert_value(1);
	assert_clean_flash();
}

/* Tear a store rewrite while its primary is half programmed, then refuse all writes. */
static void tear_rewrite(void)
{
	assert_int_equal(set_big(1), 0);
	fail_offset = 3 * BLOCK_SIZE;
	persistent = true;
	assert_true(set_big(2) & ASS_STATUS_ERROR_BIT);
	fail_offset = SIZE_MAX;
	persistent = tripped = false;
}

static void latch_when_journal_cannot_be_settled(void **unused)
{
	uint8_t value;

	tear_rewrite();
	assert_int_equal(get_value(&value), ASS_STATUS_DEVICE_ERROR);
}

/* The interrupted rewrite leaves the spare as the only complete store. */
static void keep_spare_that_may_be_the_only_store(void **unused)
{
	struct efi_fv_geometry geometry;
	struct ass_ftw_plan plan;

	assert_true(efi_fv_geometry(&geometry, FLASH_SIZE, BLOCK_SIZE));
	tear_rewrite();
	memcpy(damaged, flash, sizeof(flash));

	/* A live reload settles the same journal without a boot request. */
	assert_int_equal(ass_media_reload(&store), 0);
	assert_false(store.media.replayed_primary);
	memcpy(flash, damaged, sizeof(flash));

	assert_int_equal(open_store(true), 0);
	assert_true(store.media.replayed_primary);
	assert_big(2);
	memcpy(flash, damaged, sizeof(flash));

	/* A journal record that does not describe the store must leave the spare alone. */
	assert_int_equal(ass_ftw_plan(flash, FLASH_SIZE, BLOCK_SIZE, &plan),
			 CB_SUCCESS);
	flash[geometry.working_offset + plan.queue_offset +
	      ASS_FTW_WRITE_HEADER_SIZE + 24] = 0;
	memcpy(damaged, flash, sizeof(flash));
	assert_true(open_store(true) & ASS_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));
}

static void defer_option_write_until_ftw_replays(void **unused)
{
	struct ass_ftw_plan plan;
	uint32_t value;
	bool authenticated;

	assert_int_equal(set_big(1), 0);
	/* The spare is committed before the first erase of the primary. */
	fail_offset = 0;
	persistent = fail_before_erase = true;
	assert_true(set_big(2) & ASS_STATUS_ERROR_BIT);
	fail_offset = SIZE_MAX;
	persistent = tripped = fail_before_erase = false;
	assert_int_equal(efi_fv_validate_store(&device, BLOCK_SIZE, &authenticated), CB_SUCCESS);
	assert_true(authenticated);
	assert_int_equal(ass_ftw_plan(flash, FLASH_SIZE, BLOCK_SIZE, &plan), CB_SUCCESS);
	assert_int_equal(plan.action, ASS_FTW_REPLAY_SPARE);
	memcpy(damaged, flash, sizeof(flash));
	assert_int_equal(efi_option_get_uint("Option", &value), CB_EFI_ACCESS_ERROR);
	assert_int_equal(efi_option_set_uint("Option", 1), CB_EFI_ACCESS_ERROR);
	assert_memory_equal(flash, damaged, sizeof(flash));

	/* A failed replay must not request a reboot. */
	fail_offset = 0;
	fail_before_erase = true;
	assert_int_equal(open_store(false), ASS_STATUS_DEVICE_ERROR);
	fail_before_erase = false;
	assert_false(store.media.replayed_primary);

	assert_int_equal(open_store(false), 0);
	assert_true(store.media.replayed_primary);
	assert_clean_flash();
	assert_int_equal(open_store(false), 0);
	assert_false(store.media.replayed_primary);
	assert_big(2);
	assert_int_equal(efi_option_get_uint("Option", &value), CB_EFI_OPTION_NOT_FOUND);
	assert_int_equal(efi_option_set_uint("Option", 1), CB_SUCCESS);
	assert_int_equal(efi_option_get_uint("Option", &value), CB_SUCCESS);
	assert_int_equal(value, 1);

	memcpy(damaged, flash, sizeof(flash));
	resume = true;
	enum cb_err status = efi_option_set_uint("Option", 2);
	resume = false;
	assert_int_equal(status, CB_EFI_ACCESS_ERROR);
	assert_memory_equal(flash, damaged, sizeof(flash));
}

/* With no valid workspace, a spare that holds a store must not be erased. */
static void keep_spare_when_no_workspace_is_valid(void **unused)
{
	struct efi_fv_geometry geometry;

	assert_true(efi_fv_geometry(&geometry, FLASH_SIZE, BLOCK_SIZE));
	memcpy(flash + geometry.spare_offset, flash + geometry.variable_offset,
	       geometry.variable_size);
	memset(flash + geometry.working_offset, 0, ASS_FTW_WORK_HEADER_SIZE);
	memcpy(damaged, flash, sizeof(flash));
	assert_true(open_store(true) & ASS_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));
}

/* Without fail-closed a failed write reloads the store; with it the store stops. */
static void assert_value_after_failure(uint8_t expected)
{
	uint8_t value;

	if (CONFIG(SECURITY_FAIL_CLOSED))
		assert_int_equal(get_value(&value), ASS_STATUS_DEVICE_ERROR);
	else
		assert_value(expected);
}

static void failed_commit_keeps_old_value(void **unused)
{
	memcpy(damaged, flash, sizeof(flash));
	fail_next_append();
	assert_true(set_value(2) & ASS_STATUS_ERROR_BIT);
	assert_memory_not_equal(flash, damaged, sizeof(flash));
	assert_value_after_failure(1);
	if (!CONFIG(SECURITY_FAIL_CLOSED))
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
	const struct ass_store_entry *entry = ass_store_find(
		&memory.owner.index, guid, name, sizeof(name));

	memcpy(damaged, flash, sizeof(flash));
	fail_offset = store.media.plan.fv_header_size + entry->record_offset + 2;
	persistent = true;
	assert_true(set_value(2) & ASS_STATUS_ERROR_BIT);
	assert_memory_equal(flash, damaged, sizeof(flash));
	assert_value_after_failure(1);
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
	assert_true(set_value(3) & ASS_STATUS_ERROR_BIT);
	assert_memory_equal(flash, newer, sizeof(flash));
	assert_value_after_failure(2);
	if (!CONFIG(SECURITY_FAIL_CLOSED))
		assert_flash_is_view();
}

/* Two interrupted EDK2 updates leave two older copies in transition, then the newest. */
static void edk2_transitions_are_stale(void **unused)
{
	const struct ass_store_entry *entry = ass_store_find(
		&memory.owner.index, guid, name, sizeof(name));
	uint8_t *first = flash + store.media.plan.fv_header_size + entry->record_offset;
	const size_t size = memory.owner.index.used_size - entry->record_offset;

	memcpy(first + size, first, size);
	memcpy(first + 2 * size, first, size);
	first[2] = first[size + 2] = ASS_STATE_ADDED_IN_DELETED_TRANSITION;
	first[2 * size + entry->data_offset - entry->record_offset] = 3;
	assert_int_equal(open_store(true), 0);
	assert_value(3);

	uint8_t value;

	assert_int_equal(ass_owner_set(&memory.owner, name, guid, NV_BS, 0, NULL, false), 0);
	assert_int_equal(get_value(&value), ASS_STATUS_NOT_FOUND);
	assert_int_equal(open_store(true), 0);
	assert_int_equal(get_value(&value), ASS_STATUS_NOT_FOUND);
}

/* An EDK2 reclaim can leave two added copies, and EDK2 reads the first one. */
static void edk2_reads_first_added_copy(void **unused)
{
	const struct ass_store_entry *entry = ass_store_find(
		&memory.owner.index, guid, name, sizeof(name));
	uint8_t *first = flash + store.media.plan.fv_header_size + entry->record_offset;
	const size_t size = memory.owner.index.used_size - entry->record_offset;

	memcpy(first + size, first, size);
	first[size + entry->data_offset - entry->record_offset] = 2;
	uint8_t value = 3;

	memcpy(damaged, flash, sizeof(flash));
	assert_int_equal(efi_fv_set_option(&device, (const void *)guid, "Fixture",
		&value, sizeof(value)), CB_EFI_VS_CORRUPTED_INVALID);
	assert_memory_equal(flash, damaged, sizeof(flash));
	if (CONFIG(SECURITY_FAIL_CLOSED)) {
		assert_int_equal(open_store(true), ASS_STATUS_VOLUME_CORRUPTED);
		return;
	}
	assert_int_equal(open_store(true), 0);
	assert_value(1);
	assert_int_equal(set_value(3), 0);
	assert_int_equal(open_store(true), 0);
	assert_value(3);
}

#define NV_BS_RT_AUTH (NV_BS | ASS_ATTR_RUNTIME_ACCESS | \
	ASS_ATTR_TIME_AUTHENTICATED)
#define BS_RT \
	(ASS_ATTR_BOOTSERVICE_ACCESS | ASS_ATTR_RUNTIME_ACCESS)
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
static struct ass_policy policy;
static enum ass_mm_phase phase;

static _Alignas(8) uint8_t wire_buffer[EFI_VARIABLE_SERVICE_MESSAGE_CAPACITY];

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

	return ass_mm_dispatch(&memory.owner, &policy, &phase, &capsule, wire,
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

	assert_int_equal(ass_owner_get(&memory.owner, variable, vendor, NULL, &size, &value),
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

static void append_global_variables(void **unused)
{
	static const uint16_t next[] = u"BootNext", order[] = u"BootOrder";
	const uint32_t attributes = NV_BS | ASS_ATTR_RUNTIME_ACCESS;
	const uint32_t append = attributes | ASS_ATTR_APPEND_WRITE;
	const uint16_t options[] = { 1, 2 };
	uint16_t value[ARRAY_SIZE(options)];
	size_t size = sizeof(value);

	begin_boot();
	assert_int_equal(write_variable(&global_guid, next, sizeof(next), attributes,
		options, sizeof(*options)), 0);
	assert_int_equal(write_variable(&global_guid, next, sizeof(next), append,
		options + 1, sizeof(*options)), ass_wire_status(ASS_STATUS_INVALID_PARAMETER));
	assert_int_equal(write_variable(&global_guid, order, sizeof(order), attributes,
		options, sizeof(*options)), 0);
	assert_int_equal(write_variable(&global_guid, order, sizeof(order), append,
		options + 1, sizeof(*options)), 0);
	assert_int_equal(open_store(false), 0);
	assert_int_equal(ass_owner_get(&memory.owner, next, &global_guid, NULL, &size, value), 0);
	assert_int_equal(size, sizeof(*options));
	assert_int_equal(value[0], options[0]);
	size = sizeof(value);
	assert_int_equal(ass_owner_get(&memory.owner, order, &global_guid, NULL, &size, value), 0);
	assert_int_equal(size, sizeof(options));
	assert_memory_equal(value, options, size);
}

static void append_key_option(void **unused)
{
	static const uint16_t name[] = u"Key0001";
	const uint32_t append = NV_BS | ASS_ATTR_RUNTIME_ACCESS | ASS_ATTR_APPEND_WRITE;
	/* The ten-byte header declares zero input keys and references Boot0001. */
	const uint8_t original[10] = { [8] = 1 };
	const uint8_t fragment[10] = { [8] = 2 };
	uint8_t value[sizeof(original) + sizeof(fragment)];
	size_t size = sizeof(value);

	begin_boot();
	assert_int_equal(write_variable(&global_guid, name, sizeof(name), append,
		original, sizeof(original)), 0);
	assert_int_equal(write_variable(&global_guid, name, sizeof(name), append, original, 0), 0);
	assert_int_equal(write_variable(&global_guid, name, sizeof(name), append,
		fragment, sizeof(fragment)), ass_wire_status(ASS_STATUS_INVALID_PARAMETER));
	assert_int_equal(open_store(false), 0);
	assert_int_equal(ass_owner_get(&memory.owner, name, &global_guid, NULL, &size, value), 0);
	assert_int_equal(size, sizeof(original));
	assert_memory_equal(value, original, size);
}

static uint32_t query_variable_info(uint32_t attributes)
{
	static const EFI_GUID service = ASS_VARIABLE_GUID;
	struct mm_communication_header32 *wire = (void *)wire_buffer;
	struct smm_variable_header32 *header = (void *)wire->data;
	struct smm_variable_query32 *query = (void *)header->data;

	header->function = SMM_VARIABLE_FUNCTION_QUERY_VARIABLE_INFO;
	query->attributes = attributes;
	assert_int_equal(dispatch(&service, sizeof(*header) + sizeof(*query)), 0);
	return header->return_status;
}

static void query_storage_classes(void **unused)
{
	const uint32_t unsupported = ass_wire_status(ASS_STATUS_UNSUPPORTED);

	begin_boot();
	assert_int_equal(query_variable_info(NV_BS | ASS_ATTR_APPEND_WRITE), 0);
	assert_int_equal(query_variable_info(ASS_ATTR_HARDWARE_ERROR), unsupported);
	assert_int_equal(query_variable_info(BS_RT | ASS_ATTR_TIME_AUTHENTICATED), unsupported);
	assert_int_equal(query_variable_info(NV_BS_RT_AUTH),
			 CONFIG(ASS_UEFI_VERIFIER) ? 0 : unsupported);
	assert_int_equal(query_variable_info(ASS_ATTR_NON_VOLATILE | ASS_ATTR_APPEND_WRITE),
			 ass_wire_status(ASS_STATUS_INVALID_PARAMETER));
}

static void enumerate_odd_capacity(void **unused)
{
	static const EFI_GUID service = ASS_VARIABLE_GUID;
	static const uint16_t next[] = u"SignatureSupport";
	struct mm_communication_header32 *wire = (void *)wire_buffer;
	struct smm_variable_header32 *header = (void *)wire->data;
	struct smm_variable_next32 *request = (void *)header->data;
	const size_t size = sizeof(*header) + sizeof(*request);

	begin_boot();
	header->function = SMM_VARIABLE_FUNCTION_GET_NEXT_VARIABLE_NAME;
	request->guid = global_guid;
	memcpy(request->name, setup_mode_name, sizeof(setup_mode_name));
	request->name_size = sizeof(next) - 1;
	assert_int_equal(dispatch(&service, size + request->name_size), 0);
	assert_int_equal(header->return_status, ass_wire_status(ASS_STATUS_BUFFER_TOO_SMALL));
	assert_int_equal(request->name_size, sizeof(next));
	assert_memory_equal(request->name, setup_mode_name, sizeof(setup_mode_name));
	assert_memory_equal(&request->guid, &global_guid, sizeof(global_guid));

	request->name_size++;
	assert_int_equal(dispatch(&service, size + request->name_size), 0);
	assert_int_equal(header->return_status, 0);
	assert_int_equal(request->name_size, sizeof(next));
	assert_memory_equal(request->name, next, sizeof(next));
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

static void recover_enable_after_readback_failure(void **unused)
{
	assert_int_equal(open_store(!CONFIG(SECURITY_FAIL_CLOSED)), 0);
	enrol_default_keys(1);
	fail_readback = true;
	assert_int_equal(WRITE_BYTE(secure_boot_enable_guid, enable_name, NV_BS, 0),
		ass_wire_status(ASS_STATUS_DEVICE_ERROR));
	assert_false(fail_readback);
	if (CONFIG(SECURITY_FAIL_CLOSED))
		assert_true(memory.owner.failed);
	else
		assert_default_keys(0);

	assert_int_equal(open_store(false), 0);
	assert_default_keys(0);
}

static void duplicate_kek_append(void **unused)
{
	static const uint16_t kek[] = u"KEK";
	const uint32_t append = NV_BS_RT_AUTH | ASS_ATTR_APPEND_WRITE;
	const struct ass_store_index *index = &memory.owner.index;
	uint8_t update[sizeof(pk_auth)];

	/* Setup Mode permits enrolment without a signer. Keep a record after KEK. */
	begin_boot();
	assert_int_equal(write_variable(&global_guid, kek, sizeof(kek), NV_BS_RT_AUTH,
					pk_auth, sizeof(pk_auth)), 0);
	assert_int_equal(set_value(2), 0);
	memcpy(damaged, flash, FLASH_SIZE);
	bytes_read = 0;
	programs = 0;
	erases = 0;
	assert_int_equal(write_variable(&global_guid, kek, sizeof(kek), append,
					pk_auth, sizeof(pk_auth)), 0);
	assert_true(bytes_read >= FLASH_SIZE);
	assert_int_equal(programs, 0);
	assert_int_equal(erases, 0);
	assert_memory_equal(flash, damaged, FLASH_SIZE);
	assert_flash_is_view();

	/* Even with no new signatures, a later timestamp must survive a reopen. */
	memcpy(update, pk_auth, sizeof(update));
	update[0]++;
	assert_int_equal(write_variable(&global_guid, kek, sizeof(kek), append,
					update, sizeof(update)), 0);
	assert_true(programs && erases);
	assert_int_equal(open_store(false), 0);
	const struct ass_store_entry *entry = ass_key_find(index, ASS_TARGET_KEK);

	assert_non_null(entry);
	assert_memory_equal(ass_store_timestamp(index, entry), update, 16);
	assert_int_equal(READ_BYTE(global_guid, kek), 1);
	assert_value(2);
}

static void manage_secure_boot_keys(void **unused)
{
	static const uint16_t kek[] = u"KEK";
	uint8_t update[sizeof(pk_auth)];
	uint8_t deletion[sizeof(pk_auth) - 1];

	assert_int_equal(open_store(false), 0);
	enrol_default_keys(1);
	assert_int_equal(WRITE_BYTE(custom_guid, custom_name, NV_BS, 1), 0);
	assert_int_equal(write_variable(&global_guid, kek, sizeof(kek), NV_BS_RT_AUTH,
		pk_auth, sizeof(pk_auth)), 0);

	/* Replace KEK after a clock rollback in Custom Mode. */
	memcpy(update, pk_auth, sizeof(update));
	update[0]--;
	update[sizeof(update) - 1] = 2;
	assert_int_equal(write_variable(&global_guid, kek, sizeof(kek), NV_BS_RT_AUTH,
		update, sizeof(update)), 0);
	assert_int_equal(READ_BYTE(global_guid, kek), 2);

	memcpy(deletion, pk_auth, sizeof(deletion));
	memset(deletion, 0xff, 7);
	assert_int_equal(write_variable(&global_guid, pk_name, sizeof(pk_name), NV_BS_RT_AUTH,
		deletion, sizeof(deletion)), 0);
	assert_int_equal(READ_BYTE(global_guid, setup_mode_name), 1);
	assert_int_equal(READ_BYTE(global_guid, secure_boot_name), 0);

	assert_int_equal(WRITE_BYTE(custom_guid, custom_name, NV_BS, 0), 0);
	update[sizeof(update) - 1] = 3;
	assert_int_equal(write_variable(&global_guid, kek, sizeof(kek), NV_BS_RT_AUTH,
		update, sizeof(update)), 0);
	assert_int_equal(READ_BYTE(global_guid, kek), 3);
}

static void first_boot_enrols_default_keys(void **state)
{
	const uint8_t secure_boot_default = (uintptr_t)*state;

	assert_int_equal(open_store(true), 0);
	enrol_default_keys(secure_boot_default);
	ready_to_boot();
	/* Setting SecureBoot is only accepted while the payload is present. */
	assert_int_equal(WRITE_BYTE(global_guid, secure_boot_name, BS_RT, !secure_boot_default),
			 BOOT_WINDOW_STATUS(ASS_STATUS_WRITE_PROTECTED));
	assert_default_keys(secure_boot_default);

	assert_int_equal(open_store(true), 0);
	assert_default_keys(secure_boot_default);
}

static void oversized_preference_is_not_corruption(void **unused)
{
	/* Fail-closed refuses the value, so Secure Boot stays enabled. */
	const uint8_t secure_boot = CONFIG(SECURITY_FAIL_CLOSED);

	assert_int_equal(open_store(true), 0);
	enrol_default_keys(1);
	assert_int_equal(WRITE_BYTE(secure_boot_enable_guid, enable_name, NV_BS, 2),
			 secure_boot ?
			 BOOT_WINDOW_STATUS(ASS_STATUS_INVALID_PARAMETER) : 0);
	assert_int_equal(WRITE_BYTE(custom_guid, custom_name, NV_BS, 2), 0);
	assert_int_equal(READ_BYTE(global_guid, secure_boot_name), secure_boot);

	assert_int_equal(open_store(true), 0);
	assert_int_equal(READ_BYTE(global_guid, setup_mode_name), 0);
	assert_int_equal(READ_BYTE(global_guid, secure_boot_name), secure_boot);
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
			 BOOT_WINDOW_STATUS(ASS_STATUS_SECURITY_VIOLATION));
	assert_int_equal(write_variable(&global_guid, pk_name, sizeof(pk_name), NV_BS_RT_AUTH,
					pk_auth, sizeof(pk_auth)),
			 BOOT_WINDOW_STATUS(ASS_STATUS_SECURITY_VIOLATION));
}

/* A store that cannot be used does not stop the boot locks. */
static void latched_store_still_locks(void **unused)
{
	begin_boot();
	tear_rewrite();
	assert_true(memory.owner.failed);

	if (CONFIG(SECURITY_FAIL_CLOSED)) {
		static const EFI_GUID end_of_dxe = ASS_END_OF_DXE_GUID;

		/* Fail-closed refuses the notice but still locks. */
		((struct mm_communication_header32 *)wire_buffer)->data[0] = 0;
		assert_int_equal(dispatch(&end_of_dxe, 1),
				 BOOT_WINDOW_STATUS(ASS_STATUS_DEVICE_ERROR));
		assert_true(policy.locked);
		assert_true(memory.owner.end_of_dxe);
		return;
	}

	capsule_closes = 0;
	ready_to_boot();
	assert_int_equal(capsule_closes, 1);
	assert_true(policy.locked);
	assert_true(memory.owner.end_of_dxe);
	assert_true(memory.owner.ready);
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
			 BOOT_WINDOW_STATUS(ASS_STATUS_ACCESS_DENIED));
	assert_int_equal(capsule_closes, 1);
	/* The refused notice still ends the boot window. */
	assert_true(memory.owner.ready);
	assert_true(memory.owner.end_of_dxe);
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
		NV_BS_RT_AUTH | ASS_ATTR_APPEND_WRITE, data, sizeof(data)), 0);
	assert_int_equal(write_variable(&vendor, private_name, sizeof(private_name),
		NV_BS_RT_AUTH, pk_auth, sizeof(pk_auth) - 1), 0);
	assert_false(memory.owner.failed);
	assert_int_equal(set_value(2), 0);
	assert_value(2);
}

/* A signed record too large for the store is refused without stopping the store. */
static void oversized_signed_record_is_refused(void **unused)
{
	static const EFI_GUID vendor = { 0x5a5a5a5a, 1, 2, { 3, 4, 5, 6, 7, 8, 9, 10 } };
	/* The name fits in certdb, but name and data do not fit in the store. */
	static uint16_t long_name[0x1c00];
	static uint8_t data[sizeof(pk_auth) + 0x3c00];

	for (size_t i = 0; i < ARRAY_SIZE(long_name) - 1; i++)
		long_name[i] = 'A';
	memcpy(data, pk_auth, sizeof(pk_auth));
	begin_boot();
	accept_signatures = true;
	assert_int_equal(write_variable(&vendor, long_name, sizeof(long_name),
		NV_BS_RT_AUTH, data, sizeof(data)),
		ass_wire_status(ASS_STATUS_OUT_OF_RESOURCES));
	assert_false(memory.owner.failed);
	assert_int_equal(set_value(2), 0);
	assert_value(2);
}

static int setup_blank(void **unused)
{
	region_device_init(&root, &ops, 0, sizeof(flash));
	assert_int_equal(rdev_chain(&device, &root, 0, FLASH_SIZE), 0);
	memset(flash, 0xff, sizeof(flash));
	fail_offset = SIZE_MAX;
	persistent = tripped = accept_signatures = false;
	return 0;
}

static void append_at_mailbox_limit(void **state)
{
	static const EFI_GUID service = ASS_VARIABLE_GUID, vendor = { 1, 2, 3, { 4 } };
	static uint16_t long_name[0x8000];
	static uint8_t data[sizeof(pk_auth) - 1 + 0x10000];
	struct mm_communication_header32 *wire = (void *)wire_buffer;
	struct smm_variable_header32 *header = (void *)wire->data;
	struct smm_variable_access32 *access = (void *)header->data;
	/* The X64 EDK2 client's native access header leaves 131,008 bytes. */
	const size_t limit = 131008 - sizeof(long_name);
	const size_t auth_size = *state ? sizeof(pk_auth) - 1 : 0;
	const uint32_t attributes = *state ? NV_BS_RT_AUTH : NV_BS | ASS_ATTR_RUNTIME_ACCESS;
	const uint32_t append = attributes | ASS_ATTR_APPEND_WRITE;

	assert_int_equal(rdev_chain(&device, &root, 0, sizeof(flash)), 0);
	assert_int_equal(open_store(false), 0);
	begin_boot();
	accept_signatures = true;
	for (size_t i = 0; i < ARRAY_SIZE(long_name) - 1; i++)
		long_name[i] = 'A';
	memset(data, 0x5a, sizeof(data));
	memcpy(data, pk_auth, auth_size);
	/* The signed case needs a certdb entry that includes the long name and signer. */
	const size_t maximum = memory.owner.maximum_data_size;
	memory.owner.maximum_data_size += 64;
	assert_int_equal(write_variable(&vendor, long_name, sizeof(long_name), attributes,
		data, auth_size + limit - 64), 0);
	memory.owner.maximum_data_size = maximum;
	assert_int_equal(write_variable(&vendor, long_name, sizeof(long_name), append,
		data, auth_size + 63), 0);
	assert_int_equal(write_variable(&vendor, long_name, sizeof(long_name), append,
		data, auth_size + 1), 0);
	if (auth_size) {
		accept_signatures = false;
		assert_int_equal(write_variable(&vendor, long_name, sizeof(long_name), append,
			data, auth_size + 1), ass_wire_status(ASS_STATUS_SECURITY_VIOLATION));
		accept_signatures = true;
	}
	assert_int_equal(write_variable(&vendor, long_name, sizeof(long_name), append,
		data, auth_size + 1), ass_wire_status(ASS_STATUS_INVALID_PARAMETER));
	header->function = SMM_VARIABLE_FUNCTION_GET_VARIABLE;
	access->data_size = limit;
	assert_int_equal(dispatch(&service, sizeof(*header) + sizeof(*access) + sizeof(long_name) + limit), 0);
	assert_int_equal(header->return_status, 0);
	assert_int_equal(access->data_size, limit);
	assert_memory_equal((uint8_t *)access->name + sizeof(long_name), data + auth_size, limit);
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

static void migrate_full_legacy_store(void **unused)
{
	static uint8_t data[EFI_STORE_OLD_BLOCK - EFI_FV_PREFIX_SIZE -
		ASS_RECORD_HEADER_SIZE - sizeof(name)];
	static uint8_t value[sizeof(data)];
	size_t size = sizeof(value);

	memset(data, 0x5a, sizeof(data));
	assert_int_equal(rdev_chain(&device, &root, 0, LEGACY_SIZE), 0);
	assert_int_equal(efi_fv_initialize(&device, EFI_STORE_OLD_BLOCK), CB_SUCCESS);
	uint8_t *workspace = flash + EFI_STORE_OLD_BLOCK;

	ass_ftw_workspace_header(workspace, EFI_STORE_OLD_BLOCK);
	workspace[ASS_FTW_WORK_STATE_OFFSET] = ASS_FTW_WORK_VALID;
	assert_int_equal(efi_fv_set_option(&device, &efi_coreboot_nv_data_guid, "Fixture", data,
		sizeof(data)), CB_SUCCESS);

	assert_int_equal(open_store_at(false, EFI_STORE_OLD_BLOCK), ASS_OWNER_MIGRATED);
	assert_int_equal(open_store(false), 0);
	assert_int_equal(ass_owner_get(&memory.owner, name, &efi_coreboot_nv_data_guid, NULL,
		&size, value), 0);
	assert_int_equal(size, sizeof(data));
	assert_memory_equal(value, data, size);
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test_setup(discard_unusable_workspace, setup),
		cmocka_unit_test_setup(keep_spare_that_may_be_the_only_store, setup),
		cmocka_unit_test_setup(defer_option_write_until_ftw_replays, setup),
		cmocka_unit_test_setup(keep_spare_when_no_workspace_is_valid, setup),
		cmocka_unit_test_setup(failed_commit_keeps_old_value, setup),
		cmocka_unit_test_setup(refused_write_keeps_reading, setup),
		cmocka_unit_test_setup(latch_when_journal_cannot_be_settled, setup),
		cmocka_unit_test_setup(newer_flash_is_not_overwritten, setup),
		cmocka_unit_test_setup(edk2_transitions_are_stale, setup),
		cmocka_unit_test_setup(edk2_reads_first_added_copy, setup),
		cmocka_unit_test_setup(latched_store_still_locks, setup),
		cmocka_unit_test_setup(query_storage_classes, setup),
		cmocka_unit_test_setup(append_global_variables, setup),
		cmocka_unit_test_setup(append_key_option, setup),
		cmocka_unit_test_setup(enumerate_odd_capacity, setup),
		cmocka_unit_test_setup(delete_after_zero_timestamp, setup),
		cmocka_unit_test_setup(oversized_signed_record_is_refused, setup),
		cmocka_unit_test_prestate_setup_teardown(append_at_mailbox_limit,
							 setup_blank, NULL, NULL),
		cmocka_unit_test_prestate_setup_teardown(append_at_mailbox_limit,
							 setup_blank, NULL, (void *)1),
		cmocka_unit_test_prestate_setup_teardown(first_boot_enrols_default_keys,
							 setup_blank, NULL, (void *)0),
		cmocka_unit_test_prestate_setup_teardown(first_boot_enrols_default_keys,
							 setup_blank, NULL, (void *)1),
		cmocka_unit_test_setup(oversized_preference_is_not_corruption, setup_blank),
		cmocka_unit_test_setup(recover_enable_after_readback_failure, setup_blank),
		cmocka_unit_test_setup(duplicate_kek_append, setup),
		cmocka_unit_test_setup(manage_secure_boot_keys, setup_blank),
		cmocka_unit_test_setup(ready_to_boot_ends_presence, setup_blank),
		cmocka_unit_test_setup(notifications_abandon_capsule, setup_blank),
		cmocka_unit_test_setup(strict_first_boot, setup_blank),
		cmocka_unit_test_setup(migrate_full_legacy_store, setup_blank),
	};
	return cb_run_group_tests(tests, NULL, NULL);
}
