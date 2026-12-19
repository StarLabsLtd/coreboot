/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <stdint.h>
#include <string.h>
#include <console/console.h>
#include <efi_variable_service.h>

#include <Uefi/UefiBaseType.h>
#include <Uefi/UefiMultiPhase.h>
#include <Pi/PiFirmwareVolume.h>
#include <Guid/VariableFormat.h>

#include "efivars.h"

#define PREFIX "EFIVARS: "

const EFI_GUID efi_coreboot_nv_data_guid = {
	0xceae4c1d, 0x335b, 0x4685, { 0xa4, 0xa0, 0xfc, 0x4a, 0x94, 0xee, 0xa0, 0x85 },
};

static const EFI_GUID EfiVariableGuid = {
	0xddcf3616, 0x3275, 0x4164, { 0x98, 0xb6, 0xfe, 0x85, 0x70, 0x7f, 0xfe, 0x7d } };
static const EFI_GUID EfiAuthenticatedVariableGuid = {
	0xaaf32c78, 0x947b, 0x439a, { 0xa1, 0x80, 0x2e, 0x14, 0x4e, 0xc3, 0x77, 0x92 } };
static const EFI_GUID EfiSystemNvDataFvGuid = {
	0xfff12b8d, 0x7696, 0x4c8b, { 0xa9, 0x85, 0x27, 0x47, 0x07, 0x5b, 0x4f, 0x50 } };

