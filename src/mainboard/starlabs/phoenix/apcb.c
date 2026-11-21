/* SPDX-License-Identifier: GPL-2.0-only */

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

#define MAX_DIRECTORY_LEVEL	4

#define APCB_MAX_SIZE		0xc000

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
	struct region amdfw;
	struct region primary; /* ISH partition A */
};

static bool collect(const struct psp_dir_region *dir, size_t level, size_t index,
		    const union psp_dir_entry *entry, void *arg)
{
	struct apcb_directories *dirs = arg;

	if (dir->type != PSP_DIR_BIOS || dir->level != 2 ||
	    entry->bios.type != AMD_BIOS_APCB || entry->bios.inst != 0)
		return true;

	char partition = psp_fw_partition(dir);
	struct region region;

	/* Only partition A is signed; apcb_init() says why. */
	if (partition == 'B')
		return true;

	/* The directory belongs to ISH partition A. */
	if (partition != 'A' || !dir->parent || !dir->parent->parent ||
	    dir->parent->parent->type != PSP_DIR_ISH)
		return false;

	/* The entry is writable, has room for the MAC and lies in AMDFW. */
	if (!entry->bios.writable || entry->bios.size < apcb_size + PSP_HMAC_SIZE ||
	    region_create_untrusted(&region, psp_dir_entry_offset(dir, entry),
				    entry->bios.size) != CB_SUCCESS ||
	    !region_is_subregion(&dirs->amdfw, &region))
		return false;

	dirs->primary = region;
	return true;
}

static bool erased_mac(const uint8_t *mac)
{
	for (size_t i = 0; i < PSP_HMAC_SIZE; i++)
		if (mac[i] != 0xff)
			return false;
	return true;
}

/* Take the size of the CBFS copy of the APCB. */
static bool factory_valid(size_t length)
{
	const struct apcb_header *header = (const void *)factory;

	if (length < sizeof(*header))
		return false;
	apcb_size = read_le32(&header->size);
	return apcb_size >= sizeof(*header) && apcb_size <= length &&
	       apcb_size <= sizeof(factory) - PSP_HMAC_SIZE;
}

/* psp_dir_walk_recursive() has no depth limit of its own. */
static bool check_directory(const struct psp_dir_region *dir, size_t level, void *arg)
{
	return level <= MAX_DIRECTORY_LEVEL;
}

static bool find_primary(struct apcb_directories *dirs)
{
	struct psp_dir_region efs;

	if (fmap_locate_area("AMDFW", &dirs->amdfw) ||
	    psp_fw_read_and_validate_table(boot_device_ro(), CONFIG_AMD_FWM_POSITION,
					   PSP_DIR_EFS, &efs) != CB_SUCCESS ||
	    !psp_dir_walk_recursive(&efs, 0, PHOENIX_PSP_ID, check_directory, collect, dirs) ||
	    !region_sz(&dirs->primary)) {
		printk(BIOS_ERR, "APCB init: invalid primary APCB directory\n");
		return false;
	}
	return true;
}

static void apcb_init(void *unused)
{
	struct apcb_directories dirs = { 0 };
	uint32_t status = UINT32_MAX;

	if (!factory_valid(cbfs_load("apcb-factory", factory, sizeof(factory)))) {
		printk(BIOS_ERR, "APCB init: no usable APCB copy in CBFS\n");
		return;
	}
	if (!find_primary(&dirs))
		return;

	/*
	 * Only update the normal boot partition (A). With neither A/B recovery
	 * nor a second SPI flash, send_psp_command() rejects the HMAC request
	 * if the PSP reports recovery mode.
	 */
	size_t target = region_offset(&dirs.primary);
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
	/* Skip partially written MACs as well as complete ones. */
	if (!erased_mac(flash + apcb_size))
		return;

	memset(factory + apcb_size, 0xff, PSP_HMAC_SIZE);
	int ret = psp_sign_hmac_data(factory, apcb_size, &status);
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
	 * Request training with the signed APCB before programming the MAC.
	 * The write may succeed even if the readback fails.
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
