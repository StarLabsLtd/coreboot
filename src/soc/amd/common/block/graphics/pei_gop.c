/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/graphics.h>
#include <cbfs.h>
#include <cbmem.h>
#include <console/console.h>
#include <device/device.h>
#include <device/pci.h>
#include <device/pci_ops.h>
#include <device/pci_rom.h>
#include <drivers/efi/amd_pei_gop/amd_pei_gop.h>
#include <framebuffer_info.h>
#include <mode_switch.h>
#include <types.h>

/* The host, the PEIM and what the PEIM allocates share one area below 4 GiB. */
#define GOP_HOST_SIZE	(128 * KiB)
#define GOP_POOL_SIZE	(1 * MiB)
#define GOP_IMAGE_SIZE	(132 * KiB)
#define GOP_ARENA_SIZE	(GOP_HOST_SIZE + GOP_POOL_SIZE + GOP_IMAGE_SIZE)

static uintptr_t load_host(const struct cbmem_entry *arena, struct gop_context *context)
{
	void *destination = cbmem_entry_start(arena);
	const uintptr_t base = (uintptr_t)destination;
	size_t host_size;

	if (!destination || base > UINT32_MAX - GOP_ARENA_SIZE)
		return 0;

	*context = (struct gop_context) {
		.pool = { base + GOP_HOST_SIZE, GOP_POOL_SIZE },
		.image = { base + GOP_HOST_SIZE + GOP_POOL_SIZE, GOP_IMAGE_SIZE },
	};

	void *host = cbfs_map("amd/pei_gop", &host_size);
	if (!host)
		return 0;

	uintptr_t entry = amd_pei_gop_load_rmodule(host, host_size, destination, GOP_HOST_SIZE);
	cbfs_unmap(host);
	return entry;
}

static enum cb_err prepare_policy(struct device *dev, struct gop_init_policy *policy)
{
	if (!(pci_read_config16(dev, PCI_COMMAND) & PCI_COMMAND_MEMORY))
		return CB_ERR;

	*policy = (struct gop_init_policy) {
		.length = sizeof(*policy),
		.format = GOP_POLICY_FORMAT,
		.content = GOP_POLICY_CONTENT,
		.vbios = (uintptr_t)dev->pci_vga_option_rom,
	};
	for (unsigned int i = 0; i < ARRAY_SIZE(policy->bars); i++)
		policy->bars[i] = pci_read_config32(dev, PCI_BASE_ADDRESS_0 + 4 * i);

	/* The IA32 driver must be able to address both 64-bit BARs. */
	return policy->bars[1] || policy->bars[3] ? CB_ERR : CB_SUCCESS;
}

/* Discard partial edits. If the reload fails, VFCT can probe the ROM again. */
static void reload_vbios(struct device *dev)
{
	dev->pci_vga_option_rom = NULL;

	struct rom_header *rom = pci_rom_probe(dev);
	if (rom) {
		dev->pci_vga_option_rom = pci_rom_load(dev, rom);
		pci_rom_free(rom);
	}

	if (!dev->pci_vga_option_rom)
		printk(BIOS_ERR, "AMD GOP: could not restore the VBIOS\n");
}

static enum cb_err run_gop(struct device *dev, struct gop_mode *mode)
{
	struct gop_context context;
	struct gop_init_policy policy;
	const struct cbmem_entry *arena;
	uintptr_t entry;
	unsigned int status;

	if (prepare_policy(dev, &policy) != CB_SUCCESS) {
		printk(BIOS_ERR, "AMD GOP: memory decoding disabled or BAR above 4 GiB\n");
		return CB_ERR;
	}

	arena = cbmem_entry_add(CBMEM_ID_AMD_PEI_GOP, GOP_ARENA_SIZE);
	if (!arena || cbmem_entry_size(arena) < GOP_ARENA_SIZE) {
		printk(BIOS_ERR, "AMD GOP: no space for the host and driver\n");
		return CB_ERR;
	}

	entry = load_host(arena, &context);
	if (!entry) {
		cbmem_entry_remove(arena);
		printk(BIOS_ERR, "AMD GOP: could not load the IA32 host\n");
		return CB_ERR;
	}

	status = protected_mode_call_wrapper(entry, (uintptr_t)&context, (uintptr_t)&policy,
					     (uintptr_t)mode);
	/* Only the mode is copied out. The framebuffer and VBIOS live elsewhere. */
	cbmem_entry_remove(arena);

	if (status) {
		printk(BIOS_ERR, "AMD GOP: initialization failed, status=%#x\n", status);
		reload_vbios(dev);
		return CB_ERR;
	}

	return CB_SUCCESS;
}

static enum cb_err report_framebuffer(struct device *dev, const struct gop_mode *mode)
{
	const struct resource *bar = probe_resource(dev, PCI_BASE_ADDRESS_0);
	struct lb_framebuffer fb = {
		.physical_address = mode->framebuffer,
		.x_resolution = mode->width,
		.y_resolution = mode->height,
	};

	/* The framebuffer is part of the GPU's first BAR. */
	if (!bar || mode->framebuffer < bar->base || mode->framebuffer_size > bar->size ||
	    mode->framebuffer - bar->base > bar->size - mode->framebuffer_size)
		return CB_ERR;

	if (fb_set_gop_format(&fb, mode->pixel_format, mode->scanline,
			      mode->framebuffer_size) != CB_SUCCESS)
		return CB_ERR;

	return fb_add_framebuffer_info_ex(&fb) ? CB_SUCCESS : CB_ERR;
}

void amd_pei_gop_init(struct device *const dev)
{
	struct gop_mode mode = {0};

	if (!dev->pci_vga_option_rom) {
		printk(BIOS_ERR, "AMD GOP: no VBIOS loaded for %s\n", dev_path(dev));
		return;
	}

	if (run_gop(dev, &mode) == CB_SUCCESS && report_framebuffer(dev, &mode) != CB_SUCCESS)
		printk(BIOS_ERR,
		       "AMD GOP: refusing mode %ux%u, stride %u, format %u at %#llx, size %#llx\n",
		       mode.width, mode.height, mode.scanline, mode.pixel_format,
		       (unsigned long long)mode.framebuffer,
		       (unsigned long long)mode.framebuffer_size);

	/* Keep the PEIM's edits on success, even if we cannot publish its mode. */
	if (dev->pci_vga_option_rom)
		graphics_update_vbios_checksum(dev->pci_vga_option_rom);
}
