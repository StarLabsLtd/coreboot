/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <amdblocks/apob_cache.h>
#include <boot_device.h>
#include <bootstate.h>
#include <console/console.h>
#include <fmap.h>
#include <string.h>
#include <types.h>
#include <vendorcode/amd/psp/psp_fw_parser.h>

/*
 * The PSP only reuses the saved memory training if the APCB holds a copy of
 * the SPD of each fitted module that matches the module. Without the copy it
 * trains the memory on every boot.
 *
 * The level 1 BIOS directory keeps the APCB from the build. The PSP uses the
 * one from level 2, so rebuild that from level 1 plus the current SPDs. If
 * the write is interrupted, the PSP uses its backup APCB and the next boot
 * writes level 2 again.
 */

#define APCB_ENTRY_SIZE		0x1000
#define APCB_SIGNATURE		0x42435041	/* 'APCB' */
#define APCB_GROUP_MEM		0x1704
#define APCB_TYPE_SPD		0x30
#define APCB_PRIORITY_LOW	0x10
#define APCB_BOARD_ALL		0xffff

#define APOB_GROUP_MEM		1
#define APOB_TYPE_SPD		17

#define MAX_DIRECTORY_LEVEL	2
#define DIMM_SLOTS		4
#define SPD_SIZE		512

struct apcb_header {
	uint32_t signature;
	uint16_t header_size;
	uint16_t version;
	uint32_t size;
	uint32_t instance;
	uint8_t checksum;
	uint8_t reserved[111];
} __packed;

struct apcb_spd {
	uint8_t dram_down_valid;
	uint8_t present;
	uint8_t reserved0[6];
	uint32_t smbus_address;
	uint32_t mux;
	uint32_t technology;
	uint32_t package;
	uint8_t socket;
	uint8_t channel;
	uint8_t dimm;
	uint8_t copy_valid;
	uint8_t data[SPD_SIZE];
} __packed;

struct apcb_spd_group {
	/* Group header */
	char signature[4];
	uint16_t group;
	uint16_t header_size;
	uint16_t version;
	uint16_t reserved;
	uint32_t size;
	/* Type header */
	uint16_t type_group;
	uint16_t type;
	uint16_t type_size;
	uint16_t type_instance;
	uint8_t context_type;
	uint8_t context_format;
	uint8_t unit_size;
	uint8_t priority;
	uint8_t key_size;
	uint8_t key_position;
	uint16_t board_mask;
	/* Data */
	uint32_t slots;
	struct apcb_spd spd[DIMM_SLOTS];
} __packed;

struct apob_entry {
	uint32_t group;
	uint32_t type;
	uint32_t instance;
	uint32_t size;
	uint8_t hmac[32];
} __packed;

struct apob_spd {
	uint8_t socket;
	uint8_t channel;
	uint8_t dimm;
	uint8_t page_address;
	uint8_t present;
	uint8_t mux[3];
	uint32_t smbus_address;
	uint32_t serial;
	uint32_t device_width;
	uint8_t data[SPD_SIZE];
} __packed;

struct apob_spd_entry {
	struct apob_entry header;
	uint8_t max_dimms;
	uint8_t max_channels;
	uint8_t reserved[2];
	struct apob_spd spd[];
} __packed;

struct apcb_regions {
	struct region coreboot;
	struct region level[MAX_DIRECTORY_LEVEL];
};

static uint8_t new_apcb[APCB_ENTRY_SIZE] __aligned(16);
static uint8_t old_apcb[APCB_ENTRY_SIZE] __aligned(16);

static bool check_directory(const struct psp_dir_region *dir, size_t level, void *arg)
{
	/* The walk starts at 0 and has no depth limit of its own. */
	return level <= MAX_DIRECTORY_LEVEL;
}

static bool collect(const struct psp_dir_region *dir, size_t level, size_t index,
		    const union psp_dir_entry *entry, void *arg)
{
	struct apcb_regions *regions = arg;
	struct region region;

	if (dir->type != PSP_DIR_BIOS || entry->bios.type != AMD_BIOS_APCB ||
	    entry->bios.inst != 0)
		return true;

	if (dir->level < 1 || dir->level > MAX_DIRECTORY_LEVEL ||
	    entry->bios.size != APCB_ENTRY_SIZE ||
	    region_create_untrusted(&region, psp_dir_entry_offset(dir, entry),
				    APCB_ENTRY_SIZE) != CB_SUCCESS ||
	    !IS_ALIGNED(region_offset(&region), APCB_ENTRY_SIZE) ||
	    !region_is_subregion(&regions->coreboot, &region))
		return false;

	regions->level[dir->level - 1] = region;
	return true;
}

static bool find_apcbs(struct apcb_regions *regions)
{
	struct psp_dir_region efs;

	return !fmap_locate_area("COREBOOT", &regions->coreboot) &&
	       psp_fw_read_and_validate_table(boot_device_ro(), CONFIG_AMD_FWM_POSITION,
					      PSP_DIR_EFS, &efs) == CB_SUCCESS &&
	       psp_dir_walk_recursive(&efs, 0, 0, check_directory, collect, regions) &&
	       region_sz(&regions->level[0]) && region_sz(&regions->level[1]);
}

