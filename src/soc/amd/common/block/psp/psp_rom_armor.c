/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/psp.h>
#include <boot_device.h>
#include <bootstate.h>
#include <cpu/x86/cache.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/smm.h>
#include <smm_call.h>
#include "psp_rom_armor_apmc.h"

#define MMAP_CHUNK (4 * KiB)

static ssize_t rom_armor_ramstage_readat(const struct region_device *rd, void *buf,
					 size_t offset, size_t len)
{
	const struct region_device *flash = boot_device_ro();

	/* Keep each access within one of the separate ROM2 and ROM3 windows. */
	for (size_t done = 0; done < len;) {
		size_t addr = offset + done;
		size_t chunk = MIN(len - done, MMAP_CHUNK - addr % MMAP_CHUNK);

		if (rdev_readat(flash, (uint8_t *)buf + done, addr, chunk) != chunk)
			return -1;
		done += chunk;
	}
	return len;
}

/* The PSP writes the flash behind the CPU cache; drop stale lines of the mapping. */
static void invalidate_mmap(size_t offset, size_t len)
{
	const struct region_device *flash = boot_device_ro();

	while (len) {
		size_t chunk = MIN(len, MMAP_CHUNK - offset % MMAP_CHUNK);
		void *mapping = rdev_mmap(flash, offset, chunk);

		if (mapping) {
			clflush_region((uintptr_t)mapping, chunk);
			rdev_munmap(flash, mapping);
		}
		offset += chunk;
		len -= chunk;
	}
	mfence();
}

static ssize_t rom_armor_ramstage_writeat(const struct region_device *rd, const void *buf,
					  size_t offset, size_t len)
{
	struct rom_armor_params_write params = {
		.buf = buf,
		.offset = offset,
		.size = len,
	};
	u32 ret;

	printk(BIOS_DEBUG, "PSP ROM Armor (ramstage): Write offset=0x%zx, len=0x%zx\n",
	       offset, len);

	if (!buf || len == 0) {
		printk(BIOS_ERR, "PSP ROM Armor (ramstage): Invalid write parameters\n");
		return -1;
	}

	ret = call_smm(APM_CNT_ROM_ARMOR, ROM_ARMOR_APM_CMD_WRITE, &params);
	/* A failed write may still have changed part of the range. */
	invalidate_mmap(offset, len);

	if (ret != ROM_ARMOR_RET_SUCCESS) {
		printk(BIOS_ERR, "PSP ROM Armor (ramstage): Write failed, ret=%u\n", ret);
		return -1;
	}

	return len;
}

static ssize_t rom_armor_ramstage_eraseat(const struct region_device *rd,
					   size_t offset, size_t len)
{
	struct rom_armor_params_erase params = {
		.offset = offset,
		.size = len,
	};
	u32 ret;

	printk(BIOS_DEBUG, "PSP ROM Armor (ramstage): Erase offset=0x%zx, len=0x%zx\n",
	       offset, len);

	ret = call_smm(APM_CNT_ROM_ARMOR, ROM_ARMOR_APM_CMD_ERASE, &params);
	invalidate_mmap(offset, len);

	if (ret != ROM_ARMOR_RET_SUCCESS) {
		printk(BIOS_ERR, "PSP ROM Armor (ramstage): Erase failed, ret=%u\n", ret);
		return -1;
	}

	return len;
}


/* Ramstage reads use the flash mapping; writes and erases go through SMM. */
const struct region_device_ops rom_armor_apm_ops = {
	.mmap = NULL,
	.munmap = NULL,
	.readat = rom_armor_ramstage_readat,
	.writeat = rom_armor_ramstage_writeat,
	.eraseat = rom_armor_ramstage_eraseat,
};

const struct region_device rom_armor_apm_call_rw =
	REGION_DEV_INIT(&rom_armor_apm_ops, 0, CONFIG_ROM_SIZE);

void psp_rom_armor_init(bool enforce, bool allow_capsule_update)
{
	enum rom_armor_apm_result ret;
	struct rom_armor_params_init params = {
		.allow_direct_flash = !enforce,
		.capsule_update = allow_capsule_update,
	};
	ret = call_smm(APM_CNT_ROM_ARMOR, ROM_ARMOR_APM_CMD_INIT, &params);
	if (ret == ROM_ARMOR_RET_SUCCESS)
		return;

	if (CONFIG(SECURITY_FAIL_CLOSED))
		die("Failed to initialize ROM Armor. ret=%u\n", ret);

	printk(BIOS_EMERG, "Failed to initialize ROM Armor. ret=%u\n", ret);
}

static void rom_armor_finalize(void *unused)
{
	/*
	 * Lock down rom armor APM interface. Only SMMSTORE will be able to access
	 * the flash through APM interface from here on.
	 */
	call_smm(APM_CNT_ROM_ARMOR, ROM_ARMOR_APM_CMD_SHUTDOWN, NULL);
}

BOOT_STATE_INIT_ENTRY(BS_OS_RESUME, BS_ON_ENTRY, rom_armor_finalize, NULL);
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_EXIT, rom_armor_finalize, NULL);
