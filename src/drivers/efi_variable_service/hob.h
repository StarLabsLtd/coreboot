/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef EFI_VARIABLE_SERVICE_HOB_H
#define EFI_VARIABLE_SERVICE_HOB_H

#include <stddef.h>
#include <types.h>

#include "capsule_limits.h"

#define HOB_RESOURCE_DESCRIPTOR 0x0003
#define RESOURCE_MEMORY_MAPPED_IO 1
#define EFI_VARIABLE_SERVICE_INFO_REVISION 3

struct efi_guid {
	uint32_t data1;
	uint16_t data2;
	uint16_t data3;
	uint8_t data4[8];
} __packed;

struct hob_header {
	uint16_t type;
	uint16_t length;
	uint32_t reserved;
} __packed;

struct hob_resource {
	struct hob_header header;
	struct efi_guid owner;
	uint32_t type;
	uint32_t attributes;
	uint64_t base;
	uint64_t size;
} __packed;

struct service_info_hob {
	uint16_t revision;
	uint16_t size;
	uint32_t reserved;
	uint64_t buffer;
	uint32_t buffer_size;
} __packed;

struct capsule_info_hob {
	uint32_t revision;
	uint32_t size;
	uint32_t flash_size;
	uint32_t block_size;
	uint32_t lowest_supported_version;
	uint8_t image_guid[16];
} __packed;

#define NATIVE_CAPSULE_INFO_REVISION (CONFIG(ASS_VBOOT_AB) ? 2 : 1)
struct native_capsule_info {
	struct capsule_info_hob base;
#if CONFIG(ASS_VBOOT_AB)
	uint32_t boot_slot; /* 1: RW A, 2: RW B, 3: RO recovery. */
#endif
} __packed;

#endif
