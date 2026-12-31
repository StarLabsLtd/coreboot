/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/psp.h>
#include <boot_device.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <stdint.h>
#include <string.h>
#include <types.h>
#include "psp_def.h"
#include "psp_rom_armor_apmc.h"

static u8 transfer_buffer[4 * KiB] __aligned(32);

/* Offset of the flash block that transfer_buffer holds, if any. */
#define NO_BLOCK UINT32_MAX
static uint32_t cached_block = NO_BLOCK;

/*
 * Read the SPI flash via ROM Armor 2, which blocks the memory mapped flash. The PSP can stop
 * answering on a short unaligned read, so only read whole blocks and keep the last one.
 */
static ssize_t psp_rom_armor_spi_readat(const struct region_device *rd, void *buf,
					size_t offset, size_t len)
{
	struct mbox_rom_armor_flash_command cmd = {
		.transaction = RA_READ,
		.buffer_ptr = (uintptr_t)transfer_buffer,
		.size = sizeof(transfer_buffer),
	};
	size_t size;

	for (size_t done = 0; done < len; done += size) {
		const size_t skip = (offset + done) % sizeof(transfer_buffer);

		size = MIN(len - done, sizeof(transfer_buffer) - skip);
		cmd.offset = offset + done - skip;
		if (cached_block != cmd.offset) {
			cached_block = NO_BLOCK;
			if (psp_rom_armor_spi_transaction(&cmd) < 0) {
				printk(BIOS_ERR, "ROM Armor rdev_ops: Read transaction failed\n");
				return -1;
			}
			cached_block = cmd.offset;
		}
		memcpy((uint8_t *)buf + done, transfer_buffer + skip, size);
	}

	return len;
}

/*
 * Write data to the SPI flash via ROM Armor
 *
 * Chunks the write into 4KB blocks and communicates with PSP
 * to perform write operations through ROM Armor3 protocol.
 */
static ssize_t psp_rom_armor_spi_writeat(const struct region_device *rd, const void *buf,
					 size_t offset, size_t len)
{
	struct mbox_rom_armor_flash_command cmd = {
		.transaction = RA_WRITE,
		.buffer_ptr = (uintptr_t)transfer_buffer,
		.offset = offset,
		.read_back = 0,
	};
	uint32_t byte_counter;
	const uint8_t *current_buffer;

	printk(BIOS_DEBUG, "ROM Armor rdev_ops: Write offset=0x%zx, len=0x%zx\n",
	       offset, len);

	if (!buf || len == 0) {
		printk(BIOS_ERR, "ROM Armor rdev_ops: Invalid write parameters\n");
		return -1;
	}
	if (len > region_device_sz(&rom_armor_smm_rw) ||
	    offset > region_device_sz(&rom_armor_smm_rw) ||
	    (offset + len) > region_device_sz(&rom_armor_smm_rw)) {
		printk(BIOS_ERR, "ROM Armor rdev_ops: Write range exceeds flash size\n");
		return -1;
	}

	cached_block = NO_BLOCK;

	/* Process write in 4KB chunks */
	for (byte_counter = 0; byte_counter < len; ) {
		current_buffer = (const uint8_t *)buf + byte_counter;
		cmd.size = MIN(len - byte_counter, sizeof(transfer_buffer));

		printk(BIOS_SPEW, "  Write chunk: addr=0x%x, len=0x%x\n",
		       cmd.offset, cmd.size);

		/* Copy data to mailbox buffer */
		memcpy(transfer_buffer, current_buffer, cmd.size);

		int ret = psp_rom_armor_spi_transaction(&cmd);
		/* A failed write may still have changed part of the chunk. */
		if (CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR3))
			psp_rom_armor_invalidate_mmap(cmd.offset, cmd.size);
		if (ret < 0) {
			printk(BIOS_ERR, "ROM Armor rdev_ops: Write transaction failed\n");
			return -1;
		}

		byte_counter += cmd.size;
		cmd.offset += cmd.size;
	}

	printk(BIOS_DEBUG, "ROM Armor rdev_ops: Write complete\n");
	return len;
}

/*
 * Erase SPI flash sectors via ROM Armor
 *
 * Supports both 4KB and 64KB erase block sizes for efficiency.
 * Uses PSP firmware to perform erase operations through ROM Armor3 protocol.
 */
