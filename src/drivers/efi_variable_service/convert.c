/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * Read the variables of a store that EDK2 wrote. EDK2 divides SMMSTORE into the store, one
 * block with a queue of writes, and a spare as large as both. It writes single variables
 * straight to the store. To replace the whole store, it writes the new one to the spare, notes
 * that in the queue, and copies it over the old one.
 */

#include <commonlib/endian.h>
#include <console/console.h>
#include <drivers/efi/efivars.h>
#include <string.h>
#include <Guid/ImageAuthentication.h>
#include <Pi/PiFirmwareVolume.h>

#include "ass_store_prepare.h"

/* So that a bank starts where the EDK2 spare does, for any store in 64 KiB blocks */
_Static_assert(FMAP_SECTION_SMMSTORE_SIZE % (128 * KiB) == 0,
	       "An EDK2 store needs a multiple of 128 KiB");

struct edk2_store {
	size_t size;			/* Bytes of the store's blocks, headers included */
	size_t block_size;
	size_t header_size;		/* Bytes of the firmware volume header */
	bool authenticated;
};

/* Check the headers as EDK2 does, at the start of half of SMMSTORE. */
static bool parse_headers(const uint8_t *image, struct edk2_store *result)
{
	static const EFI_GUID volume_guid = {
		0xfff12b8d, 0x7696, 0x4c8b, { 0xa9, 0x85, 0x27, 0x47, 0x07, 0x5b, 0x4f, 0x50 } };
	static const EFI_GUID authenticated_guid = EFI_AUTHENTICATED_VARIABLE_GUID;
	static const EFI_GUID plain_guid = EFI_VARIABLE_GUID;
	const EFI_FIRMWARE_VOLUME_HEADER *volume = (const void *)image;
	const VARIABLE_STORE_HEADER *store;
	uint16_t checksum = 0;
	size_t block_size;

	if (volume->Signature != EFI_FVH_SIGNATURE || volume->Revision != EFI_FVH_REVISION ||
	    memcmp(&volume->FileSystemGuid, &volume_guid, sizeof(volume_guid)) ||
	    volume->FvLength != FMAP_SECTION_SMMSTORE_SIZE ||
	    volume->HeaderLength < sizeof(*volume) || volume->HeaderLength > 4 * KiB ||
	    !IS_ALIGNED(volume->HeaderLength, sizeof(uint32_t)))
		return false;
	for (size_t i = 0; i < volume->HeaderLength; i += 2)
		checksum += read_le16(image + i);
	block_size = volume->BlockMap[0].Length;
	if (checksum || block_size < 4 * KiB || !IS_POWER_OF_2(block_size) ||
	    block_size >= ASS_BANK_SIZE)
		return false;

	store = (const void *)(image + volume->HeaderLength);
	*result = (struct edk2_store) {
		.size = ASS_BANK_SIZE - block_size, .block_size = block_size,
		.header_size = volume->HeaderLength,
		.authenticated = !memcmp(&store->Signature, &authenticated_guid,
					 sizeof(authenticated_guid)),
	};
	return (result->authenticated ||
		!memcmp(&store->Signature, &plain_guid, sizeof(plain_guid))) &&
		store->Size == result->size - result->header_size &&
		store->Format == VARIABLE_STORE_FORMATTED &&
		store->State == VARIABLE_STORE_HEALTHY;
}

/* Flags are valid when clear. EDK2 declares them as bit fields. */
#define QUEUE_HEADER_SIZE 32
#define QUEUE_STATE 20			/* Queue header: flags byte */
#define QUEUE_VALID 0xfe
#define WRITE_SIZE 40
#define WRITES_ALLOCATED 0xfc
#define RECORD_SIZE 40
#define SPARE_COMPLETED 0xfd
#define TARGET_COMPLETED 0xf9
#define WRITE_COUNT 24			/* Write header: number of records */
#define WRITE_PRIVATE_SIZE 32		/* Write header: private bytes per record */
#define RECORD_LBA 8			/* Record: first block of the target */
#define RECORD_OFFSET 16		/* Record: offset into that block */
#define RECORD_LENGTH 24		/* Record: bytes written */

