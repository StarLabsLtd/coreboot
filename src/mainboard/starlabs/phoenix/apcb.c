/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <amdblocks/apob_cache.h>
#include <amdblocks/psp.h>
#include <boot_device.h>
#include <bootstate.h>
#include <cbfs.h>
#include <commonlib/endian.h>
#include <console/console.h>
#include <fmap.h>
#include <soc/cpu.h>
#include <string.h>
#include <vendorcode/amd/psp/psp_fw_parser.h>

#define DIRECTORY_WALK_BUDGET	2048
#define DIRECTORY_READ_BUDGET	(256 * KiB)
#define MAX_DIRECTORY_LEVEL	4

#define APCB_MAX_SIZE		0xc000
#define APCB_HEADER_SIZE	128
#define APCB_VERSION		0x30

struct apcb_header {
	char signature[4];
	uint16_t header_size;
	uint16_t version;
	uint32_t size;
} __packed;

static uint8_t factory[APCB_MAX_SIZE] __aligned(32);
static uint8_t flash[APCB_MAX_SIZE] __aligned(32);
static size_t apcb_size;

struct apcb_directories {
	struct region_device directory_flash;
	const struct region_device *flash_source;
	struct region amdfw;
	struct region primary[2]; /* ISH partitions A and B */
	uint32_t remaining;
	size_t bytes_left;
	bool read_limit_hit;
};

static ssize_t read_directory(const struct region_device *rdev, void *buffer,
			      size_t offset, size_t size)
{
	struct apcb_directories *dirs = container_of(rdev, struct apcb_directories,
						     directory_flash);

	/* The parser can read a child for validation before visiting its entries. */
	if (dirs->read_limit_hit || size > dirs->bytes_left) {
		dirs->read_limit_hit = true;
		return -1;
	}

	dirs->bytes_left -= size;
	return rdev_readat(dirs->flash_source, buffer, offset, size);
}