static ssize_t psp_rom_armor_spi_eraseat(const struct region_device *rd,
					 size_t offset, size_t len)
{
	struct mbox_rom_armor_flash_command cmd = {
		.transaction = RA_ERASE,
		.buffer_ptr = (uintptr_t)transfer_buffer, /* Unused, but MUST not be NULL! */
		.offset = offset,
		.read_back = 0,
	};

	printk(BIOS_DEBUG, "ROM Armor rdev_ops: Erase offset=0x%zx, len=0x%zx\n",
	       offset, len);

	if (len == 0 || !IS_ALIGNED(len, 4 * KiB) || !IS_ALIGNED(offset, 4 * KiB)) {
		printk(BIOS_ERR, "ROM Armor rdev_ops: Invalid erase parameters\n");
		return -1;
	}
	if (len > region_device_sz(&rom_armor_smm_rw) ||
	    offset > region_device_sz(&rom_armor_smm_rw) ||
	    (offset + len) > region_device_sz(&rom_armor_smm_rw)) {
		printk(BIOS_ERR, "ROM Armor rdev_ops: Erase range exceeds flash size\n");
		return -1;
	}

	cached_block = NO_BLOCK;

	for (ssize_t remaining = len; remaining;) {
		/*
		 * Use 64KB erase when:
		 * - Feature is enabled
		 * - Address is 64KB aligned
		 * - Enough blocks remain (16 x 4KB = 64KB)
		 */
		if (CONFIG(SOC_AMD_PSP_ROM_ARMOR_64K_ERASE) &&
		    IS_ALIGNED(cmd.offset, 64 * KiB) &&
		    (remaining >= (64 * KiB))) {
			cmd.size = 64 * KiB;
			printk(BIOS_SPEW, "ROM Armor rdev_ops: Erase 64KB at 0x%x\n", cmd.offset);
		} else {
			/* TODO: Figure out when 4KiB is an architecture-specific limitation. */
			cmd.size = 4 * KiB;
			printk(BIOS_SPEW, "ROM Armor rdev_ops: Erase 4KB at 0x%x\n", cmd.offset);
		}

		int ret = psp_rom_armor_spi_transaction(&cmd);
		if (CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR3))
			psp_rom_armor_invalidate_mmap(cmd.offset, cmd.size);
		if (ret < 0) {
			printk(BIOS_ERR, "ROM Armor rdev_ops: Erase transaction failed: %d\n", ret);
			return ret;
		}
		cmd.offset += cmd.size;
		remaining -= cmd.size;
	}

	printk(BIOS_DEBUG, "ROM Armor rdev_ops: Erase complete\n");
	return len;
}

/* Rom Armor flash ops are only accessible in SMM. ROM Armor 3 reads through the mapping. */
static const struct region_device_ops rom_armor_spi_flash_ops = {
	.mmap = NULL,
	.munmap = NULL,
	.readat = CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR2) ?
		psp_rom_armor_spi_readat : psp_rom_armor_mmap_readat,
	.writeat = psp_rom_armor_spi_writeat,
	.eraseat = psp_rom_armor_spi_eraseat,
};

struct region_device rom_armor_smm_rw =
	REGION_DEV_INIT(&rom_armor_spi_flash_ops, 0, CONFIG_ROM_SIZE);

/*
 * SMM handler for ROM Armor operations
 * Called from APMC SMI handler with parameters passed via CPU registers
 */
static bool shutdown;
static bool initialized;

/* Check and use a private copy, so the caller cannot change it in between. */
static bool copy_params(void *copy, const void *param, size_t size)
{
	if (smm_points_to_smram(param, size))
		return false;
	memcpy(copy, param, size);
	return true;
}