/* A write of the whole store that EDK2 had not finished */
static bool is_unfinished_store_write(const uint8_t *record, uint64_t count,
				      uint64_t private_size, const struct edk2_store *store)
{
	if (count != 1 || private_size)
		return false;
	if (record[0] != SPARE_COMPLETED && record[0] != TARGET_COMPLETED)
		return false;
	if (read_le64(record + RECORD_LBA))
		return false;
	return read_le64(record + RECORD_OFFSET) == store->header_size &&
		read_le64(record + RECORD_LENGTH) == store->size - store->header_size;
}

/* Queue offset of an unfinished whole-store write, the one entry that counts, or 0 */
static size_t find_unfinished(const uint8_t *queue, const struct edk2_store *store)
{
	static const EFI_GUID queue_guid = {
		0x9e58292b, 0x7c68, 0x497d, { 0xa0, 0xce, 0x65, 0x00, 0xfd, 0x9f, 0x1b, 0x95 } };
	const size_t size = store->block_size;
	size_t offset = QUEUE_HEADER_SIZE;
	uint64_t entry;

	if (memcmp(queue, &queue_guid, sizeof(queue_guid)) || queue[QUEUE_STATE] != QUEUE_VALID)
		return 0;
	while (size - offset >= WRITE_SIZE + RECORD_SIZE && queue[offset] != 0xff) {
		const uint8_t *write = queue + offset, *record = write + WRITE_SIZE;
		const uint64_t count = read_le64(write + WRITE_COUNT);
		const uint64_t private_size = read_le64(write + WRITE_PRIVATE_SIZE);

		if (write[0] == WRITES_ALLOCATED)
			return is_unfinished_store_write(record, count, private_size, store) ?
				offset + WRITE_SIZE : 0;
		if (!count || count > size || private_size > size)
			break;
		entry = WRITE_SIZE + count * (RECORD_SIZE + private_size);
		if (entry > size - offset)
			break;
		offset += entry;
	}
	return 0;
}

/* Copy the spare over the store if EDK2 had begun to. store and spare hold the two halves. */
static enum cb_err finish_write(const struct region_device *region, uint8_t *store,
				const uint8_t *spare)
{
	const uint8_t done = TARGET_COMPLETED;
	struct edk2_store new;
	size_t record;

	if (!parse_headers(spare, &new))
		return CB_SUCCESS;
	record = find_unfinished(store + new.size, &new);
	if (!record)
		return CB_SUCCESS;
	record += new.size;

	if (store[record] == SPARE_COMPLETED) {
		/* If they are equal, write it again: the last write may have been cut short. */
		if (memcmp(store, spare, new.size) &&
		    rdev_eraseat(region, 0, new.size) != new.size)
			return CB_EFI_ACCESS_ERROR;
		if (rdev_writeat(region, spare, 0, new.size) != new.size ||
		    !efi_region_matches(region, 0, spare, new.size))
			return CB_EFI_ACCESS_ERROR;
		memcpy(store, spare, new.size);
		printk(BIOS_INFO, "ASS: finished an interrupted write of the EDK2 store\n");
	}
	/* The spare is about to go, so the done flag must read back the same every time */
	if (rdev_writeat(region, &done, record, 1) != 1 ||
	    !efi_region_matches(region, record, &done, 1))
		return CB_EFI_ACCESS_ERROR;
	return CB_SUCCESS;
}

/* Derived variables, and signed ones the service doesn't serve, with their certificates */
static bool unwanted(const struct ass_var *var)
{
	static const EFI_GUID cert_db_guid = {
		0xd9bee56e, 0x75dc, 0x49d9, { 0xb4, 0xd7, 0xb5, 0x34, 0x21, 0x0f, 0x63, 0x7a } };

	const enum ass_known known = ass_identify(var->guid, var->name, var->name_size);

	if (!memcmp(var->guid, &cert_db_guid, sizeof(cert_db_guid)))
		return true;
	if (ass_is_derived(known))
		return true;
	return (var->attributes & EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS) &&
		!ass_is_key(known);
}