/* Find the SPDs that the PSP read from the modules on this boot. */
static const struct apob_spd_entry *find_spds(size_t *count)
{
	const struct apob_base_header *apob = soc_fill_apob_cache();
	size_t offset;

	if (!apob)
		return NULL;

	offset = apob->offset_of_first_entry;
	while (offset < apob->size && apob->size - offset >= sizeof(struct apob_spd_entry)) {
		const struct apob_entry *entry = (const void *)((const uint8_t *)apob + offset);

		if (entry->size < sizeof(*entry) || entry->size > apob->size - offset)
			break;
		if (entry->group == APOB_GROUP_MEM && entry->type == APOB_TYPE_SPD &&
		    entry->size >= sizeof(struct apob_spd_entry)) {
			*count = (entry->size - sizeof(struct apob_spd_entry)) /
				 sizeof(struct apob_spd);
			return (const void *)entry;
		}
		offset += entry->size;
	}

	return NULL;
}

static uint8_t sum(const uint8_t *data, size_t size)
{
	uint8_t total = 0;

	while (size--)
		total += *data++;
	return total;
}

static bool add_spds(struct apcb_header *apcb)
{
	struct apcb_spd_group *group;
	const struct apob_spd_entry *spds;
	size_t count, fitted = 0;

	if (apcb->signature != APCB_SIGNATURE || apcb->size < sizeof(*apcb) ||
	    apcb->size > APCB_ENTRY_SIZE - sizeof(*group) ||
	    sum((const uint8_t *)apcb, apcb->size))
		return false;

	spds = find_spds(&count);
	if (!spds)
		return false;

	group = (void *)((uint8_t *)apcb + apcb->size);
	*group = (struct apcb_spd_group) {
		.signature	= { 'M', 'E', 'M', 'G' },
		.group		= APCB_GROUP_MEM,
		.header_size	= offsetof(struct apcb_spd_group, type_group),
		.version	= 1,
		.size		= sizeof(*group),
		.type_group	= APCB_GROUP_MEM,
		.type		= APCB_TYPE_SPD,
		.type_size	= sizeof(*group) - offsetof(struct apcb_spd_group, type_group),
		.priority	= APCB_PRIORITY_LOW,
		.board_mask	= APCB_BOARD_ALL,
		.slots		= DIMM_SLOTS,
	};

	for (size_t i = 0; i < DIMM_SLOTS; i++) {
		struct apcb_spd *slot = &group->spd[i];

		slot->smbus_address = 0xa0 + 2 * i;
		slot->technology = 3;
		slot->package = 1;
		slot->channel = i / 2;
		slot->dimm = i % 2;

		for (size_t j = 0; j < count; j++) {
			const struct apob_spd *spd = &spds->spd[j];

			if (!spd->present || spd->socket != slot->socket ||
			    spd->channel != slot->channel || spd->dimm != slot->dimm)
				continue;
			memcpy(slot->data, spd->data, SPD_SIZE);
			slot->copy_valid = 1;
			fitted++;
			break;
		}
	}

	apcb->size += sizeof(*group);
	apcb->checksum = 0;
	apcb->checksum = -sum((const uint8_t *)apcb, apcb->size);

	return fitted != 0;
}

static void apcb_update_spds(void *unused)
{
	struct apcb_regions regions = { 0 };
	const struct region_device *rw;
	size_t offset;

	if (acpi_is_wakeup_s3())
		return;

	if (!find_apcbs(&regions)) {
		printk(BIOS_ERR, "APCB: not found in the BIOS directories\n");
		return;
	}

	offset = region_offset(&regions.level[1]);
	if (rdev_readat(boot_device_ro(), new_apcb, region_offset(&regions.level[0]),
			APCB_ENTRY_SIZE) != APCB_ENTRY_SIZE ||
	    rdev_readat(boot_device_ro(), old_apcb, offset, APCB_ENTRY_SIZE) !=
	    APCB_ENTRY_SIZE) {
		printk(BIOS_ERR, "APCB: read failed\n");
		return;
	}

	if (!add_spds((void *)new_apcb)) {
		printk(BIOS_ERR, "APCB: could not add the memory SPDs\n");
		return;
	}

	if (!memcmp(new_apcb, old_apcb, APCB_ENTRY_SIZE)) {
		printk(BIOS_DEBUG, "APCB: memory SPDs are up to date\n");
		return;
	}

	rw = boot_device_rw();
	if (!rw || rdev_eraseat(rw, offset, APCB_ENTRY_SIZE) != APCB_ENTRY_SIZE ||
	    rdev_writeat(rw, new_apcb, offset, APCB_ENTRY_SIZE) != APCB_ENTRY_SIZE ||
	    rdev_readat(rw, old_apcb, offset, APCB_ENTRY_SIZE) != APCB_ENTRY_SIZE ||
	    memcmp(new_apcb, old_apcb, APCB_ENTRY_SIZE)) {
		printk(BIOS_ERR, "APCB: could not save the memory SPDs\n");
		return;
	}

	printk(BIOS_NOTICE, "APCB: saved the memory SPDs\n");
}

BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_ENTRY, apcb_update_spds, NULL);