uint32_t rom_armor_exec(uint8_t command, void *param)
{
	ssize_t ret;
	size_t flash_size = 0;

	/* After shutdown don't respond to requests */
	if (shutdown)
		return ROM_ARMOR_RET_SHUTDOWN;

	/* Shutdown command doesn't need param */
	if (!param && command != ROM_ARMOR_APM_CMD_SHUTDOWN)
		return ROM_ARMOR_RET_FAILURE;

	switch (command) {
	case ROM_ARMOR_APM_CMD_INIT: {
		struct rom_armor_params_init params;

		if (!copy_params(&params, param, sizeof(params)))
			return ROM_ARMOR_RET_FAILURE;
		if (initialized)
			return ROM_ARMOR_RET_FAILURE;

		printk(BIOS_DEBUG, "%s: Init command received (capsule_update=%d)\n",
		       __func__, params.capsule_update);

		/* LPC registers become inaccessible after ROM Armor takes ownership. */
		boot_device_ro();

		if (psp_rom_armor_enter_smm_mode(params.capsule_update, &flash_size) != 0) {
			printk(BIOS_ERR, "%s: Failed to enter SMM mode\n", __func__);
			return ROM_ARMOR_RET_FAILURE;
		}
		if (CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR2))
			psp_rom_armor2_entered();
		/* Sanity check HSTI status */
		if (!psp_get_hsti_state_rom_armor_enforced())
			return ROM_ARMOR_RET_FAILURE;

		printk(BIOS_INFO, "%s: Initialized with flash size 0x%zx\n", __func__, flash_size);
		if (region_device_sz(&rom_armor_smm_rw) != flash_size) {
			printk(BIOS_ERR, "%s: Flash size 0x%zx doesn't match CONFIG_ROM_SIZE!\n",
			       __func__, flash_size);
			rom_armor_smm_rw.region.size = flash_size;
		}

		initialized = true;

		return ROM_ARMOR_RET_SUCCESS;
	}
	case ROM_ARMOR_APM_CMD_READ: {
		struct rom_armor_params_read params;

		if (!CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR2))
			return ROM_ARMOR_RET_UNSUPPORTED;
		if (!initialized)
			return ROM_ARMOR_RET_NOT_INITIALIZED;
		if (!copy_params(&params, param, sizeof(params)))
			return ROM_ARMOR_RET_FAILURE;

		/* Validate parameters. rdev_readat() checks the flash range. */
		if (!params.buf || !params.size ||
		    smm_points_to_smram(params.buf, params.size))
			return ROM_ARMOR_RET_FAILURE;

		ret = rdev_readat(&rom_armor_smm_rw, params.buf, params.offset, params.size);
		return (ret == (ssize_t)params.size) ? ROM_ARMOR_RET_SUCCESS :
							ROM_ARMOR_RET_FAILURE;
	}
	case ROM_ARMOR_APM_CMD_WRITE: {
		struct rom_armor_params_write params;

		if (!initialized)
			return ROM_ARMOR_RET_NOT_INITIALIZED;
		if (!copy_params(&params, param, sizeof(params)))
			return ROM_ARMOR_RET_FAILURE;

		/* Validate parameters */
		if (smm_points_to_smram(params.buf, params.size))
			return ROM_ARMOR_RET_FAILURE;

		printk(BIOS_DEBUG, "%s: Write src=%p offset=0x%zx size=0x%zx\n",
		       __func__, params.buf, params.offset, params.size);

		ret = psp_rom_armor_spi_writeat(&rom_armor_smm_rw, params.buf,
						params.offset, params.size);
		return (ret == (ssize_t)params.size) ? ROM_ARMOR_RET_SUCCESS :
							ROM_ARMOR_RET_FAILURE;
	}

	case ROM_ARMOR_APM_CMD_ERASE: {
		struct rom_armor_params_erase params;

		if (!initialized)
			return ROM_ARMOR_RET_NOT_INITIALIZED;
		if (!copy_params(&params, param, sizeof(params)))
			return ROM_ARMOR_RET_FAILURE;

		printk(BIOS_DEBUG, "%s: Erase offset=0x%zx size=0x%zx\n",
		       __func__, params.offset, params.size);

		ret = psp_rom_armor_spi_eraseat(&rom_armor_smm_rw,
						params.offset, params.size);
		return (ret == (ssize_t)params.size) ? ROM_ARMOR_RET_SUCCESS :
							ROM_ARMOR_RET_FAILURE;
	}
	case ROM_ARMOR_APM_CMD_SHUTDOWN:
		shutdown = true;
		printk(BIOS_DEBUG, "%s: Disabled\n", __func__);
		return ROM_ARMOR_RET_SUCCESS;
	default:
		printk(BIOS_ERR, "%s: Unknown command: 0x%02x\n", __func__, command);
	}
	return ROM_ARMOR_RET_UNSUPPORTED;
}