static void print_guid(int log_level, const EFI_GUID *g)
{
	printk(log_level, "GUID: %08x-%04x-%04x-%02x%02x%02x%02x%02x%02x%02x%02x",
		g->Data1, g->Data2, g->Data3, g->Data4[0], g->Data4[1], g->Data4[2],
		g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static bool compare_guid(const EFI_GUID *a, const EFI_GUID *b)
{
	return memcmp(a, b, sizeof(*a)) == 0;
}

struct efi_fv_initial_image {
	struct {
		EFI_FIRMWARE_VOLUME_HEADER fv;
		EFI_FV_BLOCK_MAP_ENTRY terminator;
	} volume;
	VARIABLE_STORE_HEADER store;
};

enum cb_err efi_region_can_complete(const struct region_device *rdev, const void *image,
				    size_t image_size)
{
	uint8_t buf[64];
	const uint8_t *expected = image;
	const uint8_t *mapping;
	size_t offset = 0;
	enum cb_err ret = CB_SUCCESS;

	mapping = rdev_mmap_full(rdev);
	if (mapping) {
		for (size_t i = 0; i < region_device_sz(rdev); i++) {
			const uint8_t target = i < image_size ? expected[i] : UINT8_MAX;

			/* SPI programming may only clear bits from the erased state. */
			if ((mapping[i] & target) != target) {
				ret = CB_EFI_FVH_INVALID;
				break;
			}
		}
		rdev_munmap(rdev, (void *)mapping);
		return ret;
	}

	while (offset < region_device_sz(rdev)) {
		size_t size = MIN(sizeof(buf), region_device_sz(rdev) - offset);

		if (rdev_readat(rdev, buf, offset, size) != size)
			return CB_EFI_ACCESS_ERROR;
		for (size_t i = 0; i < size; i++) {
			const size_t position = offset + i;
			const uint8_t target = position < image_size ?
				expected[position] : UINT8_MAX;

			/* SPI programming may only clear bits from the erased state. */
			if ((buf[i] & target) != target)
				return CB_EFI_FVH_INVALID;
		}
		offset += size;
	}

	return CB_SUCCESS;
}

bool efi_region_matches(const struct region_device *rdev, size_t start,
			const void *expected, size_t expected_size)
{
	uint8_t buf[64];
	const uint8_t *bytes = expected;
	size_t offset = 0;

	while (offset < expected_size) {
		const size_t size = MIN(sizeof(buf), expected_size - offset);

		if (rdev_readat(rdev, buf, start + offset, size) != size ||
		    memcmp(buf, bytes + offset, size))
			return false;
		offset += size;
	}

	return true;
}

enum cb_err efi_region_write(const struct region_device *rdev, size_t offset,
			     const void *data, size_t size)
{
	return rdev_writeat(rdev, data, offset, size) == size &&
		efi_region_matches(rdev, offset, data, size) ?
		CB_SUCCESS : CB_EFI_ACCESS_ERROR;
}

/* Check whether the first size bytes of rdev are erased */
static enum cb_err region_is_erased(const struct region_device *rdev, size_t size,
				    bool *erased)
{
	uint8_t buf[64];
	const uint8_t *mapping;
	size_t offset = 0;

	*erased = false;
	mapping = rdev_mmap(rdev, 0, size);
	if (mapping) {
		for (size_t i = 0; i < size; i++) {
			if (mapping[i] != UINT8_MAX) {
				rdev_munmap(rdev, (void *)mapping);
				return CB_SUCCESS;
			}
		}
		rdev_munmap(rdev, (void *)mapping);
		*erased = true;
		return CB_SUCCESS;
	}

	while (offset < size) {
		const size_t chunk = MIN(sizeof(buf), size - offset);

		if (rdev_readat(rdev, buf, offset, chunk) != chunk)
			return CB_EFI_ACCESS_ERROR;
		for (size_t i = 0; i < chunk; i++)
			if (buf[i] != UINT8_MAX)
				return CB_SUCCESS;
		offset += chunk;
	}

	*erased = true;
	return CB_SUCCESS;
}

static void format_headers(struct efi_fv_initial_image *image, size_t region_size,
			   size_t block_size, size_t variable_store_size)
{
	uint16_t checksum = 0;

	memset(image, 0, sizeof(*image));
	image->volume.fv.FileSystemGuid = EfiSystemNvDataFvGuid;
	image->volume.fv.FvLength = region_size;
	image->volume.fv.Signature = EFI_FVH_SIGNATURE;
	image->volume.fv.Attributes = EFI_FVB2_READ_ENABLED_CAP | EFI_FVB2_READ_STATUS |
		EFI_FVB2_WRITE_ENABLED_CAP | EFI_FVB2_WRITE_STATUS |
		EFI_FVB2_STICKY_WRITE | EFI_FVB2_MEMORY_MAPPED | EFI_FVB2_ERASE_POLARITY;
	image->volume.fv.HeaderLength = sizeof(image->volume);
	image->volume.fv.Revision = EFI_FVH_REVISION;
	image->volume.fv.BlockMap[0].NumBlocks = region_size / block_size;
	image->volume.fv.BlockMap[0].Length = block_size;

	for (size_t i = 0; i < sizeof(image->volume) / sizeof(uint16_t); i++)
		checksum += ((const uint16_t *)&image->volume)[i];
	image->volume.fv.Checksum = -checksum;

	image->store.Signature = EfiAuthenticatedVariableGuid;
	image->store.Size = variable_store_size;
	image->store.Format = VARIABLE_STORE_FORMATTED;
	image->store.State = VARIABLE_STORE_HEALTHY;
}

void efi_fv_format_bank(void *header, size_t size, size_t block_size, uint32_t counter,
			bool complete)
{
	struct efi_fv_initial_image image;

	_Static_assert(offsetof(struct efi_fv_initial_image, store) + sizeof(image.store) ==
		       EFI_FV_PREFIX_SIZE, "EFI FV prefix size");
	format_headers(&image, size, block_size, size - sizeof(image.volume));
	image.store.Reserved1 = counter;
	if (!complete)
		image.store.State = UINT8_MAX;
	memcpy(header, &image, EFI_FV_PREFIX_SIZE);
}

enum cb_err efi_fv_initialize(const struct region_device *rdev, size_t block_size)
{
	struct efi_fv_initial_image image;
	size_t region_size = region_device_sz(rdev);
	size_t variable_store_size;
	size_t number_of_blocks;
	const size_t image_size = sizeof(image.volume) + sizeof(image.store);
	enum cb_err ret;

	if (!block_size || block_size > UINT32_MAX || region_size % block_size)
		return CB_ERR_ARG;

	number_of_blocks = region_size / block_size;
	if (number_of_blocks < 4 || number_of_blocks > UINT32_MAX)
		return CB_ERR_ARG;

	variable_store_size = (number_of_blocks - number_of_blocks / 2 - 1) * block_size;
	if (variable_store_size <= sizeof(image.volume) + sizeof(image.store))
		return CB_ERR_ARG;
	variable_store_size -= sizeof(image.volume);
	if (variable_store_size > UINT32_MAX)
		return CB_ERR_ARG;

	format_headers(&image, region_size, block_size, variable_store_size);

	ret = efi_region_can_complete(rdev, &image, image_size);
	if (ret != CB_SUCCESS)
		return ret;

	return efi_region_write(rdev, 0, &image, image_size);
}

/* Reads the CHAR16 string from rdev at offset and prints it */
static enum cb_err rdev_print_wchar(int log_level, struct region_device *rdev, size_t offset)
{
	CHAR16 c;
	int i = 0;

	/* Convert ASCII to UTF-16 */
	do {
		if (rdev_readat(rdev, &c, offset + i * sizeof(c), sizeof(c)) != sizeof(c))
			return CB_EFI_ACCESS_ERROR;
		if (c < 0x80)
			printk(log_level, "%c", (char)c);
		else
			printk(log_level, "\\u%04x", c);

		i++;
	} while (c);
	return CB_SUCCESS;
}

/* Read a bounded UTF-16 string from rdev and compare it to an ASCII string. */
static int rdev_strcmp_wchar_ascii(struct region_device *rdev, size_t offset,
				   size_t size, const char *msg)
{
	size_t i;
	CHAR16 c;
	int r;

	if (!size || size % sizeof(c))
		return CB_EFI_VS_CORRUPTED_INVALID;

	/* Compare UTF-16 and ASCII */
	for (i = 0; i < size / sizeof(c); i++) {
		if (rdev_readat(rdev, &c, offset + i * sizeof(c), sizeof(c)) != sizeof(c))
			return CB_EFI_ACCESS_ERROR;
		if ((r = (c - msg[i])) != 0 || !c)
			return r;
	}

	return CB_EFI_VS_CORRUPTED_INVALID;
}

/* Compare an rdev region and a data buffer */
static int rdev_memcmp(struct region_device *rdev, size_t offset, uint8_t *data, size_t size)
{
	uint8_t buf[16];
	size_t i;
	int r;

	i = 0;
	while (size >= sizeof(buf)) {
		if (rdev_readat(rdev, buf, offset + i, sizeof(buf)) != sizeof(buf))
			return CB_EFI_ACCESS_ERROR;
		r = memcmp(buf, data + i, sizeof(buf));
		if (r != 0)
			return r;
		i += sizeof(buf);
		size -= sizeof(buf);
	}
	while (size > 0) {
		if (rdev_readat(rdev, buf, offset + i, 1) != 1)
			return CB_EFI_ACCESS_ERROR;
		r = buf[0] - data[i];
		if (r != 0)
			return r;
		i++;
		size--;
	}
	return 0;
}


static enum cb_err validate_fv_header(const struct region_device *rdev,
				      EFI_FIRMWARE_VOLUME_HEADER *fw_vol_hdr)
{
	const size_t minimum_header_size = sizeof(*fw_vol_hdr) +
		sizeof(EFI_FV_BLOCK_MAP_ENTRY);
	const size_t block_map_offset = offsetof(EFI_FIRMWARE_VOLUME_HEADER, BlockMap);
	EFI_FV_BLOCK_MAP_ENTRY block;
	uint64_t mapped_length = 0;
	bool block_map_terminated = false;
	uint16_t checksum, data;
	size_t i, offset;

	if (rdev_readat(rdev, fw_vol_hdr, 0, sizeof(*fw_vol_hdr)) != sizeof(*fw_vol_hdr))
		return CB_EFI_ACCESS_ERROR;

	/*
	 * Verify the header revision, header signature, length
	 * Length of FvBlock cannot be 2**64-1
	 * HeaderLength cannot be an odd number
	 */
	if ((fw_vol_hdr->Revision != EFI_FVH_REVISION)
	    || (fw_vol_hdr->Signature != EFI_FVH_SIGNATURE)
	    || (fw_vol_hdr->FvLength > region_device_sz(rdev))
	    || (fw_vol_hdr->HeaderLength < minimum_header_size)
	    || (fw_vol_hdr->HeaderLength > fw_vol_hdr->FvLength)
	    || (fw_vol_hdr->FvLength - fw_vol_hdr->HeaderLength <
		sizeof(VARIABLE_STORE_HEADER))
	    || (fw_vol_hdr->HeaderLength & 1)) {
		printk(BIOS_WARNING, PREFIX "No Firmware Volume header present\n");
		return CB_EFI_FVH_INVALID;
	}

	/* Check the Firmware Volume Guid */
	if (!compare_guid(&fw_vol_hdr->FileSystemGuid, &EfiSystemNvDataFvGuid)) {
		printk(BIOS_WARNING, PREFIX "Firmware Volume Guid non-compatible\n");
		return CB_EFI_FVH_INVALID;
	}

	/* Verify the header checksum */
	checksum = 0;
	for (i = 0; i < fw_vol_hdr->HeaderLength; i += 2) {
		if (rdev_readat(rdev, &data, i, sizeof(data)) != sizeof(data))
			return CB_EFI_ACCESS_ERROR;
		checksum = (uint16_t)(checksum + data); /* intentionally overflows */
	}
	if (checksum != 0) {
		printk(BIOS_WARNING, PREFIX "FV checksum is invalid: 0x%X\n", checksum);
		return CB_EFI_CHECKSUM_INVALID;
	}

	for (offset = block_map_offset;
	     offset <= fw_vol_hdr->HeaderLength - sizeof(block); offset += sizeof(block)) {
		if (rdev_readat(rdev, &block, offset, sizeof(block)) != sizeof(block))
			return CB_EFI_ACCESS_ERROR;

		if (!block.NumBlocks && !block.Length) {
			block_map_terminated = true;
			break;
		}
		if (!block.NumBlocks || !block.Length ||
		    block.NumBlocks > (UINT64_MAX - mapped_length) / block.Length)
			return CB_EFI_FVH_INVALID;

		mapped_length += (uint64_t)block.NumBlocks * block.Length;
	}

	if (!block_map_terminated || mapped_length != fw_vol_hdr->FvLength) {
		printk(BIOS_WARNING, PREFIX "Firmware Volume block map is invalid\n");
		return CB_EFI_FVH_INVALID;
	}

	printk(BIOS_SPEW, PREFIX "UEFI FV with size %lld found\n", fw_vol_hdr->FvLength);

	return CB_SUCCESS;
}

static enum cb_err
validate_variable_store_header(const EFI_FIRMWARE_VOLUME_HEADER  *fv_hdr,
			       struct region_device *rdev,
			       bool *auth_format)
{
	VARIABLE_STORE_HEADER hdr;
	size_t length;

	if (rdev_readat(rdev, &hdr, fv_hdr->HeaderLength, sizeof(hdr)) != sizeof(hdr))
		return CB_EFI_ACCESS_ERROR;

	/* Check the Variable Store Guid */
	if (!compare_guid(&hdr.Signature, &EfiVariableGuid) &&
	    !compare_guid(&hdr.Signature, &EfiAuthenticatedVariableGuid)) {
		printk(BIOS_WARNING, PREFIX "Variable Store Guid non-compatible\n");
		return CB_EFI_VS_CORRUPTED_INVALID;
	}

	*auth_format = compare_guid(&hdr.Signature, &EfiAuthenticatedVariableGuid);

	length = fv_hdr->FvLength - fv_hdr->HeaderLength;
	if (hdr.Size <= sizeof(hdr) || hdr.Size > length) {
		printk(BIOS_WARNING, PREFIX "Variable Store Length does not match\n");
		return CB_EFI_VS_CORRUPTED_INVALID;
	}

	if (hdr.Format != VARIABLE_STORE_FORMATTED)
		return CB_EFI_VS_NOT_FORMATTED_INVALID;

	if (hdr.State != VARIABLE_STORE_HEALTHY)
		return CB_EFI_VS_CORRUPTED_INVALID;

	if (rdev_chain(rdev, rdev, fv_hdr->HeaderLength + sizeof(hdr),
		       hdr.Size - sizeof(hdr))) {
		printk(BIOS_WARNING, PREFIX "rdev_chain failed\n");
		return CB_EFI_ACCESS_ERROR;
	}

	printk(BIOS_SPEW, PREFIX "UEFI variable store with size %zu found\n",
		region_device_sz(rdev));

	return CB_SUCCESS;
}

struct efi_find_args {
	const EFI_GUID *guid;
	const char *name;
	uint32_t *size;
	uint32_t capacity;
	void *data;
};

static enum cb_err match(struct region_device *rdev, VARIABLE_HEADER *hdr, size_t hdr_size,
			 const char *name, const EFI_GUID *guid, bool *matched)
{
	size_t expected_name_size;
	int ret;

	*matched = false;

	/* Only search for valid or in transition to be deleted variables */
	if ((hdr->State != VAR_ADDED) &&
	    (hdr->State != (VAR_IN_DELETED_TRANSITION & VAR_ADDED)))
		return CB_SUCCESS;

	if (!compare_guid(&hdr->VendorGuid, guid))
		return CB_SUCCESS;

	if (strlen(name) > (SIZE_MAX / sizeof(CHAR16)) - 1)
		return CB_SUCCESS;
	expected_name_size = (strlen(name) + 1) * sizeof(CHAR16);
	if (hdr->NameSize != expected_name_size)
		return CB_SUCCESS;

	ret = rdev_strcmp_wchar_ascii(rdev, hdr_size, hdr->NameSize, name);
	if (ret == CB_EFI_ACCESS_ERROR || ret == CB_EFI_VS_CORRUPTED_INVALID)
		return ret;
	if (ret)
		return CB_SUCCESS;

	*matched = true;
	return CB_SUCCESS;
}

static
enum cb_err find_and_copy(struct region_device *rdev, VARIABLE_HEADER *hdr, size_t hdr_size,
			  void *arg, bool *stop)
{
	struct efi_find_args *fa = (struct efi_find_args *)arg;
	bool matched;
	enum cb_err ret;

	ret = match(rdev, hdr, hdr_size, fa->name, fa->guid, &matched);
	if (ret != CB_SUCCESS || !matched)
		return ret;

	*stop = true;
	if (fa->capacity < hdr->DataSize)
		return CB_EFI_BUFFER_TOO_SMALL;

	if (hdr->DataSize &&
	    rdev_readat(rdev, fa->data, hdr_size + hdr->NameSize, hdr->DataSize) !=
			hdr->DataSize)
		return CB_EFI_ACCESS_ERROR;

	*(fa->size) = hdr->DataSize;
	return CB_SUCCESS;
}

struct efi_find_compare_args {
	const EFI_GUID *guid;
	const char *name;
	uint32_t size;
	void *data;
	uint32_t attributes;
	bool match;
};

static
enum cb_err find_and_compare(struct region_device *rdev, VARIABLE_HEADER *hdr, size_t hdr_size,
			     void *arg, bool *stop)
{
	struct efi_find_compare_args *fa = (struct efi_find_compare_args *)arg;
	bool matched;
	int compare;
	enum cb_err ret;

	ret = match(rdev, hdr, hdr_size, fa->name, fa->guid, &matched);
	if (ret != CB_SUCCESS || !matched)
		return ret;

	*stop = true;
	/* This writer cannot update authenticated or other special variables. */
	if (hdr->Attributes & ~VARIABLE_ATTRIBUTE_NV_BS_RT)
		return CB_ERR_NOT_IMPLEMENTED;

	fa->attributes = hdr->Attributes;
	if (!(fa->attributes & EFI_VARIABLE_NON_VOLATILE) ||
	    !(fa->attributes & EFI_VARIABLE_BOOTSERVICE_ACCESS))
		fa->attributes = VARIABLE_ATTRIBUTE_NV_BS_RT;
	if (fa->size != hdr->DataSize) {
		fa->match = false;
		return CB_SUCCESS;
	}

	compare = rdev_memcmp(rdev, hdr_size + hdr->NameSize, fa->data, hdr->DataSize);
	if (compare == CB_EFI_ACCESS_ERROR)
		return CB_EFI_ACCESS_ERROR;
	fa->match = fa->attributes == hdr->Attributes && compare == 0;

	return CB_SUCCESS;
}

static enum cb_err noop(struct region_device *rdev, VARIABLE_HEADER *hdr, size_t hdr_size,
			void *arg, bool *stop)
{
	/* Does nothing. */
	return CB_SUCCESS;
}

static enum cb_err print_var(struct region_device *rdev, VARIABLE_HEADER *hdr, size_t hdr_size,
			     void *arg, bool *stop)
{
	uint8_t buf[16];
	size_t len, i;

	printk(BIOS_DEBUG, "%08zx: Var ", region_device_offset(rdev));
	print_guid(BIOS_DEBUG, &hdr->VendorGuid);

	printk(BIOS_DEBUG, "-");

	if (rdev_print_wchar(BIOS_DEBUG, rdev, hdr_size) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;

	printk(BIOS_DEBUG, ", State %02x, Size %02x\n", hdr->State, hdr->DataSize);

	if (hdr->DataSize && hdr->NameSize) {
		len = sizeof(buf) < hdr->DataSize ? sizeof(buf) : hdr->DataSize;
		if (rdev_readat(rdev, buf, hdr_size + hdr->NameSize, len) != len)
			return CB_EFI_ACCESS_ERROR;
		printk(BIOS_DEBUG, "  Data: ");

		for (i = 0; i < len; i++)
			printk(BIOS_DEBUG, "0x%02x ", buf[i]);

		if (hdr->DataSize > len)
			printk(BIOS_DEBUG, "...");

		printk(BIOS_DEBUG, "\n");
	}

	return CB_SUCCESS;
}

static bool variable_state_is_valid(uint8_t state)
{
	return state == UINT8_MAX || state == VAR_HEADER_VALID_ONLY || state == VAR_ADDED ||
		state == (VAR_IN_DELETED_TRANSITION & VAR_ADDED) ||
		state == (VAR_DELETED & VAR_ADDED) ||
		state == (VAR_DELETED & VAR_IN_DELETED_TRANSITION & VAR_ADDED);
}

static size_t record_header_size(bool authenticated)
{
	return authenticated ? sizeof(AUTHENTICATED_VARIABLE_HEADER) : sizeof(VARIABLE_HEADER);
}

static size_t record_fields(bool authenticated)
{
	return authenticated ? offsetof(AUTHENTICATED_VARIABLE_HEADER, NameSize) :
		offsetof(VARIABLE_HEADER, NameSize);
}

/* EFI variable records have no internal padding and end on a four-byte boundary. */
static bool efi_variable_record_bounds(size_t header, size_t name, size_t data,
	size_t *length)
{
	size_t end;

	if (__builtin_add_overflow(header, name, &end) ||
	    __builtin_add_overflow(end, data, &end) ||
	    __builtin_add_overflow(end, 3, &end))
		return false;
	*length = end & ~(size_t)3;
	return true;
}

struct efi_record_cursor {
	const struct region_device *region;
	size_t size;
	size_t offset;
	bool authenticated;
};

enum efi_record_status {
	EFI_RECORD_OK,
	EFI_RECORD_NO_HEADER,
	EFI_RECORD_BAD_BOUNDS,
	EFI_RECORD_CORRUPT,
	EFI_RECORD_IO_ERROR,
};

struct efi_record {
	size_t size;
	uint32_t name_size;
	uint32_t data_size;
	uint32_t attributes;
	uint8_t guid[16];
	uint8_t state;
};

static enum efi_record_status efi_record_read(struct efi_record_cursor *cursor,
	struct efi_record *record)
{
	const bool authenticated = cursor->authenticated;
	const size_t header = record_header_size(authenticated);
	const size_t fields = record_fields(authenticated);
	uint8_t buffer[sizeof(AUTHENTICATED_VARIABLE_HEADER)];

	if (cursor->offset > cursor->size || header > cursor->size - cursor->offset)
		return EFI_RECORD_NO_HEADER;
	if (rdev_readat(cursor->region, buffer, cursor->offset, header) != header)
		return EFI_RECORD_IO_ERROR;
	if (read_le16(buffer) != VARIABLE_DATA)
		return EFI_RECORD_NO_HEADER;
	*record = (struct efi_record) {
		.state = buffer[2], .attributes = read_le32(buffer + 4),
		.name_size = read_le32(buffer + fields),
		.data_size = read_le32(buffer + fields + 4),
	};
	memcpy(record->guid, buffer + fields + 8, sizeof(record->guid));
	if (record->name_size < sizeof(CHAR16) || record->name_size % sizeof(CHAR16) ||
	    !efi_variable_record_bounds(header, record->name_size, record->data_size,
					&record->size) ||
	    record->size > cursor->size - cursor->offset)
		return EFI_RECORD_BAD_BOUNDS;
	cursor->offset += record->size;
	return variable_state_is_valid(buffer[2]) ? EFI_RECORD_OK : EFI_RECORD_CORRUPT;
}

static void efi_record_format_header(void *header, bool authenticated, uint32_t attributes,
	uint32_t name_size, uint32_t data_size, const void *guid)
{
	uint8_t *bytes = header;
	const size_t fields = record_fields(authenticated);

	memset(bytes, 0xff, record_header_size(authenticated));
	write_le16(bytes, VARIABLE_DATA);
	bytes[2] = 0xff;
	write_le32(bytes + 4, attributes);
	write_le32(bytes + fields, name_size);
	write_le32(bytes + fields + 4, data_size);
	memcpy(bytes + fields + 8, guid, sizeof(EFI_GUID));
}

/*
 * How much of the unused space after the last record to check. A lookup only
 * needs to know that no partially written record follows, like the EDK2
 * variable driver, which checks the whole unused space at initialization.
 * Appending a record requires the whole unused space to be erased. Checking
 * it on every lookup is slow, as the store is usually mostly unused.
 */
enum unused_space_check {
	CHECK_UNUSED_NEXT_HEADER,
	CHECK_UNUSED_ALL,
};

static enum cb_err check_unused_space(const struct region_device *rdev,
				      size_t header_size,
				      enum unused_space_check check)
{
	size_t size = region_device_sz(rdev);
	bool erased;
	enum cb_err ret;

	if (check == CHECK_UNUSED_NEXT_HEADER)
		size = MIN(size, header_size);
	ret = region_is_erased(rdev, size, &erased);
	if (ret != CB_SUCCESS)
		return ret;

	return erased ? CB_SUCCESS : CB_EFI_VS_CORRUPTED_INVALID;
}

static enum cb_err walk_variables(struct region_device *rdev,
				  bool auth_format,
				  enum cb_err (*walker)(struct region_device *rdev,
						   VARIABLE_HEADER *hdr,
						   size_t hdr_size,
						   void *arg,
						   bool *stop),
				  void *walker_arg, bool *full,
				  enum unused_space_check check)
{
	struct efi_record_cursor cursor = {
		.region = rdev, .size = region_device_sz(rdev),
		.authenticated = auth_format,
	};
	const size_t header_size = record_header_size(auth_format);
	bool stopped = false, found_added = false;
	enum cb_err result = CB_EFI_OPTION_NOT_FOUND;
	struct region_device selected;

	if (full)
		*full = false;

	do {
		const size_t offset = cursor.offset;
		/* A write cut short after the match doesn't change the match */
		const bool lookup_done = stopped && check == CHECK_UNUSED_NEXT_HEADER;
		struct region_device current;
		struct efi_record record;
		enum efi_record_status status = efi_record_read(&cursor, &record);

		if (status == EFI_RECORD_IO_ERROR ||
		    rdev_chain(&current, rdev, offset, cursor.size - offset))
			return CB_EFI_ACCESS_ERROR;
		if (status == EFI_RECORD_NO_HEADER) {
			enum cb_err ret = check_unused_space(&current, header_size, check);

			if (ret == CB_EFI_VS_CORRUPTED_INVALID && lookup_done)
				break;
			if (ret != CB_SUCCESS)
				return ret;
			if (!stopped)
				selected = current;
			break;
		}
		if (status != EFI_RECORD_OK) {
			if (lookup_done)
				break;
			return CB_EFI_VS_CORRUPTED_INVALID;
		}

		VARIABLE_HEADER hdr = {
			.State = record.state, .Attributes = record.attributes,
			.NameSize = record.name_size, .DataSize = record.data_size,
		};
		memcpy(&hdr.VendorGuid, record.guid, sizeof(hdr.VendorGuid));

		printk(BIOS_SPEW, "Found variable with state %02x and ", hdr.State);
		print_guid(BIOS_SPEW, &hdr.VendorGuid);
		printk(BIOS_SPEW, "\n");

		/* The header is written before its state, name and data. */
		if (hdr.State != UINT8_MAX && hdr.State != VAR_HEADER_VALID_ONLY) {
			CHAR16 terminator;
			if (rdev_readat(&current, &terminator, header_size + hdr.NameSize -
			    sizeof(terminator), sizeof(terminator)) != sizeof(terminator))
				return CB_EFI_ACCESS_ERROR;
			if (terminator)
				return CB_EFI_VS_CORRUPTED_INVALID;

			if (!found_added) {
				bool stop = false;
				enum cb_err ret =
					walker(&current, &hdr, header_size, walker_arg, &stop);

				if (ret != CB_SUCCESS && !stop)
					return ret;
				if (stop) {
					selected = current;
					stopped = true;
					result = ret;
					found_added = hdr.State == VAR_ADDED;
				}
			}
		}
		if (cursor.offset == cursor.size) {
			if (full)
				*full = true;
			if (!stopped)
				selected = current;
			break;
		}
	} while (true);
	*rdev = selected;
	return result;
}

static enum cb_err efi_fv_init(struct region_device *rdev, bool *auth_format)
{
	EFI_FIRMWARE_VOLUME_HEADER fv_hdr;
	enum cb_err ret;

	/* With no valid bank, the region may still hold a readable EDK2 store */
	if (CONFIG(ASS) && ass_bank_select(rdev, rdev) == CB_EFI_ACCESS_ERROR)
		return CB_EFI_ACCESS_ERROR;

	ret = validate_fv_header(rdev, &fv_hdr);
	if (ret != CB_SUCCESS) {
		printk(BIOS_WARNING, PREFIX "Failed to validate firmware header\n");

		return ret;
	}
	ret = validate_variable_store_header(&fv_hdr, rdev, auth_format);
	if (ret != CB_SUCCESS)
		printk(BIOS_WARNING, PREFIX "Failed to validate variable store header\n");

	return ret;
}

enum cb_err efi_fv_print_options(const struct region_device *rdev)
{
	enum cb_err ret;
	bool auth_format;
	struct region_device store_rdev = *rdev;

	ret = efi_fv_init(&store_rdev, &auth_format);
	if (ret != CB_SUCCESS)
		return ret;

	return walk_variables(&store_rdev, auth_format, print_var, NULL, NULL,
			      CHECK_UNUSED_NEXT_HEADER);
}

/*
 * efi_fv_get_option
 * - writes up to *size bytes into a buffer pointed to by *dest
 * - on success, updates *size to the actual number of bytes written
 * - rdev is the spi flash region to operate on
 * - the FVH and variable store header must have been initialized by a third party
 */
enum cb_err efi_fv_get_option(const struct region_device *rdev,
			      const EFI_GUID *guid,
			      const char *name,
			      void *dest,
			      uint32_t *size)
{
	struct efi_find_args args;
	bool auth_format;
	enum cb_err ret;
	struct region_device store_rdev = *rdev;

	ret = efi_fv_init(&store_rdev, &auth_format);
	if (ret != CB_SUCCESS)
		return ret;

	args.guid = guid;
	args.name = name;
	args.size = size;
	args.capacity = *size;
	args.data = dest;

	return walk_variables(&store_rdev, auth_format, find_and_copy, &args, NULL,
			      CHECK_UNUSED_NEXT_HEADER);
}

static enum cb_err write_state(const struct region_device *rdev, size_t record, uint8_t state)
{
	return efi_region_write(rdev, record + offsetof(VARIABLE_HEADER, State), &state,
			       sizeof(state));
}

/* One variable to write. The name is UTF-16 and name_size counts the terminator */
struct efi_new_record {
	const void *guid;
	const void *name;
	const void *data;
	uint32_t name_size;
	uint32_t data_size;
	uint32_t attributes;
};

#define EFI_NO_RECORD SIZE_MAX

static enum cb_err append_record(const struct region_device *rdev, bool auth_format,
				 size_t offset, const struct efi_new_record *new)
{
	const size_t header_size = record_header_size(auth_format);
	uint8_t header[sizeof(AUTHENTICATED_VARIABLE_HEADER)];

	efi_record_format_header(header, auth_format, new->attributes, new->name_size,
				 new->data_size, new->guid);
	if (efi_region_write(rdev, offset, header, header_size) != CB_SUCCESS ||
	    write_state(rdev, offset, VAR_HEADER_VALID_ONLY) != CB_SUCCESS ||
	    efi_region_write(rdev, offset + header_size, new->name,
			    new->name_size) != CB_SUCCESS ||
	    efi_region_write(rdev, offset + header_size + new->name_size, new->data,
			    new->data_size) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;
	return write_state(rdev, offset, VAR_ADDED);
}

/* Until the new record is complete, a reader still finds the old one. */
static enum cb_err efi_record_replace(const struct region_device *rdev, bool auth_format,
			       size_t old, size_t end, const struct efi_new_record *new)
{
	const uint8_t transition = VAR_IN_DELETED_TRANSITION & VAR_ADDED;
	enum cb_err ret;
	size_t size;

	if (!efi_variable_record_bounds(record_header_size(auth_format),
					new->name_size, new->data_size, &size) ||
	    end > region_device_sz(rdev) || size > region_device_sz(rdev) - end)
		return CB_EFI_STORE_FULL;
	if (old != EFI_NO_RECORD) {
		ret = write_state(rdev, old, transition);
		if (ret != CB_SUCCESS)
			return ret;
	}
	ret = append_record(rdev, auth_format, end, new);
	if (ret != CB_SUCCESS)
		return ret;

	return old == EFI_NO_RECORD ? CB_SUCCESS :
		write_state(rdev, old, VAR_DELETED & transition);
}

#define EFI_MAX_OPTION_NAME 128

/*
 * efi_fv_set_option
 * - writes size bytes read from the buffer pointed to by *data
 * - rdev is the spi flash region to operate on
 * - the FVH and variable store header must have been initialized by a third party
 */
enum cb_err efi_fv_set_option(const struct region_device *rdev,
			      const EFI_GUID *guid,
			      const char *name,
			      void *data,
			      uint32_t size)
{
	struct region_device store, found;
	struct efi_find_compare_args args;
	CHAR16 wide_name[EFI_MAX_OPTION_NAME];
	size_t old = EFI_NO_RECORD;
	size_t name_length = strlen(name);
	bool auth_format;
	bool full;
	enum cb_err ret;

	if (name_length >= ARRAY_SIZE(wide_name))
		return CB_ERR_ARG;
	for (size_t i = 0; i <= name_length; i++)
		wide_name[i] = name[i];

	store = *rdev;
	ret = efi_fv_init(&store, &auth_format);
	if (ret != CB_SUCCESS)
		return ret;

	/* Find existing variable */
	args.guid = guid;
	args.name = name;
	args.size = size;
	args.match = false;
	args.data = data;
	args.attributes = VARIABLE_ATTRIBUTE_NV_BS_RT;

	found = store;
	ret = walk_variables(&found, auth_format, find_and_compare, &args, NULL,
			     CHECK_UNUSED_ALL);
	if (ret != CB_SUCCESS && ret != CB_EFI_OPTION_NOT_FOUND)
		return ret;
	if (ret == CB_SUCCESS) {
		printk(BIOS_DEBUG, "found existing variable %s, match = %d\n", name, args.match);
		if (args.match)
			return CB_SUCCESS;
		old = region_device_offset(&found) - region_device_offset(&store);
	}

	/* Walk to end of variable store */
	found = store;
	ret = walk_variables(&found, auth_format, noop, NULL, &full, CHECK_UNUSED_ALL);
	if (ret != CB_EFI_OPTION_NOT_FOUND)
		return ret;
	if (full)
		return CB_EFI_STORE_FULL;

	const struct efi_new_record new = {
		.guid = guid, .name = wide_name, .data = data,
		.name_size = (name_length + 1) * sizeof(CHAR16), .data_size = size,
		.attributes = args.attributes,
	};

	return efi_record_replace(&store, auth_format, old,
				  region_device_offset(&found) - region_device_offset(&store),
				  &new);
}
