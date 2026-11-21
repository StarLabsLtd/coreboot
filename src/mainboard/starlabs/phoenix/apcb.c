/* SPDX-License-Identifier: GPL-2.0-only */
/* Authenticate the active factory APCB. */

#include "apcb.h"

#include <acpi/acpi.h>
#include <amdblocks/psp.h>
#include <boot_device.h>
#include <bootstate.h>
#include <cbfs.h>
#include <commonlib/endian.h>
#include <console/console.h>
#include <cpu/x86/cache.h>
#include <fmap.h>
#include <soc/soc_util.h>
#include <string.h>
#include <vendorcode/amd/psp/psp_fw_parser.h>

#define HMAC_SIZE 32
#define DIRECTORY_WALK_BUDGET 2048
static uint8_t factory[0xc000] __aligned(32);
static uint8_t data[0xc000] __aligned(32);
static size_t pending_slot, apcb_size;
static bool pending_recovery, authenticated_at_entry;

struct apcb_directories {
	struct region amdfw;
	struct region primary[2]; /* ISH partitions A and B */
	uint32_t remaining;
};

static bool collect(const struct psp_dir_region *dir, size_t level, size_t index,
		    const union psp_dir_entry *entry, void *arg)
{
	struct apcb_directories *dirs = arg;

	/* The Phoenix ISH image uses direct directory pointers. */
	if (dir->type == PSP_DIR_EFS && entry->efs.type == PSP_DIR_COMBO)
		return false;

	if (dir->type != PSP_DIR_BIOS || dir->level != 2 ||
	    entry->bios.type != AMD_BIOS_APCB || entry->bios.inst != 0)
		return true;

	char partition = psp_fw_partition(dir);
	struct region region;
	if ((partition != 'A' && partition != 'B') || !dir->parent || !dir->parent->parent ||
	    dir->parent->parent->type != PSP_DIR_ISH || !entry->bios.writable ||
	    entry->bios.size < apcb_size + HMAC_SIZE ||
	    region_create_untrusted(&region, psp_dir_entry_offset(dir, entry),
				    entry->bios.size) != CB_SUCCESS ||
	    !region_is_subregion(&dirs->amdfw, &region))
		return false;

	/* The primary and backup directory roots may reference the same ISH. */
	struct region *slot = &dirs->primary[partition - 'A'];
	if (region_sz(slot))
		return region_offset(slot) == region_offset(&region) &&
		       region_sz(slot) == region_sz(&region);
	*slot = region;
	return true;
}

static bool erased_mac(const uint8_t *mac)
{
	for (size_t i = 0; i < HMAC_SIZE; i++)
		if (mac[i] != 0xff)
			return false;
	return true;
}

static bool check_directory(const struct psp_dir_region *dir, size_t level, void *arg)
{
	struct apcb_directories *dirs = arg;
	uint32_t entries = psp_dir_count_entries(dir);

	/* Charge every entry, including pointers to tables that fail validation. */
	if (level > 4 || entries >= dirs->remaining)
		return false;

	dirs->remaining -= entries + 1;
	return true;
}

static bool find_primaries(struct apcb_directories *dirs)
{
	struct psp_dir_region efs;

	uint32_t chip_id;

	/* The walk must find both partitions for the running SoC's ISH profile. */
	switch (get_soc_type()) {
	case SOC_PHOENIX:
		chip_id = 0xbc0d0400;
		break;
	case SOC_PHOENIX2:
		chip_id = 0xbc0d0b00;
		break;
	default:
		printk(BIOS_ERR, "APCB init: unknown PSP directory chip ID\n");
		return false;
	}

	if (fmap_locate_area("AMDFW", &dirs->amdfw) ||
	    psp_fw_read_and_validate_table(boot_device_ro(), CONFIG_AMD_FWM_POSITION,
					   PSP_DIR_EFS, &efs) != CB_SUCCESS ||
	    !psp_dir_walk_recursive(&efs, 0, chip_id, check_directory, collect, dirs) ||
	    !region_sz(&dirs->primary[0]) || !region_sz(&dirs->primary[1])) {
		printk(BIOS_ERR, "APCB init: invalid primary APCB directory\n");
		return false;
	}
	/* An ISH single-copy image points both partitions at the same entry. */
	const struct region *a = &dirs->primary[0];
	const struct region *b = &dirs->primary[1];
	if (region_overlap(a, b) &&
	    (region_offset(a) != region_offset(b) || region_sz(a) != region_sz(b))) {
		printk(BIOS_ERR, "APCB init: primary APCB regions overlap\n");
		return false;
	}
	return true;
}

bool phoenix_apcb_authenticated(void)
{
	return authenticated_at_entry;
}