static const struct region_device_ops directory_ops = {
	.readat = read_directory,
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

	/* The directory belongs to ISH partition A or B. */
	if ((partition != 'A' && partition != 'B') || !dir->parent || !dir->parent->parent ||
	    dir->parent->parent->type != PSP_DIR_ISH)
		return false;

	/* The entry is writable, has room for the MAC and lies in AMDFW. */
	if (!entry->bios.writable || entry->bios.size < apcb_size + PSP_HMAC_SIZE ||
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
	for (size_t i = 0; i < PSP_HMAC_SIZE; i++)
		if (mac[i] != 0xff)
			return false;
	return true;
}

/* Check the CBFS copy of the APCB and take its size. */
static bool factory_valid(size_t length)
{
	const struct apcb_header *header = (const void *)factory;

	if (length < APCB_HEADER_SIZE || memcmp(header->signature, "APCB", 4) ||
	    read_le16(&header->header_size) != APCB_HEADER_SIZE ||
	    read_le16(&header->version) != APCB_VERSION)
		return false;
	apcb_size = read_le32(&header->size);
	if (apcb_size < APCB_HEADER_SIZE || apcb_size > length ||
	    apcb_size > sizeof(factory) - PSP_HMAC_SIZE)
		return false;

	uint8_t sum = 0;
	for (size_t i = 0; i < apcb_size; i++)
		sum += factory[i];
	return !sum;
}

static bool check_directory(const struct psp_dir_region *dir, size_t level, void *arg)
{
	struct apcb_directories *dirs = arg;
	uint32_t entries = psp_dir_count_entries(dir);

	/* Charge every entry, including pointers to tables that fail validation. */
	if (level > MAX_DIRECTORY_LEVEL || entries >= dirs->remaining)
		return false;

	dirs->remaining -= entries + 1;
	return true;
}

static bool find_primaries(struct apcb_directories *dirs)
{
	struct psp_dir_region efs;
	dirs->flash_source = boot_device_ro();
	dirs->bytes_left = DIRECTORY_READ_BUDGET;
	region_device_init(&dirs->directory_flash, &directory_ops, 0,
			   region_device_sz(dirs->flash_source));

	if (fmap_locate_area("AMDFW", &dirs->amdfw) ||
	    psp_fw_read_and_validate_table(&dirs->directory_flash, CONFIG_AMD_FWM_POSITION,
					   PSP_DIR_EFS, &efs) != CB_SUCCESS ||
	    !psp_dir_walk_recursive(&efs, 0, PHOENIX_PSP_ID, check_directory, collect, dirs) ||
	    dirs->read_limit_hit || !region_sz(&dirs->primary[0]) || !region_sz(&dirs->primary[1])) {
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

static void apcb_init(void *unused)
{
	struct apcb_directories dirs = { .remaining = DIRECTORY_WALK_BUDGET };
	uint32_t status = UINT32_MAX;

	if (acpi_is_wakeup_s3())
		return;

	if (!factory_valid(cbfs_load("apcb-factory", factory, sizeof(factory)))) {
		printk(BIOS_ERR, "APCB init: no usable APCB copy in CBFS\n");
		return;
	}
	if (!find_primaries(&dirs))
		return;

	/*
	 * The PSP boots partition A unless it is in recovery. Without PSP_AB_RECOVERY,
	 * send_psp_command() refuses the HMAC commands below in a recovery boot.
	 */
	size_t target = region_offset(&dirs.primary[0]);
	if (rdev_readat(boot_device_ro(), flash, target, apcb_size + PSP_HMAC_SIZE) !=
	    apcb_size + PSP_HMAC_SIZE) {
		printk(BIOS_ERR, "APCB init: could not read primary %#zx\n", target);
		return;
	}
	if (memcmp(flash, factory, apcb_size)) {
		printk(BIOS_ERR, "APCB init: primary %#zx differs from factory; refusing\n",
		       target);
		return;
	}
	if (!erased_mac(flash + apcb_size)) {
		int ret = psp_validate_hmac_data(flash, apcb_size, &status);
		if (ret)
			printk(BIOS_ERR, "APCB init: could not validate primary %#zx MAC (%d)\n",
			       target, ret);
		else if (status)
			printk(BIOS_ERR, "APCB init: PSP error validating primary %#zx MAC (%#x); "
			       "update AMDFW or reflash to restore it\n", target, status);
		else
			printk(BIOS_DEBUG, "APCB init: primary %#zx MAC is valid\n", target);
		return;
	}

	memset(factory + apcb_size, 0xff, PSP_HMAC_SIZE);
	int ret = psp_sign_hmac_data(factory, apcb_size, &status);
	if (!ret && !status)
		ret = psp_validate_hmac_data(factory, apcb_size, &status);
	if (ret || status) {
		printk(BIOS_ERR, "APCB init: PSP could not sign the APCB (%d, %#x)\n", ret, status);
		return;
	}

	const struct region_device *rw = boot_device_rw();
	if (!rw) {
		printk(BIOS_ERR, "APCB init: no writable boot device\n");
		return;
	}

	/*
	 * This boot trained without the APCB, so train with it next time. Ask
	 * before writing, so a write that lands but fails the readback still
	 * gets its retrain.
	 */
	apob_request_memory_retrain();
	printk(BIOS_NOTICE, "APCB init: memory will be retrained on the next boot\n");

	size_t mac = target + apcb_size;
	if (rdev_writeat(rw, factory + apcb_size, mac, PSP_HMAC_SIZE) != PSP_HMAC_SIZE ||
	    rdev_readat(rw, flash, mac, PSP_HMAC_SIZE) != PSP_HMAC_SIZE ||
	    memcmp(flash, factory + apcb_size, PSP_HMAC_SIZE)) {
		printk(BIOS_ERR, "APCB init: primary %#zx MAC write/readback failed\n", target);
		return;
	}
	printk(BIOS_NOTICE, "APCB init: primary %#zx MAC initialized and verified\n", target);
}

BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_ENTRY, apcb_init, NULL);
