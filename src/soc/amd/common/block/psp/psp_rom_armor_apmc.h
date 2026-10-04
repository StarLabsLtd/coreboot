/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef AMD_BLOCK_PSP_ROM_ARMOR_APMC_H
#define AMD_BLOCK_PSP_ROM_ARMOR_APMC_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* ROM Armor APM sub-commands */
enum rom_armor_apm_cmd {
	ROM_ARMOR_APM_CMD_INIT = 1,
	ROM_ARMOR_APM_CMD_WRITE = 3,
	ROM_ARMOR_APM_CMD_ERASE = 4,
	ROM_ARMOR_APM_CMD_SHUTDOWN = 5,
};

/* Return values */
enum rom_armor_apm_result {
	ROM_ARMOR_RET_SUCCESS = 0,
	ROM_ARMOR_RET_FAILURE,
	ROM_ARMOR_RET_SHUTDOWN,
	ROM_ARMOR_RET_NOT_INITIALIZED,
	ROM_ARMOR_RET_UNSUPPORTED,
};

/* An enforced INIT returns the usable flash size with this bit set. */
#define ROM_ARMOR_RET_FLASH_SIZE (1U << 31)

struct region_device;

ssize_t psp_rom_armor_mmap_readat(const struct region_device *rd, void *buf,
				 size_t offset, size_t length);
void psp_rom_armor_invalidate_mmap(size_t offset, size_t length);

/* Parameter structures for ROM Armor operations */
struct rom_armor_params_init {
	bool allow_direct_flash;
	bool capsule_update;	/* 1 for capsule update/recovery mode, 0 otherwise */
};

struct rom_armor_params_write {
	const void *buf;
	size_t offset;
	size_t size;
};

struct rom_armor_params_erase {
	size_t offset;
	size_t size;
};

#endif /* AMD_BLOCK_PSP_ROM_ARMOR_APMC_H */