static bool active_recovery_partition(bool *recovery)
{
	if (psp_get_recovery_mode(recovery) != CB_SUCCESS) {
		printk(BIOS_ERR, "APCB init: cannot determine current PSP partition\n");
		return false;
	}
	/* ISH directories exist on Phoenix independently of host A/B support. */
	if (*recovery && !CONFIG(PSP_AB_RECOVERY)) {
		printk(BIOS_INFO, "APCB init: skipping PSP recovery boot\n");
		return false;
	}
	return true;
}

static void prepare(void *unused)
{
	struct apcb_directories dirs = { .remaining = DIRECTORY_WALK_BUDGET };
	bool recovery;
	uint32_t status = UINT32_MAX;
	authenticated_at_entry = false;
	pending_slot = 0;

	if (acpi_is_wakeup_s3())
		return;

	size_t length = cbfs_load("apcb-factory", factory, sizeof(factory));
	if (length < 128 || memcmp(factory, "APCB", 4) || read_le16(factory + 4) != 128 ||
	    read_le16(factory + 6) != 0x30)
		return;
	apcb_size = read_le32(factory + 8);
	if (apcb_size < 128 || apcb_size > length ||
	    apcb_size > sizeof(factory) - HMAC_SIZE)
		return;
	uint8_t sum = 0;
	for (size_t i = 0; i < apcb_size; i++)
		sum += factory[i];
	if (sum) {
		printk(BIOS_ERR, "APCB init: invalid factory checksum\n");
		return;
	}
	if (!active_recovery_partition(&recovery))
		return;
	if (!find_primaries(&dirs))
		return;

	size_t target = region_offset(&dirs.primary[recovery ? 1 : 0]);
	if (rdev_readat(boot_device_ro(), data, target, apcb_size + HMAC_SIZE) !=
	    apcb_size + HMAC_SIZE || memcmp(data, factory, apcb_size)) {
		printk(BIOS_ERR, "APCB init: primary %zx differs from factory; refusing\n",
		       target);
		return;
	}
	if (!erased_mac(data + apcb_size)) {
		int ret = psp_validate_hmac_data(data, apcb_size, &status);
		printk(BIOS_NOTICE, "APCB init: primary %zx validation=%d status=%#x\n",
		       target, ret, status);
		if (ret || status)
			return;
		authenticated_at_entry = true;
		memset(factory, 0, sizeof(factory));
		memset(data, 0, sizeof(data));
		return;
	}

	memset(factory + apcb_size, 0xff, HMAC_SIZE);
	int ret = psp_sign_hmac_data(factory, apcb_size, &status);
	printk(BIOS_NOTICE, "APCB init: sign=%d status=%#x primary=%zx\n", ret, status, target);
	if (ret || status)
		return;
	ret = psp_validate_hmac_data(factory, apcb_size, &status);
	printk(BIOS_NOTICE, "APCB init: signed factory validation=%d status=%#x\n", ret, status);
	if (!ret && !status) {
		pending_slot = target;
		pending_recovery = recovery;
	}
}

static void commit(void *unused)
{
	size_t offset = pending_slot;
	bool recovery;

	if (!offset)
		return;
	pending_slot = 0;
	if (!active_recovery_partition(&recovery) || recovery != pending_recovery) {
		printk(BIOS_ERR, "APCB init: current PSP partition changed or unavailable\n");
		goto out;
	}

	const struct region_device *rw = boot_device_rw();
	if (!rw)
		goto out;

	/* Recheck through the protected SPI backend. */
	if (rdev_readat(rw, data, offset, apcb_size + HMAC_SIZE) != apcb_size + HMAC_SIZE ||
	    memcmp(data, factory, apcb_size) || !erased_mac(data + apcb_size)) {
		printk(BIOS_ERR, "APCB init: primary changed before write; refusing\n");
		goto out;
	}
	size_t mac = offset + apcb_size;
	if (rdev_writeat(rw, factory + apcb_size, mac, HMAC_SIZE) != HMAC_SIZE) {
		printk(BIOS_ERR, "APCB init: MAC write failed\n");
		goto out;
	}
	/* ROM Armor 3 reads the WP-cached ROM mapping; discard the old line. */
	void *mapped = rdev_mmap(boot_device_ro(), mac, HMAC_SIZE);
	if (!mapped)
		goto out;
	clflush_region((uintptr_t)mapped, HMAC_SIZE);
	rdev_munmap(boot_device_ro(), mapped);
	if (rdev_readat(rw, data, mac, HMAC_SIZE) != HMAC_SIZE ||
	    memcmp(data, factory + apcb_size, HMAC_SIZE)) {
		printk(BIOS_ERR, "APCB init: primary %zx MAC write/readback failed\n", offset);
		goto out;
	}
	printk(BIOS_NOTICE, "APCB init: primary %zx MAC initialized and verified\n", offset);
out:
	memset(factory, 0, sizeof(factory));
	memset(data, 0, sizeof(data));
}

BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_ENTRY, prepare, NULL);
BOOT_STATE_INIT_ENTRY(BS_WRITE_TABLES, BS_ON_ENTRY, commit, NULL);