/* A later marked record supersedes an earlier one if neither is complete. */
static bool later_transition(const uint8_t *image, const struct edk2_store *store,
			     size_t offset, const struct ass_var *var)
{
	struct efi_record_cursor cursor = {
		.image = image, .size = store->size, .offset = offset,
		.authenticated = store->authenticated,
	};
	struct efi_record record;

	while (cursor.offset < cursor.size) {
		const uint8_t *bytes = image + cursor.offset;
		const enum efi_record_status status = efi_record_read(&cursor, &record);

		if (status != EFI_RECORD_OK && status != EFI_RECORD_CORRUPT)
			break;
		if (status == EFI_RECORD_OK &&
		    record.state == (VAR_ADDED & VAR_IN_DELETED_TRANSITION) &&
		    record.name_size == var->name_size &&
		    !memcmp(record.guid, var->guid, sizeof(record.guid)) &&
		    !memcmp(bytes + record.header_size, var->name, var->name_size)) {
			const struct ass_var later = {
				.guid = record.guid, .name = bytes + record.header_size,
				.name_size = record.name_size, .attributes = record.attributes,
			};
			if (!unwanted(&later))
				return true;
		}
	}
	return false;
}

static void copy_variables(struct ass_store *to, const uint8_t *image,
			   const struct edk2_store *store, uint8_t state)
{
	static const uint8_t no_timestamp[16];
	struct efi_record_cursor cursor = {
		.image = image, .size = store->size,
		.offset = store->header_size + sizeof(VARIABLE_STORE_HEADER),
		.authenticated = store->authenticated,
	};
	struct ass_var var, other;
	struct efi_record record;

	while (true) {
		const uint8_t *bytes = image + cursor.offset;
		const enum efi_record_status status = efi_record_read(&cursor, &record);

		if (status != EFI_RECORD_OK && status != EFI_RECORD_CORRUPT)
			return;
		if (status == EFI_RECORD_CORRUPT || record.state != state ||
		    record.name_size <= sizeof(CHAR16) ||
		    !ass_name_valid(bytes + record.header_size, record.name_size))
			continue;
		var = (struct ass_var) {
			.guid = record.guid, .name = bytes + record.header_size,
			.data = bytes + record.header_size + record.name_size,
			.timestamp = store->authenticated ? bytes +
				offsetof(AUTHENTICATED_VARIABLE_HEADER, TimeStamp) : no_timestamp,
			.name_size = record.name_size, .data_size = record.data_size,
			.attributes = record.attributes,
		};
		if (unwanted(&var) ||
		    (state != VAR_ADDED && later_transition(image, store, cursor.offset, &var)) ||
		    ass_store_find(to, var.guid, var.name, var.name_size, &other))
			continue;
		if (!ass_store_add(to, &var))
			printk(BIOS_ERR, "ASS: no room for a variable of the EDK2 store\n");
	}
}

enum cb_err ass_convert(struct ass_workspace *ws)
{
	uint8_t *image = ws->store.bytes, *spare = ws->spare;
	struct edk2_store store;
	enum cb_err ret;

	if (rdev_readat(ws->region, image, 0, ASS_BANK_SIZE) != ASS_BANK_SIZE ||
	    rdev_readat(ws->region, spare, ASS_BANK_SIZE, ASS_BANK_SIZE) != ASS_BANK_SIZE)
		return CB_EFI_ACCESS_ERROR;
	ret = finish_write(ws->region, image, spare);
	if (ret != CB_SUCCESS)
		return ret;
	if (!parse_headers(image, &store))
		return CB_EFI_FVH_INVALID;

	/* A variable whose replacement was cut short still counts. */
	copy_variables(&ws->next, image, &store, VAR_ADDED);
	copy_variables(&ws->next, image, &store, VAR_ADDED & VAR_IN_DELETED_TRANSITION);
	printk(BIOS_INFO, "ASS: converted the EDK2 variable store\n");
	return CB_SUCCESS;
}
