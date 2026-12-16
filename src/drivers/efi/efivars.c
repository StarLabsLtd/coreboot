/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <stdint.h>
#include <string.h>
#include <console/console.h>
#include <crc_byte.h>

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

static enum cb_err region_can_complete_initialization(
	const struct region_device *rdev, const struct efi_fv_initial_image *image,
	size_t image_size)
{
	uint8_t buf[64];
	const uint8_t *expected = (const uint8_t *)image;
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

static bool region_starts_with(const struct region_device *rdev,
			       const void *expected, size_t expected_size)
{
	uint8_t buf[64];
	const uint8_t *bytes = expected;
	size_t offset = 0;

	while (offset < expected_size) {
		const size_t size = MIN(sizeof(buf), expected_size - offset);

		if (rdev_readat(rdev, buf, offset, size) != size ||
		    memcmp(buf, bytes + offset, size))
			return false;
		offset += size;
	}

	return true;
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

static bool region_erased(const struct region_device *rdev, size_t offset, size_t size)
{
	struct region_device part;
	bool erased;

	return !rdev_chain(&part, rdev, offset, size) &&
		region_is_erased(&part, size, &erased) == CB_SUCCESS && erased;
}

static bool region_update(const struct region_device *rdev, size_t offset, size_t size,
	const void *data)
{
	struct region_device part;

	if (!data)
		return rdev_eraseat(rdev, offset, size) == size &&
			region_erased(rdev, offset, size);
	return rdev_writeat(rdev, data, offset, size) == size &&
		!rdev_chain(&part, rdev, offset, size) && region_starts_with(&part, data, size);
}

static enum cb_err probe_store_block_size(const struct region_device *rdev, size_t preferred,
					 size_t *block_size);

static void format_fv(struct efi_fv_initial_image *out, size_t region_size,
	size_t block_size, size_t number_of_blocks, size_t variable_size)
{
	struct efi_fv_initial_image image;
	uint16_t checksum = 0;

	memset(&image, 0, sizeof(image));
	image.volume.fv.FileSystemGuid = EfiSystemNvDataFvGuid;
	image.volume.fv.FvLength = region_size;
	image.volume.fv.Signature = EFI_FVH_SIGNATURE;
	image.volume.fv.Attributes = EFI_FVB2_READ_ENABLED_CAP | EFI_FVB2_READ_STATUS |
		EFI_FVB2_WRITE_ENABLED_CAP | EFI_FVB2_WRITE_STATUS |
		EFI_FVB2_STICKY_WRITE | EFI_FVB2_MEMORY_MAPPED | EFI_FVB2_ERASE_POLARITY;
	image.volume.fv.HeaderLength = sizeof(image.volume);
	image.volume.fv.Revision = EFI_FVH_REVISION;
	image.volume.fv.BlockMap[0].NumBlocks = number_of_blocks;
	image.volume.fv.BlockMap[0].Length = block_size;

	for (size_t i = 0; i < sizeof(image.volume) / sizeof(uint16_t); i++)
		checksum += ((const uint16_t *)&image.volume)[i];
	image.volume.fv.Checksum = -checksum;

	image.store.Signature = EfiAuthenticatedVariableGuid;
	image.store.Size = variable_size - sizeof(image.volume);
	image.store.Format = VARIABLE_STORE_FORMATTED;
	image.store.State = VARIABLE_STORE_HEALTHY;

	memcpy(out, &image, sizeof(image.volume) + sizeof(image.store));
}

bool efi_fv_format_header(void *header, size_t capacity,
	size_t region_size, size_t block_size)
{
	const size_t prefix = EFI_FV_PREFIX_SIZE;

	_Static_assert(offsetof(struct efi_fv_initial_image, store) +
		       sizeof(VARIABLE_STORE_HEADER) == EFI_FV_PREFIX_SIZE,
		       "EFI FV prefix size");
	if (!header || capacity < prefix || (uintptr_t)header > UINTPTR_MAX - prefix ||
	    region_size > UINT32_MAX ||
	    !block_size || region_size % block_size)
		return false;
	const size_t blocks = region_size / block_size;
	if (blocks < EFI_FV_MIN_BLOCKS)
		return false;
	const size_t variable_size = EFI_FV_VARIABLE_SIZE(region_size, block_size);

	if (variable_size < prefix)
		return false;
	format_fv(header, region_size, block_size, blocks, variable_size);
	return true;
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
	if (number_of_blocks < 3 || number_of_blocks > UINT32_MAX)
		return CB_ERR_ARG;
	if (number_of_blocks == 3) {
		size_t existing_block_size;

		/* Admit an existing store or FTW spare without formatting it. */
		ret = probe_store_block_size(rdev, block_size, &existing_block_size);
		if (ret == CB_EFI_ACCESS_ERROR)
			return ret;
		return ret == CB_SUCCESS && existing_block_size == block_size ?
			CB_SUCCESS : CB_ERR_ARG;
	}

	variable_store_size = EFI_FV_VARIABLE_SIZE(region_size, block_size);
	if (variable_store_size <= sizeof(image.volume) + sizeof(image.store))
		return CB_ERR_ARG;
	if (variable_store_size - sizeof(image.volume) > UINT32_MAX)
		return CB_ERR_ARG;

	format_fv(&image, region_size, block_size, number_of_blocks, variable_store_size);

	ret = region_can_complete_initialization(rdev, &image, image_size);
	if (ret != CB_SUCCESS)
		return ret;

	return region_update(rdev, 0, image_size, &image) ? CB_SUCCESS : CB_EFI_ACCESS_ERROR;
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

/* Convert an ASCII string to UTF-16 and write it to the rdev starting at offset. */
static enum cb_err rdev_write_wchar(struct region_device *rdev, size_t offset, const char *msg)
{
	size_t i;
	CHAR16 c;

	/* Convert ASCII to UTF-16 */
	for (i = 0; i < strlen(msg) + 1; i++) {
		c = msg[i];

		if (rdev_writeat(rdev, &c, offset + i * sizeof(c), sizeof(c)) != sizeof(c))
			return CB_EFI_ACCESS_ERROR;
	}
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


static enum cb_err read_fv_header(const struct region_device *rdev,
	EFI_FIRMWARE_VOLUME_HEADER *fw_vol_hdr, size_t volume_size, size_t header_limit,
	bool log_errors)
{
	const size_t minimum_header_size = sizeof(*fw_vol_hdr) +
		sizeof(EFI_FV_BLOCK_MAP_ENTRY);
	uint16_t checksum, data;
	size_t i;

	if (rdev_readat(rdev, fw_vol_hdr, 0, sizeof(*fw_vol_hdr)) != sizeof(*fw_vol_hdr))
		return CB_EFI_ACCESS_ERROR;

	/*
	 * Verify the header revision, header signature, length
	 * Length of FvBlock cannot be 2**64-1
	 * HeaderLength cannot be an odd number
	 */
	if ((fw_vol_hdr->Revision != EFI_FVH_REVISION)
	    || (fw_vol_hdr->Signature != EFI_FVH_SIGNATURE)
	    || (fw_vol_hdr->FvLength > volume_size)
	    || (fw_vol_hdr->HeaderLength > header_limit)
	    || (fw_vol_hdr->HeaderLength < minimum_header_size)
	    || (fw_vol_hdr->HeaderLength > fw_vol_hdr->FvLength)
	    || (fw_vol_hdr->FvLength - fw_vol_hdr->HeaderLength <
		sizeof(VARIABLE_STORE_HEADER))
	    || (fw_vol_hdr->HeaderLength & 1)) {
		if (log_errors)
			printk(BIOS_WARNING, PREFIX "No Firmware Volume header present\n");
		return CB_EFI_FVH_INVALID;
	}

	/* Check the Firmware Volume Guid */
	if (!compare_guid(&fw_vol_hdr->FileSystemGuid, &EfiSystemNvDataFvGuid)) {
		if (log_errors)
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
		if (log_errors)
			printk(BIOS_WARNING, PREFIX "FV checksum is invalid: 0x%X\n", checksum);
		return CB_EFI_CHECKSUM_INVALID;
	}

	return CB_SUCCESS;
}

static enum cb_err validate_block_map(const struct region_device *rdev,
	const EFI_FIRMWARE_VOLUME_HEADER *fw_vol_hdr)
{
	const size_t block_map_offset = offsetof(EFI_FIRMWARE_VOLUME_HEADER, BlockMap);
	EFI_FV_BLOCK_MAP_ENTRY block;
	uint64_t mapped_length = 0;
	bool block_map_terminated = false;

	for (size_t offset = block_map_offset;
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

	return CB_SUCCESS;
}

static enum cb_err validate_fv_header_size(const struct region_device *rdev,
	EFI_FIRMWARE_VOLUME_HEADER *header, size_t volume_size)
{
	enum cb_err ret =
		read_fv_header(rdev, header, volume_size, region_device_sz(rdev), true);

	if (ret != CB_SUCCESS)
		return ret;
	return validate_block_map(rdev, header);
}

static bool store_signature_known(const VARIABLE_STORE_HEADER *header)
{
	return compare_guid(&header->Signature, &EfiVariableGuid) ||
		compare_guid(&header->Signature, &EfiAuthenticatedVariableGuid);
}

static bool auth_store_healthy(const VARIABLE_STORE_HEADER *header)
{
	return compare_guid(&header->Signature, &EfiAuthenticatedVariableGuid) &&
		header->Format == VARIABLE_STORE_FORMATTED &&
		header->State == VARIABLE_STORE_HEALTHY && !header->Reserved &&
		!header->Reserved1;
}

bool efi_auth_store_valid(const void *header)
{
	VARIABLE_STORE_HEADER store;

	memcpy(&store, header, sizeof(store));
	return auth_store_healthy(&store);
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
	if (!store_signature_known(&hdr)) {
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
	uint32_t *attributes;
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
	if (fa->attributes)
		*fa->attributes = hdr->Attributes;
	return CB_SUCCESS;
}

struct efi_find_compare_args {
	const EFI_GUID *guid;
	const char *name;
	uint32_t size;
	void *data;
	uint32_t attributes;
	bool match;
	bool found_added;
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

	if (fa->found_added)
		return CB_EFI_VS_CORRUPTED_INVALID;
	fa->found_added = hdr->State == VAR_ADDED;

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

enum efi_record_status efi_record_read(struct efi_record_cursor *cursor,
	struct efi_record *record)
{
	const bool authenticated = cursor->profile != EFI_RECORD_LEGACY_PLAIN;
	const size_t header = record_header_size(authenticated);
	const size_t fields = record_fields(authenticated);
	uint8_t buffer[sizeof(AUTHENTICATED_VARIABLE_HEADER)];
	const uint8_t *bytes = buffer;

	if (cursor->offset > cursor->size || header > cursor->size - cursor->offset)
		return EFI_RECORD_NO_HEADER;
	if (cursor->region) {
		if (rdev_readat(cursor->region, buffer, cursor->offset, header) != header)
			return EFI_RECORD_IO_ERROR;
	} else {
		bytes = cursor->image + cursor->offset;
	}
	if (read_le16(bytes) != VARIABLE_DATA)
		return EFI_RECORD_NO_HEADER;
	if (!variable_state_is_valid(bytes[2]))
		return EFI_RECORD_CORRUPT;

	*record = (struct efi_record) {
		.header_size = header, .state = bytes[2], .attributes = read_le32(bytes + 4),
		.name_size = read_le32(bytes + fields),
		.data_size = read_le32(bytes + fields + 4),
	};
	memcpy(record->guid, bytes + fields + 8, sizeof(record->guid));
	const size_t minimum_name = cursor->profile == EFI_RECORD_ASS ? 4 : 2;
	if (record->name_size < minimum_name || record->name_size % sizeof(CHAR16) ||
	    !efi_variable_record_bounds(header, record->name_size, record->data_size,
					&record->size) ||
	    record->size > cursor->size - cursor->offset)
		return EFI_RECORD_BAD_BOUNDS;
	cursor->offset += record->size;
	return EFI_RECORD_OK;
}

void efi_record_format_header(void *header, bool authenticated, uint32_t attributes,
	uint32_t name_size, uint32_t data_size, const void *guid, const uint8_t *timestamp)
{
	uint8_t *bytes = header;
	const size_t fields = record_fields(authenticated);

	memset(bytes, timestamp ? 0 : 0xff, record_header_size(authenticated));
	write_le16(bytes, VARIABLE_DATA);
	bytes[2] = 0xff;
	write_le32(bytes + 4, attributes);
	if (timestamp)
		memcpy(bytes + 16, timestamp, 16);
	write_le32(bytes + fields, name_size);
	write_le32(bytes + fields + 4, data_size);
	memcpy(bytes + fields + 8, guid, sizeof(EFI_GUID));
}

/*
 * How much of the unused space after the last record to check. A lookup only
 * needs to know that no partially written record follows, like the EDK2
 * variable driver, which checks the whole unused space at initialization.
 * A write checks the entire unused space and looks for duplicate added
 * records. Checking the entire tail on each read would be slow.
 */
enum variable_walk_mode {
	WALK_READ,
	WALK_WRITE,
};

static enum cb_err check_unused_space(const struct region_device *rdev,
				      size_t header_size,
				      enum variable_walk_mode mode)
{
	size_t size = region_device_sz(rdev);
	bool erased;
	enum cb_err ret;

	if (mode == WALK_READ)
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
				  enum variable_walk_mode mode)
{
	struct efi_record_cursor cursor = {
		.region = rdev, .size = region_device_sz(rdev),
		.profile = auth_format ? EFI_RECORD_LEGACY_AUTH : EFI_RECORD_LEGACY_PLAIN,
	};
	const size_t header_size = record_header_size(auth_format);
	bool stopped = false, found_added = false;
	enum cb_err result = CB_EFI_OPTION_NOT_FOUND;
	struct region_device selected;

	if (full)
		*full = false;

	do {
		const size_t offset = cursor.offset;
		struct region_device current;
		struct efi_record record;
		enum efi_record_status status = efi_record_read(&cursor, &record);

		if (status == EFI_RECORD_IO_ERROR ||
		    rdev_chain(&current, rdev, offset, cursor.size - offset))
			return CB_EFI_ACCESS_ERROR;
		if (status == EFI_RECORD_NO_HEADER) {
			enum cb_err ret = check_unused_space(&current, header_size, mode);

			if (ret != CB_SUCCESS)
				return ret;
			if (!stopped)
				selected = current;
			break;
		}
		if (status != EFI_RECORD_OK)
			return CB_EFI_VS_CORRUPTED_INVALID;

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

			if (!found_added || (mode == WALK_WRITE && hdr.State == VAR_ADDED)) {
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

	ret = validate_fv_header_size(rdev, &fv_hdr, region_device_sz(rdev));
	if (ret != CB_SUCCESS) {
		printk(BIOS_WARNING, PREFIX "Failed to validate firmware header\n");

		return ret;
	}
	ret = validate_variable_store_header(&fv_hdr, rdev, auth_format);
	if (ret != CB_SUCCESS)
		printk(BIOS_WARNING, PREFIX "Failed to validate variable store header\n");

	return ret;
}

static enum cb_err validate_store_size(const struct region_device *rdev, size_t volume_size,
				       size_t block_size, bool *auth_format)
{
	EFI_FIRMWARE_VOLUME_HEADER header;
	struct region_device variable_region;
	size_t block_count, variable_size;
	enum cb_err ret;

	if (!rdev || !auth_format || !block_size || block_size > UINT32_MAX ||
	    volume_size % block_size ||
	    volume_size / block_size > UINT32_MAX)
		return CB_ERR_ARG;
	*auth_format = false;
	block_count = volume_size / block_size;
	if (block_count < 3)
		return CB_ERR_ARG;
	variable_size = EFI_FV_VARIABLE_SIZE(volume_size, block_size);
	ret = validate_fv_header_size(rdev, &header, volume_size);
	if (ret != CB_SUCCESS)
		return ret;
	if (header.FvLength != volume_size ||
	    header.BlockMap[0].Length != block_size ||
	    header.BlockMap[0].NumBlocks != block_count)
		return CB_EFI_FVH_INVALID;
	if (header.HeaderLength >= variable_size ||
	    variable_size - header.HeaderLength <= sizeof(VARIABLE_STORE_HEADER))
		return CB_EFI_VS_CORRUPTED_INVALID;
	if (rdev_chain_full(&variable_region, rdev))
		return CB_EFI_ACCESS_ERROR;
	ret = validate_variable_store_header(&header, &variable_region, auth_format);
	if (ret != CB_SUCCESS)
		return ret;
	return region_device_sz(&variable_region) ==
		variable_size - header.HeaderLength - sizeof(VARIABLE_STORE_HEADER) ?
		CB_SUCCESS : CB_EFI_VS_CORRUPTED_INVALID;
}

enum cb_err efi_fv_validate_store(const struct region_device *rdev, size_t block_size,
				 bool *auth_format)
{
	if (!rdev)
		return CB_ERR_ARG;
	return validate_store_size(rdev, region_device_sz(rdev), block_size, auth_format);
}

const uint8_t ass_ftw_working_block_guid[16] = {
	0x2b, 0x29, 0x58, 0x9e, 0x68, 0x7c, 0x7d, 0x49,
	0xa0, 0xce, 0x65, 0x00, 0xfd, 0x9f, 0x1b, 0x95,
};

/* Reflected CRC-32 used for the UEFI FTW workspace header. */
static inline uint32_t ass_ftw_crc32(const uint8_t *data, size_t size)
{
	uint32_t crc = UINT32_MAX;

	while (size--) {
		crc ^= *data++;
		for (unsigned int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & (uint32_t)-(int32_t)(crc & 1U));
	}
	return ~crc;
}

void ass_ftw_workspace_header(uint8_t header[ASS_FTW_WORK_HEADER_SIZE], size_t workspace_size)
{
	memset(header, 0xff, ASS_FTW_WORK_HEADER_SIZE);
	memcpy(header, ass_ftw_working_block_guid, sizeof(ass_ftw_working_block_guid));
	write_le64(header + 24, workspace_size - ASS_FTW_WORK_HEADER_SIZE);
	write_le32(header + 16, ass_ftw_crc32(header, ASS_FTW_WORK_HEADER_SIZE));
}

static uint32_t migration_crc(uint32_t crc, const void *data, size_t size)
{
	const uint8_t *bytes = data;

	while (size--)
		crc = crc32_byte(crc, *bytes++);
	return crc;
}

bool efi_fv_migration_supported(const struct region_device *rdev)
{
	size_t size = region_device_sz(rdev);

	return size <= UINT32_MAX && size >= 4 * EFI_STORE_OLD_BLOCK &&
		!(size % (2 * EFI_STORE_OLD_BLOCK));
}

static int migration_data_crc(const struct region_device *rdev, size_t offset,
			      size_t size, uint8_t *buffer, uint32_t *crc)
{
	*crc = 0;
	while (size) {
		const size_t chunk = MIN(size, EFI_STORE_NEW_BLOCK);

		if (rdev_readat(rdev, buffer, offset, chunk) != chunk)
			return -1;
		*crc = migration_crc(*crc, buffer, chunk);
		offset += chunk;
		size -= chunk;
	}
	return 0;
}

static bool migration_erase(const struct region_device *rdev, size_t offset, size_t size)
{
	for (size_t i = 0; i < size; i += EFI_STORE_NEW_BLOCK)
		if (!region_update(rdev, offset + i, EFI_STORE_NEW_BLOCK, NULL))
			return false;
	return true;
}

/* Staging starts with a blank spare. Replay erases each destination block. */
static bool migration_copy(const struct region_device *rdev, uint8_t *buffer, size_t half,
	const struct efi_fv_initial_image *header)
{
	const size_t block = EFI_STORE_NEW_BLOCK;
	const size_t source = header ? 0 : half;
	const size_t destination = header ? half : 0;
	const size_t source_size = half - (header ? EFI_STORE_OLD_BLOCK : block);

	for (size_t offset = 0; offset < half - block; offset += block) {
		if (offset >= source_size)
			memset(buffer, 0xff, block);
		else if (rdev_readat(rdev, buffer, source + offset, block) != block)
			return false;

		if (!header && !migration_erase(rdev, offset, block))
			return false;
		if (header && !offset)
			memcpy(buffer, header, sizeof(*header));
		if (!region_update(rdev, destination + offset, block, buffer))
			return false;
	}
	return true;
}

static bool migration_write_state(const struct region_device *rdev, size_t journal,
	uint8_t state)
{
	return region_update(rdev, journal + offsetof(struct efi_store_migration, state),
		sizeof(state), &state);
}

static void migration_record(struct efi_store_migration *record, size_t size,
	uint32_t crc, uint8_t state)
{
	memset(record, 0xff, sizeof(*record));
	memcpy(record->magic, EFI_MIGRATION_MAGIC, sizeof(record->magic));
	record->store_size = size;
	record->data_crc = crc;
	record->header_crc =
		migration_crc(0, record, offsetof(struct efi_store_migration, header_crc));
	record->state = state;
}

static bool authenticated_store(const struct region_device *rdev, size_t block_size)
{
	bool authenticated;

	return efi_fv_validate_store(rdev, block_size, &authenticated) == CB_SUCCESS &&
		authenticated;
}

static bool migration_matches_erased_record(const struct efi_store_migration *record,
	size_t size, uint32_t crc)
{
	struct efi_store_migration expected;

	migration_record(&expected, size, crc, EFI_MIGRATION_COMPLETE);
	return efi_store_erased_subset(&expected, record, sizeof(expected));
}

static bool migration_record_erased(const struct efi_store_migration *record)
{
	const uint8_t *bytes = (const uint8_t *)record;

	for (size_t i = 0; i < sizeof(*record); i++)
		if (bytes[i] != UINT8_MAX)
			return false;
	return true;
}

/* Finish publishing the empty workspace while the migration record still exists. */
static bool migration_workspace(const struct region_device *rdev, size_t offset)
{
	uint8_t header[ASS_FTW_WORK_HEADER_SIZE], current[sizeof(header)];
	const uint8_t valid = ASS_FTW_WORK_VALID;

	if (rdev_readat(rdev, current, offset, sizeof(current)) != sizeof(current) ||
	    !region_erased(rdev, offset + sizeof(header), EFI_STORE_NEW_BLOCK - sizeof(header)))
		return false;
	ass_ftw_workspace_header(header, EFI_STORE_NEW_BLOCK);
	if (current[ASS_FTW_WORK_STATE_OFFSET] == valid) {
		header[ASS_FTW_WORK_STATE_OFFSET] = valid;
		return !memcmp(current, header, sizeof(header));
	}

	return efi_store_erased_subset(header, current, sizeof(header)) &&
		region_update(rdev, offset, sizeof(header), header) &&
		region_update(rdev, offset + ASS_FTW_WORK_STATE_OFFSET, sizeof(valid), &valid);
}

enum efi_fv_migration efi_fv_migration_recover(const struct region_device *rdev, void *scratch,
					       size_t scratch_size)
{
	struct efi_store_migration record;
	uint8_t *buffer = scratch;
	const size_t size = region_device_sz(rdev);
	const size_t half = size / 2;
	const size_t image_size = half - EFI_STORE_NEW_BLOCK;
	const size_t journal = size - EFI_STORE_NEW_BLOCK;
	uint32_t crc;

	if (!scratch || scratch_size < EFI_STORE_NEW_BLOCK)
		return EFI_FV_MIGRATION_FAILED;
	/* Small native 4 KiB stores never had the supported legacy layout. */
	if (!efi_fv_migration_supported(rdev))
		return EFI_FV_MIGRATION_NONE;
	if (rdev_readat(rdev, &record, journal, sizeof(record)) !=
	    sizeof(record))
		return EFI_FV_MIGRATION_FAILED;
	if (migration_record_erased(&record))
		return EFI_FV_MIGRATION_NONE;
	/* A torn final erase can only set bits in the completed record. */
	if (authenticated_store(rdev, EFI_STORE_NEW_BLOCK) &&
	    region_erased(rdev, half, image_size) &&
	    !migration_data_crc(rdev, 0, image_size, buffer, &crc) &&
	    migration_matches_erased_record(&record, size, crc) &&
	    region_erased(rdev, journal + sizeof(record), EFI_STORE_NEW_BLOCK - sizeof(record)))
		return migration_workspace(rdev, image_size) &&
			migration_erase(rdev, journal, EFI_STORE_NEW_BLOCK) ?
			EFI_FV_MIGRATION_DONE : EFI_FV_MIGRATION_FAILED;
	if (memcmp(record.magic, EFI_MIGRATION_MAGIC, sizeof(record.magic)) ||
	    record.state == UINT8_MAX)
		return EFI_FV_MIGRATION_NONE;
	if (record.store_size != size ||
	    record.header_crc !=
		    migration_crc(0, &record, offsetof(typeof(record), header_crc)) ||
	    (record.state != EFI_MIGRATION_COMMITTED && record.state != EFI_MIGRATION_COMPLETE))
		return EFI_FV_MIGRATION_FAILED;

	if (record.state == EFI_MIGRATION_COMMITTED) {
		if (migration_data_crc(rdev, half, image_size, buffer, &crc) ||
		    crc != record.data_crc)
			return EFI_FV_MIGRATION_FAILED;
		if (!migration_copy(rdev, buffer, half, NULL) ||
		    !migration_erase(rdev, image_size, EFI_STORE_NEW_BLOCK))
			return EFI_FV_MIGRATION_FAILED;
	}
	if (migration_data_crc(rdev, 0, image_size, buffer, &crc) || crc != record.data_crc ||
	    !authenticated_store(rdev, EFI_STORE_NEW_BLOCK) ||
	    !migration_write_state(rdev, journal, EFI_MIGRATION_COMPLETE) ||
	    !migration_workspace(rdev, image_size))
		return EFI_FV_MIGRATION_FAILED;
	/* Keep the committed record until all other spare blocks are erased. */
	return migration_erase(rdev, half, image_size) &&
		migration_erase(rdev, journal, EFI_STORE_NEW_BLOCK) ?
		EFI_FV_MIGRATION_DONE : EFI_FV_MIGRATION_FAILED;
}

enum efi_fv_migration efi_fv_migrate_4k(const struct region_device *rdev, void *scratch,
					size_t scratch_size)
{
	struct efi_store_migration record;
	struct efi_fv_initial_image header;
	uint8_t *buffer = scratch;
	const size_t size = region_device_sz(rdev);
	const size_t half = size / 2;
	const size_t image_size = half - EFI_STORE_NEW_BLOCK;
	const size_t journal = size - EFI_STORE_NEW_BLOCK;
	_Static_assert(sizeof(header.volume) == EFI_FV_HEADER_SIZE,
		       "Unexpected FV header layout");
	uint32_t crc;

	if (!scratch || scratch_size < EFI_STORE_NEW_BLOCK ||
	    !efi_fv_migration_supported(rdev) ||
	    !authenticated_store(rdev, EFI_STORE_OLD_BLOCK) ||
	    rdev_readat(rdev, &header, 0, sizeof(header)) != sizeof(header))
		return EFI_FV_MIGRATION_FAILED;
	if (header.volume.fv.HeaderLength != sizeof(header.volume))
		return EFI_FV_MIGRATION_NONE;
	/* The caller has already recovered old FTW using the old geometry. */
	efi_store_migration_resize_header((void *)&header, size);

	if (!migration_erase(rdev, half, half) ||
	    !migration_copy(rdev, buffer, half, &header) ||
	    migration_data_crc(rdev, half, image_size, buffer, &crc))
		return EFI_FV_MIGRATION_FAILED;
	migration_record(&record, size, crc, UINT8_MAX);
	if (!region_update(rdev, journal, sizeof(record), &record) ||
	    !migration_write_state(rdev, journal, EFI_MIGRATION_COMMITTED))
		return EFI_FV_MIGRATION_FAILED;
	return efi_fv_migration_recover(rdev, scratch, scratch_size);
}

/* Recovery must use the geometry of the primary or its FTW spare snapshot. */
static enum cb_err probe_store_block_size(const struct region_device *rdev, size_t preferred,
					 size_t *block_size)
{
	const size_t size = region_device_sz(rdev);
	const size_t candidates[] = { preferred, EFI_STORE_OLD_BLOCK };
	bool authenticated;

	if (!block_size || !preferred)
		return CB_ERR_ARG;
	for (size_t copy = 0; copy < 2; copy++) {
		for (size_t i = 0; i < ARRAY_SIZE(candidates); i++) {
			struct region_device spare;
			const size_t block = candidates[i];
			const size_t spare_size = size / block / 2 * block;

			if (copy && (!spare_size ||
			    rdev_chain(&spare, rdev, size - spare_size, spare_size)))
				continue;
			enum cb_err ret = validate_store_size(copy ? &spare : rdev, size,
							    block, &authenticated);
			if (ret == CB_SUCCESS && authenticated) {
				*block_size = candidates[i];
				return CB_SUCCESS;
			}
			if (ret == CB_EFI_ACCESS_ERROR)
				return ret;
		}
	}
	return CB_EFI_FVH_INVALID;
}

/* Accept format headers that may still be usable for recovery. */
static enum cb_err check_format_header(const struct region_device *rdev, size_t size,
				       size_t block_size, size_t variable_size)
{
	EFI_FIRMWARE_VOLUME_HEADER header;
	VARIABLE_STORE_HEADER store;
	const size_t header_limit = MIN(block_size, variable_size) - sizeof(store);
	enum cb_err ret = read_fv_header(rdev, &header, size, header_limit, false);

	if (ret != CB_SUCCESS)
		return ret;
	if (header.FvLength != size || header.HeaderLength > header_limit)
		return CB_EFI_FVH_INVALID;
	if (rdev_readat(rdev, &store, header.HeaderLength, sizeof(store)) != sizeof(store))
		return CB_EFI_ACCESS_ERROR;
	if ((!compare_guid(&store.Signature, &EfiVariableGuid) &&
	     !compare_guid(&store.Signature, &EfiAuthenticatedVariableGuid)) ||
	    store.Size != variable_size - header.HeaderLength)
		return CB_EFI_FVH_INVALID;
	return CB_SUCCESS;
}

enum cb_err efi_fv_reinitialize(const struct region_device *rdev, size_t block_size)
{
	const size_t size = region_device_sz(rdev);
	struct region_device ftw;
	size_t ftw_offset = size;
	bool erased;
	enum cb_err ret;

	if ((block_size != EFI_STORE_NEW_BLOCK && block_size != EFI_STORE_OLD_BLOCK) ||
	    size > UINT32_MAX || size % block_size || size / block_size <= 3)
		return CB_ERR_ARG;

	for (size_t block = EFI_STORE_NEW_BLOCK; block <= EFI_STORE_OLD_BLOCK; block *= 2) {
		const size_t count = size / block;
		const size_t spare_size = count / 2 * block;
		struct region_device spare;

		if (size % block || count < 3)
			continue;
		const size_t variable_size = size - spare_size - block;

		ftw_offset = MIN(ftw_offset, variable_size);
		ret = check_format_header(rdev, size, block, variable_size);
		if (ret == CB_SUCCESS)
			return CB_EFI_FVH_INVALID;
		if (ret == CB_EFI_ACCESS_ERROR)
			return ret;
		if (rdev_chain(&spare, rdev, size - spare_size, spare_size))
			return CB_EFI_ACCESS_ERROR;
		ret = check_format_header(&spare, size, block, variable_size);
		if (ret == CB_SUCCESS)
			return CB_EFI_FVH_INVALID;
		if (ret == CB_EFI_ACCESS_ERROR)
			return ret;
	}

	/* A failed MM startup gives no assurance that FTW recovery ran. */
	if (rdev_chain(&ftw, rdev, ftw_offset, size - ftw_offset) ||
	    region_is_erased(&ftw, size - ftw_offset, &erased) != CB_SUCCESS)
		return CB_EFI_ACCESS_ERROR;
	if (!erased)
		return CB_EFI_FVH_INVALID;

	printk(BIOS_WARNING, PREFIX "Reinitializing corrupt variable store\n");
	if (rdev_eraseat(rdev, 0, size) != size)
		return CB_EFI_ACCESS_ERROR;
	return efi_fv_initialize(rdev, block_size);
}

enum cb_err efi_fv_store_block_size(const struct region_device *rdev, size_t preferred,
				    size_t *block_size)
{
	enum cb_err ret = probe_store_block_size(rdev, preferred, block_size);

	if (ret != CB_EFI_FVH_INVALID)
		return ret;

	*block_size = preferred;
	return CB_SUCCESS;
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
			      WALK_READ);
}

/*
 * efi_fv_get_option
 * - writes up to *size bytes into a buffer pointed to by *dest
 * - on success, updates *size to the actual number of bytes written
 * - rdev is the spi flash region to operate on
 * - the FVH and variable store header must have been initialized by a third party
 */
enum cb_err efi_fv_get_option_with_attributes(const struct region_device *rdev,
	const EFI_GUID *guid, const char *name, void *dest, uint32_t *size,
	uint32_t *attributes)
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
	args.attributes = attributes;
	args.data = dest;

	return walk_variables(&store_rdev, auth_format, find_and_copy, &args, NULL,
			      WALK_READ);
}

enum cb_err efi_fv_get_option(const struct region_device *rdev, const EFI_GUID *guid,
	const char *name, void *dest, uint32_t *size)
{
	return efi_fv_get_option_with_attributes(rdev, guid, name, dest, size, NULL);
}

static enum cb_err write_variable(struct region_device *rdev, bool auth_format,
	const EFI_GUID *guid, const char *name, void *data, size_t size, uint32_t attributes)
{
	const size_t header = record_header_size(auth_format);
	const size_t fields = record_fields(auth_format);
	const size_t state_offset = offsetof(VARIABLE_HEADER, State);
	uint8_t bytes[sizeof(AUTHENTICATED_VARIABLE_HEADER)];
	size_t name_size, total;
	uint8_t state;
	enum cb_err ret;

	if (strlen(name) > SIZE_MAX / sizeof(CHAR16) - 1)
		return CB_ERR_ARG;
	name_size = (strlen(name) + 1) * sizeof(CHAR16);
	if (!efi_variable_record_bounds(header, name_size, size, &total) ||
	    total > region_device_sz(rdev))
		return CB_EFI_STORE_FULL;
	if (rdev_readat(rdev, bytes, 0, header) != header ||
	    read_le16(bytes) != UINT16_MAX || bytes[state_offset] != UINT8_MAX ||
	    read_le32(bytes + 4) != UINT32_MAX || read_le32(bytes + fields) != UINT32_MAX ||
	    read_le32(bytes + fields + 4) != UINT32_MAX)
		return CB_EFI_ACCESS_ERROR;

	efi_record_format_header(bytes, auth_format, attributes, name_size, size, guid, NULL);
	state = VAR_HEADER_VALID_ONLY;
	if (rdev_writeat(rdev, bytes, 0, header) != header ||
	    rdev_writeat(rdev, &state, state_offset, 1) != 1)
		return CB_EFI_ACCESS_ERROR;
	ret = rdev_write_wchar(rdev, header, name);
	if (ret != CB_SUCCESS)
		return ret;
	state = VAR_ADDED;
	if (rdev_writeat(rdev, data, header + name_size, size) != size ||
	    rdev_writeat(rdev, &state, state_offset, 1) != 1)
		return CB_EFI_ACCESS_ERROR;
	return CB_SUCCESS;
}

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
	struct region_device rdev_old;
	struct region_device store_rdev = *rdev;
	struct efi_find_compare_args args;
	bool found_existing;
	bool full;
	VARIABLE_HEADER hdr;
	bool auth_format;
	enum cb_err ret;

	ret = efi_fv_init(&store_rdev, &auth_format);
	if (ret != CB_SUCCESS)
		return ret;

	/* Find existing variable */
	args.guid = guid;
	args.name = name;
	args.size = size;
	args.match = false;
	args.found_added = false;
	args.data = data;
	args.attributes = VARIABLE_ATTRIBUTE_NV_BS_RT;

	ret = walk_variables(&store_rdev, auth_format, find_and_compare, &args, NULL,
			     WALK_WRITE);
	if (ret != CB_SUCCESS && ret != CB_EFI_OPTION_NOT_FOUND)
		return ret;
	found_existing = ret == CB_SUCCESS;

	if (found_existing) {
		printk(BIOS_DEBUG, "found existing variable %s, match = %d\n", name, args.match);

		if (args.match)
			return CB_SUCCESS;

		rdev_old = store_rdev;

		/* Mark as to be deleted */
		hdr.State = VAR_IN_DELETED_TRANSITION & VAR_ADDED;
		if (rdev_writeat(&store_rdev, &hdr.State, offsetof(VARIABLE_HEADER, State),
			sizeof(hdr.State)) != sizeof(hdr.State))
			return CB_EFI_ACCESS_ERROR;
	}

	/* Walk to end of variable store */
	ret = walk_variables(&store_rdev, auth_format, noop, NULL, &full, WALK_WRITE);
	if (ret != CB_EFI_OPTION_NOT_FOUND)
		return ret;
	if (full)
		return CB_EFI_STORE_FULL;

	/* Now append new variable:
	 * 1. Write the header without State field.
	 * 2. Write the State field and set it to HEADER_VALID.
	 * 3. Write data
	 * 4. Write the State field and set it to VAR_ADDED
	 */

	ret = write_variable(&store_rdev, auth_format, guid, name, data, size, args.attributes);
	if (ret != CB_SUCCESS)
		return ret;

	if (found_existing) {
		/* Mark old variable as deleted */
		hdr.State = VAR_DELETED & VAR_IN_DELETED_TRANSITION & VAR_ADDED;
		if (rdev_writeat(&rdev_old, &hdr.State, offsetof(VARIABLE_HEADER, State),
			sizeof(hdr.State)) != sizeof(hdr.State))
			return CB_EFI_ACCESS_ERROR;
	}

	return CB_SUCCESS;
}

bool efi_fv_geometry(struct efi_fv_geometry *geometry,
	size_t region_size, size_t block_size)
{
	memset(geometry, 0, sizeof(*geometry));
	if (!block_size || region_size > UINT32_MAX || region_size % block_size)
		return false;
	const size_t blocks = region_size / block_size;

	if (blocks < EFI_FV_MIN_BLOCKS)
		return false;

	const size_t variable_size = EFI_FV_VARIABLE_SIZE(region_size, block_size);
	const size_t spare_offset = variable_size + block_size;
	const size_t spare_size = region_size - spare_offset;

	*geometry = (struct efi_fv_geometry) {
		.block_size = block_size,
		.block_count = blocks,
		.variable_size = variable_size,
		.working_offset = variable_size,
		.working_size = block_size,
		.spare_offset = spare_offset,
		.spare_size = spare_size,
	};
	return true;
}
