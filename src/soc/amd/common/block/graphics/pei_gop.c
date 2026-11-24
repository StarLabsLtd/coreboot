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
#include <string.h>
#include <types.h>

/* The host, the PEIM and what the PEIM allocates share one area below 4 GiB. */
#define GOP_HOST_SIZE	(128 * KiB)
#define GOP_POOL_SIZE	(16 * MiB)
#define GOP_IMAGE_SIZE	(132 * KiB)
#define GOP_TRACE_SIZE	(64 * KiB)
#define GOP_ARENA_SIZE	(GOP_HOST_SIZE + GOP_POOL_SIZE + GOP_IMAGE_SIZE + GOP_TRACE_SIZE)

/* Every pixel format that the GOP reports is 32 bits wide. */
#define GOP_BYTES_PER_PIXEL	4

struct pixel {
	uint8_t pos;
	uint8_t size;
};

/* Indexed by EFI_GRAPHICS_PIXEL_FORMAT. */
static const struct gop_pixel_format {
	struct pixel red;
	struct pixel green;
	struct pixel blue;
	struct pixel reserved;
} gop_pixel_formats[] = {
	{ {0, 8}, {8, 8}, {16, 8}, {24, 8} },	/* PixelRedGreenBlueReserved8BitPerColor */
	{ {16, 8}, {8, 8}, {0, 8}, {24, 8} },	/* PixelBlueGreenRedReserved8BitPerColor */
};

static enum cb_err prepare_context(struct gop_context *context, uintptr_t *entry)
{
	void *arena = cbmem_add(CBMEM_ID_AMD_PEI_GOP, GOP_ARENA_SIZE);
	const uintptr_t base = (uintptr_t)arena;
	size_t host_size;

	if (!arena || base > UINT32_MAX - GOP_ARENA_SIZE)
		return CB_ERR;

	*context = (struct gop_context) {
		.pool = { base + GOP_HOST_SIZE, GOP_POOL_SIZE },
		.image = { base + GOP_HOST_SIZE + GOP_POOL_SIZE, GOP_IMAGE_SIZE },
		.trace = { base + GOP_HOST_SIZE + GOP_POOL_SIZE + GOP_IMAGE_SIZE,
			   GOP_TRACE_SIZE },
	};
	memset((void *)(uintptr_t)context->trace.base, 0, context->trace.size);

	void *host = cbfs_map("amd/pei_gop", &host_size);
	if (!host)
		return CB_ERR;

	*entry = amd_pei_gop_load_rmodule(host, host_size, arena, GOP_HOST_SIZE);
	cbfs_unmap(host);

	return *entry ? CB_SUCCESS : CB_ERR;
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

	/* The policy has no room for the upper halves of the two 64-bit BARs. */
	return policy->bars[1] || policy->bars[3] ? CB_ERR : CB_SUCCESS;
}

/* The PEIM may have changed the image before it failed. */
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
	uintptr_t entry;
	unsigned int status;

	if (prepare_policy(dev, &policy) != CB_SUCCESS ||
	    prepare_context(&context, &entry) != CB_SUCCESS) {
		printk(BIOS_ERR, "AMD GOP: preparation failed\n");
		return CB_ERR;
	}

	status = protected_mode_call_wrapper(entry, (uintptr_t)&context, (uintptr_t)&policy,
					     (uintptr_t)mode);
	printk(BIOS_DEBUG, "%.*s", (int)MIN(context.trace_used, context.trace.size),
	       (const char *)(uintptr_t)context.trace.base);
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
	const struct gop_pixel_format *format;
	struct lb_framebuffer framebuffer;

	if (mode->pixel_format >= ARRAY_SIZE(gop_pixel_formats))
		return CB_ERR;

	/* Bound every consumer of the reported framebuffer to the GOP allocation. */
	if (mode->width > mode->scanline || mode->scanline > UINT32_MAX / GOP_BYTES_PER_PIXEL ||
	    (uint64_t)mode->scanline * GOP_BYTES_PER_PIXEL * mode->height >
	    mode->framebuffer_size)
		return CB_ERR;

	/* The framebuffer is part of the GPU's first BAR. */
	if (!bar || mode->framebuffer < bar->base || mode->framebuffer_size > bar->size ||
	    mode->framebuffer - bar->base > bar->size - mode->framebuffer_size)
		return CB_ERR;

	format = &gop_pixel_formats[mode->pixel_format];
	framebuffer = (struct lb_framebuffer) {
		.physical_address = mode->framebuffer,
		.x_resolution = mode->width,
		.y_resolution = mode->height,
		.bytes_per_line = mode->scanline * GOP_BYTES_PER_PIXEL,
		.bits_per_pixel = GOP_BYTES_PER_PIXEL * 8,
		.red_mask_pos = format->red.pos,
		.red_mask_size = format->red.size,
		.green_mask_pos = format->green.pos,
		.green_mask_size = format->green.size,
		.blue_mask_pos = format->blue.pos,
		.blue_mask_size = format->blue.size,
		.reserved_mask_pos = format->reserved.pos,
		.reserved_mask_size = format->reserved.size,
	};

	return fb_add_framebuffer_info_ex(&framebuffer) ? CB_SUCCESS : CB_ERR;
}

void amd_pei_gop_init(struct device *const dev)
{
	struct gop_mode mode = {0};

	/* graphics_set_resources() loaded the image, so VFCT has it even if the GOP fails. */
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

	if (dev->pci_vga_option_rom)
		graphics_update_vbios_checksum(dev->pci_vga_option_rom);
}
