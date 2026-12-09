/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <boot/coreboot_tables.h>
#include <bootmode.h>
#include <bootsplash.h>
#include <bootstate.h>
#include <cbmem.h>
#include <console/console.h>
#include <stdlib.h>
#include <string.h>
#include <symbols.h>
#include <timestamp.h>

#include "render_bmp.h"

#define MAX_SPLASH_TEXT_WIDTH 32

static size_t calculate_blt_buffer_size(struct bmp_image_header *header)
{
	const uint64_t pixels = (uint64_t)header->PixelWidth * header->PixelHeight;

	if (pixels > UINT32_MAX / sizeof(struct blt_pixel))
		return 0;

	return pixels * sizeof(struct blt_pixel);
}

static struct lb_boot_splash boot_splash_handoff;
static bool boot_splash_overwritten;

const struct lb_boot_splash *bootsplash_get_handoff(void)
{
	return boot_splash_handoff.bmp_address ? &boot_splash_handoff : NULL;
}

static size_t retained_bmp_stride(uint32_t width, uint32_t height)
{
	const struct bmp_image_header header = { .PixelWidth = width, .BitPerPixel = 24 };
	const size_t stride = bmp_row_stride(&header);

	if (!height || stride > (1 * MiB - sizeof(header)) / height)
		return 0;
	return stride;
}

static struct bmp_image_header *retain_splash(const struct blt_pixel *blt,
	uint32_t width, uint32_t height, unsigned int scale)
{
	const size_t stride = retained_bmp_stride(width, height);
	const size_t size = sizeof(struct bmp_image_header) + stride * height;

	if (!stride)
		return NULL;

	/* Whole pages put the entry in CBMEM's large region, which starts it on a page. */
	const size_t extent = ALIGN_UP(size, DYN_CBMEM_ALIGN_SIZE);
	const struct cbmem_entry *entry = cbmem_entry_add(CBMEM_ID_BOOT_SPLASH, extent);

	if (!entry || cbmem_entry_size(entry) < extent)
		return NULL;

	struct bmp_image_header *bmp = cbmem_entry_start(entry);
	if (!bmp || !IS_ALIGNED((uintptr_t)bmp, DYN_CBMEM_ALIGN_SIZE))
		return NULL;

	*bmp = (struct bmp_image_header) {
		.CharB = 'B', .CharM = 'M', .Size = size,
		.ImageOffset = sizeof(*bmp), .HeaderSize = 40,
		.PixelWidth = width, .PixelHeight = height, .Planes = 1, .BitPerPixel = 24,
		.ImageSize = stride * height,
	};
	memset(bmp + 1, 0, bmp->ImageSize);
	for (uint32_t y = 0; y < height; y++) {
		uint8_t *dst = (uint8_t *)(bmp + 1) + y * stride;
		const struct blt_pixel *src = blt +
			((height - y - 1) / scale) * (width / scale);

		for (uint32_t x = 0; x < width; x++) {
			*dst++ = src[x / scale].Blue;
			*dst++ = src[x / scale].Green;
			*dst++ = src[x / scale].Red;
		}
	}
	return bmp;
}

/*
 * Visual Representation of gop_width and calculate linear offset into the GOP buffer:
 *
 * GOP Display Buffer:
 *
 *      +------------------------------------------------+
 *      | 0                                              |
 *      | |--> gop_width pixels in this row              |
 *      +------------------------------------------------+
 *      | gop_width                                      |
 *      |                                                |
 *      | gop_width                                      |
 *      | ...                                            |
 *      +------------------------------------------------+
 *      | gop_width                                      |
 *      +------------------------------------------------+
 *
 * gop_width: Represents the width of a row in the GOP buffer.
 * - It is determined by the `orientation` of the image.
 * - For `LEFT_UP` and `RIGHT_UP`, the GOP width is the BMP image's `PixelHeight`.
 * - For `BOTTOM_UP` and `NORMAL`, the GOP width is the BMP image's `PixelWidth`.
 *
 * gop_x, gop_y: Coordinates within the GOP buffer where the blit will start.
 * - These are calculated by `bmp_calculate_adj_height_width` based on the `orientation`,
 * `blt_width`, and `blt_height`.
 *
 * Pointer to the calculated pixel in the GOP blit buffer, or NULL on error.
 * - Calculate `gop_blt_offset`as `gop_y * gop_width + gop_x` to determine the offset
 *   to access the correct pixel within `gop_blt_buffer`.
 * - `gop_y * gop_width` calculates the offset of the row.
 * - `gop_x` calculates the offset within that row.
 */
static struct blt_pixel *get_gop_blt_pixel(
	struct blt_pixel *gop_blt_buffer, const struct bmp_image_header *header,
	size_t blt_width, size_t blt_height, enum lb_fb_orientation orientation)
{
	size_t gop_x;
	size_t gop_y;
	uint32_t gop_width;
	uint32_t gop_height;

	bmp_get_oriented_dimensions(header, orientation, &gop_width, &gop_height);

	if (!bmp_calculate_adj_height_width(header, &gop_x, &gop_y, orientation,
					    blt_width, blt_height))
		return NULL;

	return &gop_blt_buffer[gop_y * gop_width + gop_x];
}

/*
 * Fill BMP image into BLT buffer format with optional orientation
 *
 * +------------------------------------------------------------------+
 * |  BMP Image (header: bmp_image_header)                        |
 * |  (PixelWidth, PixelHeight)                                       |
 * +------------------------------------------------------------------+
 *        |
 *        | (blt_width, blt_height) : Region to blit
 *        V
 * +------------------------------------------------------------------+
 * |  bmp_calculate_adj_height_width(header, adjusted_x, adjusted_y,  |
 * |                               orientation, blt_width, blt_height)|
 * +------------------------------------------------------------------+
 *        |
 *        | Calculates adjusted coordinates based on orientation:
 *        |   - flipped_x = header->PixelWidth - blt_width - 1
 *        |   - flipped_y = header->PixelHeight - blt_height - 1
 *        |   - Depending on 'orientation', adjusted_x and adjusted_y are set.
 *        V
 * +-------------------------------------------------------------------+
 * |  get_gop_blt_pixel(gop_blt_buffer, header, blt_width, blt_height, |
 * |                                                  orientation)     |
 * +-------------------------------------------------------------------+
 *        |
 *        | 1. Determines gop_width based on orientation:
 *        |    - LEFT_UP/RIGHT_UP: gop_width = header->PixelHeight,
 *        |    - BOTTOM_UP/NORMAL: gop_width = header->PixelWidth,
 *        | 2. Calls bmp_calculate_adj_height_width to get gop_x and gop_y.
 *        | 3. GOP BLT offset: calculates linear offset into the GOP buffer
 *        |    - gop_blt_offset = gop_y * gop_width + gop_x
 *        | 4. GOP BLT offset is used to access the correct regions in:
 *        V
 * +------------------------------------------------------------------+
 * |  GOP Blit Buffer (Framebuffer)                                   |
 * +------------------------------------------------------------------+
 */
static void *fill_blt_buffer(struct bmp_image_header *header,
	uintptr_t logo, size_t blt_buffer_size, enum lb_fb_orientation orientation)
{
	struct blt_pixel *gop_blt_buffer;
	struct blt_pixel *gop_blt_ptr;
	struct blt_pixel *gop_blt;
	uint8_t *bmp_image;
	uint8_t *bmp_header;
	struct bmp_color_map *color_map;
	size_t image_index;

	gop_blt_ptr = calloc(1, blt_buffer_size);
	if (!gop_blt_ptr) {
		printk(BIOS_ERR, "%s: out of memory. Consider increasing `CONFIG_HEAP_SIZE`\n",
		       __func__);
		return NULL;
	}

	bmp_image = ((uint8_t *)logo) + header->ImageOffset;
	bmp_header = bmp_image;
	gop_blt_buffer = gop_blt_ptr;
	color_map = (struct bmp_color_map *)(logo + sizeof(struct bmp_image_header));

	for (size_t height = 0; height < header->PixelHeight; height++) {
		for (size_t width = 0; width < header->PixelWidth; width++, bmp_image++) {
			size_t index = 0;

			gop_blt = get_gop_blt_pixel(gop_blt_buffer, header, width, height,
							 orientation);
			if (!gop_blt) {
				free(gop_blt_ptr);
				return NULL;
			}

			switch (header->BitPerPixel) {
			/* Translate 1-bit (2 colors) BMP to 24-bit color */
			case 1:
				for (index = 0; index < 8 && width < header->PixelWidth; index++) {
					uint8_t bit = ((*bmp_image) >> (7 - index)) & 0x1;
					gop_blt->Red = color_map[bit].Red;
					gop_blt->Green = color_map[bit].Green;
					gop_blt->Blue = color_map[bit].Blue;
					width++;
					gop_blt = get_gop_blt_pixel(gop_blt_buffer, header, width, height,
								 orientation);
					if (!gop_blt) {
						free(gop_blt_ptr);
						return NULL;
					}
				}
				width--;
				break;

			/* Translate 4-bit (16 colors) BMP Palette to 24-bit color */
			case 4:
				index = (*bmp_image) >> 4;
				gop_blt->Red = color_map[index].Red;
				gop_blt->Green = color_map[index].Green;
				gop_blt->Blue = color_map[index].Blue;
				if (width < (header->PixelWidth - 1)) {
					width++;
					gop_blt = get_gop_blt_pixel(gop_blt_buffer, header, width, height,
								 orientation);
					if (!gop_blt) {
						free(gop_blt_ptr);
						return NULL;
					}
					index = (*bmp_image) & 0x0f;
					gop_blt->Red = color_map[index].Red;
					gop_blt->Green = color_map[index].Green;
					gop_blt->Blue = color_map[index].Blue;
				}
				break;

			/* Translate 8-bit (256 colors) BMP Palette to 24-bit color */
			case 8:
				gop_blt->Red = color_map[*bmp_image].Red;
				gop_blt->Green = color_map[*bmp_image].Green;
				gop_blt->Blue = color_map[*bmp_image].Blue;
				break;

			/* For 24-bit BMP */
			case 24:
				gop_blt->Blue = *bmp_image++;
				gop_blt->Green = *bmp_image++;
				gop_blt->Red = *bmp_image;
				break;

			/* Convert 32 bit to 24bit bmp - just ignore the final byte of each pixel */
			case 32:
				gop_blt->Blue = *bmp_image++;
				gop_blt->Green = *bmp_image++;
				gop_blt->Red = *bmp_image++;
				break;

			/* Other bit format of BMP is not supported. */
			default:
				free(gop_blt_ptr);
				gop_blt_ptr = NULL;

				printk(BIOS_ERR, "%s, BMP Bit format not supported. 0x%X\n", __func__,
					 header->BitPerPixel);
				return NULL;
			}
		}
		image_index = (uintptr_t)bmp_image - (uintptr_t)bmp_header;
		/* Each row in BMP Image should be 4-byte align */
		if ((image_index % 4) != 0)
			bmp_image = bmp_image + (4 - (image_index % 4));
	}

	return gop_blt_ptr;
}

/* Helper function to perform the common BMP to GOP BLT conversion logic */
static bool convert_bmp_to_gop_blt_common(uintptr_t logo, size_t logo_size,
	uintptr_t *blt, size_t *blt_size, uint32_t *pixel_height,
	uint32_t *pixel_width, enum lb_fb_orientation orientation)
{
	size_t blt_buffer_size;
	struct bmp_image_header *bmp_header;

	*blt = 0;
	*blt_size = 0;
	*pixel_height = 0;
	*pixel_width = 0;
	if (!logo || logo_size < sizeof(*bmp_header))
		return false;

	bmp_header = (struct bmp_image_header *)logo;

	/* Authenticate BMP header and validate size against provided logo_size */
	if (!bmp_do_image_authentication(bmp_header) || (bmp_header->Size != logo_size))
		return false;

	if (bmp_header->Planes != 1 || bmp_header->PixelWidth > INT32_MAX ||
	    bmp_header->PixelHeight > INT32_MAX)
		return false;

	switch (bmp_header->BitPerPixel) {
	case 1:
	case 4:
	case 8:
	case 24:
	case 32:
		break;
	default:
		return false;
	}

	if (!bmp_pixel_data_fits(bmp_header, logo_size)) {
		printk(BIOS_ERR, "%s: BMP pixel data exceeds file bounds.\n", __func__);
		return false;
	}

	blt_buffer_size = calculate_blt_buffer_size(bmp_header);
	if (!blt_buffer_size)
		return false;

	if (bmp_get_color_map_num(bmp_header) < 0)
		return false;

	*blt = (uintptr_t)fill_blt_buffer(bmp_header, logo, blt_buffer_size, orientation);
	if (!*blt)
		return false;

	*blt_size = blt_buffer_size;
	bmp_get_oriented_dimensions(bmp_header, orientation, pixel_width, pixel_height);
	return true;
}

/* Convert a *.BMP graphics image to a blt buffer */
void load_and_convert_bmp_to_blt(uintptr_t *logo, size_t *logo_size,
	uintptr_t *blt, size_t *blt_size, uint32_t *pixel_height, uint32_t *pixel_width,
	enum lb_fb_orientation orientation)
{
	uintptr_t bmp;
	size_t bmp_size;

	if (!logo || !logo_size || !blt || !blt_size || !pixel_height || !pixel_width)
		return;

	*logo = 0;
	*logo_size = 0;
	bmp_size = 0;
	bmp = (uintptr_t)bmp_load_logo(&bmp_size);
	if (!convert_bmp_to_gop_blt_common(bmp, bmp_size, blt, blt_size,
					   pixel_height, pixel_width, orientation)) {
		bmp_release_logo();
		return;
	}
	*logo = bmp;
	*logo_size = bmp_size;
}

/* Convert a *.BMP graphics image (as per input `logo`) to a GOP blt buffer */
void convert_bmp_to_blt(uintptr_t logo, size_t logo_size,
	uintptr_t *blt, size_t *blt_size, uint32_t *pixel_height, uint32_t *pixel_width,
	enum lb_fb_orientation orientation)
{
	if (!blt || !blt_size || !pixel_height || !pixel_width)
		return;

	convert_bmp_to_gop_blt_common(logo, logo_size, blt, blt_size,
				      pixel_height, pixel_width, orientation);
}

/*
 * Calculates the destination coordinates for the logo based on both horizontal and
 * vertical alignment settings.
 *
 * horizontal_resolution: The horizontal resolution of the display panel.
 * vertical_resolution: The vertical resolution of the display panel.
 * logo_width: The width of the logo bitmap.
 * logo_height: The height of the logo bitmap.
 * halignment: The horizontal alignment setting. Use FW_SPLASH_HALIGNMENT_NONE
 *             if only vertical alignment is specified.
 * valignment: The vertical alignment setting. Use FW_SPLASH_VALIGNMENT_NONE
 *             if only horizontal alignment is specified.
 *
 * Returning `struct logo_coordinates` that contains the calculated x and y coordinates
 * for rendering the logo.
 */
struct logo_coordinates calculate_logo_coordinates(
	uint32_t horizontal_resolution, uint32_t vertical_resolution,
	uint32_t logo_width, uint32_t logo_height,
	enum fw_splash_horizontal_alignment halignment,
	enum fw_splash_vertical_alignment valignment)
{
	struct logo_coordinates coords;

	/* Calculate X coordinate */
	switch (halignment) {
	case FW_SPLASH_HALIGNMENT_LEFT:
		coords.x = 0;
		break;
	case FW_SPLASH_HALIGNMENT_RIGHT:
		coords.x = (horizontal_resolution > logo_width) ?
			   (horizontal_resolution - logo_width) : 0;
		break;
	default: /* FW_SPLASH_HALIGNMENT_CENTER (default) */
		coords.x = (horizontal_resolution > logo_width) ?
			   (horizontal_resolution - logo_width) / 2 : 0;
		break;
	}

	/* Calculate Y coordinate */
	switch (valignment) {
	case FW_SPLASH_VALIGNMENT_MIDDLE:
		coords.y = vertical_resolution / 2;
		break;
	case FW_SPLASH_VALIGNMENT_TOP:
		coords.y = 0;
		break;
	case FW_SPLASH_VALIGNMENT_BOTTOM:
		coords.y = (vertical_resolution > logo_height) ?
			   (vertical_resolution - logo_height) : 0;
		break;
	default: /* FW_SPLASH_VALIGNMENT_CENTER (default) */
		coords.y = (vertical_resolution > logo_height) ?
			   (vertical_resolution - logo_height) / 2 : 0;
		break;
	}

	return coords;
}

static void copy_logo_to_framebuffer(const struct logo_config *config,
	uintptr_t logo_buffer, uint32_t logo_width, uint32_t logo_height,
	unsigned int scale, struct logo_coordinates coords)
{
	const size_t pixel_size = sizeof(struct blt_pixel);
	uint8_t *framebuffer = (void *)config->framebuffer_base;

	for (uint32_t y = 0; y < logo_height; y++) {
		const struct blt_pixel *src = (const struct blt_pixel *)logo_buffer +
			(size_t)(y / scale) * (logo_width / scale);
		struct blt_pixel *dst = (void *)(framebuffer +
			((size_t)coords.y + y) * config->bytes_per_scanline +
			coords.x * pixel_size);

		if (scale == 1 && !config->framebuffer_rgbx) {
			memcpy(dst, src, logo_width * pixel_size);
			continue;
		}

		for (uint32_t x = 0; x < logo_width; x++) {
			struct blt_pixel pixel = src[x / scale];

			if (config->framebuffer_rgbx)
				pixel = (struct blt_pixel) {
					.Blue = pixel.Red,
					.Green = pixel.Green,
					.Red = pixel.Blue,
				};
			dst[x] = pixel;
		}
	}
}

/*
 * Adjust logo layout based on the panel orientation.
 *
 * logo_type: Logo type.
 * config: Logo configuration information.
 * logo_halignment: Resultant horizontal alignment setting.
 * logo_valignment: Resultant vertical alignment setting.
 * logo_bottom_margin: Resultant bottom margin.
 */
static void get_logo_layout(
	enum bootsplash_type logo_type,
	struct logo_config *config,
	enum fw_splash_horizontal_alignment *logo_halignment,
	enum fw_splash_vertical_alignment *logo_valignment,
	uint8_t *logo_bottom_margin
)
{
	if (!config || !logo_halignment || !logo_valignment || !logo_bottom_margin)
		return;

	if (logo_type == BOOTSPLASH_LOW_BATTERY || logo_type == BOOTSPLASH_CENTER ||
			logo_type == BOOTSPLASH_OFF_MODE_CHARGING) {
		*logo_halignment = config->halignment;
		*logo_valignment = config->valignment;
		/* Override logo alignment if the default screen orientation is not normal */
		if (config->panel_orientation != LB_FB_ORIENTATION_NORMAL)
			*logo_valignment = FW_SPLASH_VALIGNMENT_CENTER;
		*logo_bottom_margin = 0;
	} else if (logo_type == BOOTSPLASH_FOOTER) {
		*logo_halignment = FW_SPLASH_HALIGNMENT_CENTER;
		*logo_valignment = FW_SPLASH_VALIGNMENT_CENTER;
		switch (config->panel_orientation) {
		case LB_FB_ORIENTATION_RIGHT_UP:
			*logo_halignment = FW_SPLASH_HALIGNMENT_LEFT;
			break;
		case LB_FB_ORIENTATION_LEFT_UP:
			*logo_halignment = FW_SPLASH_HALIGNMENT_RIGHT;
			break;
		case LB_FB_ORIENTATION_BOTTOM_UP:
			*logo_valignment = FW_SPLASH_VALIGNMENT_TOP;
			break;
		default: /* LB_FB_ORIENTATION_NORMAL (default) */
			*logo_valignment = FW_SPLASH_VALIGNMENT_BOTTOM;
			break;
		}
		*logo_bottom_margin = config->logo_bottom_margin;
	} else { // Default values
		*logo_halignment = FW_SPLASH_HALIGNMENT_CENTER;
		*logo_valignment = FW_SPLASH_VALIGNMENT_CENTER;
		*logo_bottom_margin = 0;
	}
}

/* Reduce a double-density BLT in place, averaging each 2x2 pixel block. */
static void halve_logo_blt(struct blt_pixel *pixels, uint32_t width, uint32_t height)
{
	for (uint32_t y = 0; y < height / 2; y++) {
		for (uint32_t x = 0; x < width / 2; x++) {
			const struct blt_pixel *top = pixels + y * 2 * width + x * 2;
			const struct blt_pixel *bottom = top + width;
			struct blt_pixel pixel = {
				.Blue = (top[0].Blue + top[1].Blue + bottom[0].Blue +
					bottom[1].Blue) / 4,
				.Green = (top[0].Green + top[1].Green + bottom[0].Green +
					bottom[1].Green) / 4,
				.Red = (top[0].Red + top[1].Red + bottom[0].Red +
					bottom[1].Red) / 4,
			};

			pixels[y * (width / 2) + x] = pixel;
		}
	}
}

/*
 * Loads, converts, and renders a BMP logo to the framebuffer.
 *
 * logo_type: Logo type.
 * config: Logo configuration information.
 *
 * Returns 0 on success, -1 on failure.
 */
static int load_and_render_logo_to_framebuffer(
	enum bootsplash_type logo_type,
	struct logo_config *config
)
{
	int result = -1;
	uintptr_t logo;
	size_t logo_size = 0;
	size_t blt_size;
	uintptr_t blt_buffer;
	uint32_t logo_height, logo_width;
	struct logo_coordinates logo_coords;
	enum fw_splash_horizontal_alignment halignment;
	enum fw_splash_vertical_alignment valignment;
	uint8_t logo_bottom_margin;
	unsigned int scale = 1;

	if (!config)
		return -1;

	logo = (uintptr_t)bmp_load_logo_by_type(logo_type, &logo_size);

	if (!logo || logo_size < sizeof(struct bmp_image_header)) {
		printk(BIOS_ERR, "%s: BMP image (%zu) is less than expected minimum size (%zu).\n",
				 __func__, logo_size, sizeof(struct bmp_image_header));
		bmp_release_logo();
		return -1;
	}

	convert_bmp_to_blt(logo, logo_size, &blt_buffer, &blt_size,
				   &logo_height, &logo_width, config->panel_orientation);
	if (!blt_buffer) {
		bmp_release_logo();
		return -1;
	}

	const bool sideways = config->panel_orientation == LB_FB_ORIENTATION_LEFT_UP ||
		config->panel_orientation == LB_FB_ORIENTATION_RIGHT_UP;
	const uint32_t display_width = sideways ? config->vertical_resolution :
		config->horizontal_resolution;
	const uint32_t display_height = sideways ? config->horizontal_resolution :
		config->vertical_resolution;
	const bool hidpi = display_width > 1920 && display_height > 1080;

	if (CONFIG(BMP_LOGO_HIDPI) && logo_type == BOOTSPLASH_CENTER) {
		if (logo_width % 2 || logo_height % 2)
			goto out;
		if (!hidpi) {
			halve_logo_blt((void *)blt_buffer, logo_width, logo_height);
			logo_width /= 2;
			logo_height /= 2;
		}
	}

	if (logo_width > config->horizontal_resolution ||
	    logo_height > config->vertical_resolution) {
		printk(BIOS_ERR, "%s: Logo (%ux%u) exceeds display resolution (%ux%u).\n",
		       __func__, logo_width, logo_height,
		       config->horizontal_resolution, config->vertical_resolution);
		goto out;
	}

	get_logo_layout(logo_type, config, &halignment, &valignment, &logo_bottom_margin);

	logo_coords = calculate_logo_coordinates(config->horizontal_resolution,
		 config->vertical_resolution, logo_width, logo_height, halignment, valignment);

	/* Enlarge the primary on HiDPI only when the retained BMP fits. */
	if (CONFIG(BOOT_SPLASH_HANDOFF) && logo_type == BOOTSPLASH_CENTER &&
	    !CONFIG(BMP_LOGO_HIDPI) && hidpi &&
	    logo_width <= config->horizontal_resolution / 2 &&
	    logo_height <= config->vertical_resolution / 2 &&
	    retained_bmp_stride(logo_width * 2, logo_height * 2)) {
		struct logo_coordinates scaled_coords = calculate_logo_coordinates(
			config->horizontal_resolution, config->vertical_resolution,
			logo_width * 2, logo_height * 2, halignment, valignment);

		if (scaled_coords.x <= config->horizontal_resolution &&
		    scaled_coords.y <= config->vertical_resolution &&
		    logo_width * 2 <= config->horizontal_resolution - scaled_coords.x &&
		    logo_height * 2 <= config->vertical_resolution - scaled_coords.y) {
			scale = 2;
			logo_coords = scaled_coords;
		}
	}

	logo_width *= scale;
	logo_height *= scale;

	if (logo_bottom_margin) {
		switch (config->panel_orientation) {
		case LB_FB_ORIENTATION_RIGHT_UP:
			logo_coords.x = logo_bottom_margin;
			break;
		case LB_FB_ORIENTATION_LEFT_UP:
			logo_coords.x = (logo_coords.x > logo_bottom_margin) ?
					(logo_coords.x - logo_bottom_margin) : 0;
			break;
		case LB_FB_ORIENTATION_BOTTOM_UP:
			logo_coords.y = logo_bottom_margin;
			break;
		default: /* LB_FB_ORIENTATION_NORMAL (default) */
			logo_coords.y = (logo_coords.y > logo_bottom_margin) ?
					(logo_coords.y - logo_bottom_margin) : 0;
			break;
		}
	}

	if (logo_coords.x > config->horizontal_resolution ||
	    logo_width > config->horizontal_resolution - logo_coords.x ||
	    logo_coords.y > config->vertical_resolution ||
	    logo_height > config->vertical_resolution - logo_coords.y) {
		goto out;
	}

	const bool retain = CONFIG(BOOT_SPLASH_HANDOFF) && logo_type == BOOTSPLASH_CENTER;
	const struct bmp_image_header *bmp = NULL;

	/*
	 * CBMEM can only remove its newest entry, so release the source logo
	 * before adding the retained bitmap.
	 */
	bmp_release_logo();
	if (retain) {
		bmp = retain_splash((const void *)blt_buffer, logo_width, logo_height, scale);
		if (!bmp)
			goto out;

		/*
		 * Clear the screen first, so nothing drawn earlier remains beside
		 * the splash the record describes.
		 */
		memset((void *)config->framebuffer_base, 0,
			(size_t)config->bytes_per_scanline * config->vertical_resolution);
	}
	/* Invalidate the handoff if another image covers the splash. */
	const bool overlaps_primary = CONFIG(BOOT_SPLASH_HANDOFF) &&
	    logo_type != BOOTSPLASH_CENTER &&
	    boot_splash_handoff.bmp_address &&
	    boot_splash_handoff.framebuffer_address == config->framebuffer_base &&
	    logo_coords.x <
		boot_splash_handoff.image_offset_x + boot_splash_handoff.image_width &&
	    logo_coords.x + logo_width > boot_splash_handoff.image_offset_x &&
	    logo_coords.y <
		boot_splash_handoff.image_offset_y + boot_splash_handoff.image_height &&
	    logo_coords.y + logo_height > boot_splash_handoff.image_offset_y;
	copy_logo_to_framebuffer(config, blt_buffer, logo_width, logo_height, scale,
				 logo_coords);
	if (retain) {
		boot_splash_handoff = (struct lb_boot_splash) {
			.tag = LB_TAG_BOOT_SPLASH, .size = sizeof(boot_splash_handoff),
			.revision = LB_BOOT_SPLASH_REVISION,
			.flags = LB_BOOT_SPLASH_FLAG_DISPLAYED | LB_BOOT_SPLASH_FLAG_BMP,
			.framebuffer_address = config->framebuffer_base,
			.image_offset_x = logo_coords.x, .image_offset_y = logo_coords.y,
			.image_width = logo_width, .image_height = logo_height,
			.bmp_address = (uintptr_t)bmp, .bmp_size = bmp->Size,
		};
	} else if (overlaps_primary) {
		const struct cbmem_entry *entry = cbmem_entry_find(CBMEM_ID_BOOT_SPLASH);

		boot_splash_handoff.bmp_address = 0;
		boot_splash_overwritten = true;
		if (entry)
			cbmem_entry_remove(entry);
	}

	result = 0;
out:
	bmp_release_logo();
	free((void *)blt_buffer);
	return result;
}

/*
 * Loads, converts, and renders a BMP logo to the framebuffer.
 * The logo type (primary or low battery etc.) is selected dynamically.
 *
 * config: Logo configuration information.
 *
 */
void render_logo_to_framebuffer(struct logo_config *config)
{
	if (!config)
		return;

	if (config->framebuffer_base == 0) {
		/* Try to load from already populated framebuffer information */
		const struct lb_framebuffer *fb = get_lb_framebuffer();
		/* Exit if framebuffer is still not available */
		if (!fb)
			return;
		if ((uintptr_t)fb->physical_address != fb->physical_address) {
			printk(BIOS_WARNING, "Framebuffer above 4GiB, skipping logo\n");
			return;
		}
		const bool rgbx = fb->red_mask_pos == 0 && fb->blue_mask_pos == 16;
		const bool bgrx = fb->red_mask_pos == 16 && fb->blue_mask_pos == 0;

		if (fb->bits_per_pixel != 32 || (!rgbx && !bgrx) || fb->green_mask_pos != 8 ||
		    fb->red_mask_size != 8 || fb->green_mask_size != 8 ||
		    fb->blue_mask_size != 8 ||
		    (fb->reserved_mask_size &&
		     (fb->reserved_mask_size != 8 || fb->reserved_mask_pos != 24))) {
			printk(BIOS_WARNING,
			       "CBFS Logo: Unsupported framebuffer pixel format\n");
			return;
		}
		/*
		 * A payload must be able to work out the pixels per line as
		 * bytes_per_line * 8 / bits_per_pixel and the framebuffer size as
		 * bytes_per_line * y_resolution from this record in 32 bits.
		 */
		if (CONFIG(BOOT_SPLASH_HANDOFF) &&
		    (fb->bytes_per_line % sizeof(struct blt_pixel) ||
		     fb->bytes_per_line > UINT32_MAX / 8 ||
		     (uint64_t)fb->bytes_per_line * fb->y_resolution > UINT32_MAX)) {
			printk(BIOS_WARNING,
			       "CBFS Logo: Unsupported framebuffer stride or span\n");
			return;
		}
		config->framebuffer_rgbx = rgbx;
		config->framebuffer_base = fb->physical_address;
		config->horizontal_resolution = fb->x_resolution;
		config->vertical_resolution = fb->y_resolution;
		config->bytes_per_scanline = fb->bytes_per_line;
		config->panel_orientation = fb->orientation;
	}

	if ((unsigned int)config->panel_orientation > LB_FB_ORIENTATION_RIGHT_UP) {
		printk(BIOS_WARNING, "CBFS Logo: Invalid framebuffer orientation\n");
		return;
	}

	if (!config->framebuffer_base ||
	    !config->horizontal_resolution || !config->vertical_resolution ||
	    !config->bytes_per_scanline ||
	    config->vertical_resolution >
		(UINTPTR_MAX - config->framebuffer_base) / config->bytes_per_scanline)
		return;

	/* Ensure bytes_per_scanline is sufficient for the horizontal resolution */
	const uint64_t min_scanline_bytes = (uint64_t)config->horizontal_resolution *
				 sizeof(struct blt_pixel);

	if (min_scanline_bytes > config->bytes_per_scanline) {
		printk(BIOS_ERR, "CBFS Logo: Invalid stride %u for resolution %ux%u\n",
		       config->bytes_per_scanline,
		       config->horizontal_resolution,
		       config->vertical_resolution);
		return;
	}

	/*
	 * Note: cb_logo.c and fsp_report_framebuffer_info() check FSP's framebuffer
	 * geometry against its allocation. The coreboot table records no framebuffer
	 * size, so other x86 framebuffers cannot be checked here. For non-Intel
	 * architectures (e.g., ARM/ARM64) using memlayout, we validate the footprint
	 * against the linker region size.
	 */
#if CONFIG(ARCH_ARM) || CONFIG(ARCH_ARM64)
	const uint64_t required_fb_size = (uint64_t)config->vertical_resolution *
					 config->bytes_per_scanline;

	if (REGION_SIZE(framebuffer) > 0 && required_fb_size > REGION_SIZE(framebuffer)) {
		printk(BIOS_ERR,
			"CBFS Logo: Geometry footprint (%llu B) exceeds framebuffer region size (%zu B)\n",
			   required_fb_size, REGION_SIZE(framebuffer));
		return;
	}
#endif
	/*
	 * If the device is in low-battery mode and the low-battery splash screen is being
	 * displayed, prevent further operation and bail out early.
	 */
	if (platform_is_low_battery_shutdown_needed()) {
		if (load_and_render_logo_to_framebuffer(BOOTSPLASH_LOW_BATTERY, config) != 0) {
			printk(BIOS_ERR, "%s: Failed to render low-battery logo.\n", __func__);
		}

		/* Display Text message at the footer of splash screen if supported */
		if (CONFIG(FRAMEBUFFER_SPLASH_TEXT)) {
			char msg[MAX_SPLASH_TEXT_WIDTH];
			if (platform_get_splash_text(BOOTSPLASH_LOW_BATTERY, msg, MAX_SPLASH_TEXT_WIDTH))
				render_text_to_framebuffer(config, msg, BOOTSPLASH_TEXT_FOOTER);
		}
		return;
	}

	/*
	 * If the device has booted due to cable power insertion aka off-mode then display
	 * off-mode charging user notification and bail out early.
	 */
	if (platform_is_off_mode_charging_active()) {
		if (load_and_render_logo_to_framebuffer(BOOTSPLASH_OFF_MODE_CHARGING, config) != 0)
			printk(BIOS_ERR, "%s: Failed to render off-mode charging logo.\n", __func__);

		/* Display Text message at the footer of splash screen if supported */
		if (CONFIG(FRAMEBUFFER_SPLASH_TEXT)) {
			char msg[MAX_SPLASH_TEXT_WIDTH];
			if (platform_get_splash_text(BOOTSPLASH_OFF_MODE_CHARGING, msg,
					 MAX_SPLASH_TEXT_WIDTH))
				render_text_to_framebuffer(config, msg, BOOTSPLASH_TEXT_FOOTER);
		}
		return;
	}

	/* Render the main logo */
	if (load_and_render_logo_to_framebuffer(BOOTSPLASH_CENTER, config) != 0) {
		printk(BIOS_ERR, "%s: Failed to render main splash screen logo.\n", __func__);
	} else if (CONFIG(SPLASH_SCREEN_FOOTER)) {
		/* Render the footer logo */
		if (load_and_render_logo_to_framebuffer(BOOTSPLASH_FOOTER, config) != 0)
			printk(BIOS_ERR, "%s: Failed to render footer logo.\n", __func__);
	}
}

__weak void platform_get_logo_config(struct logo_config *config) { }

void bootsplash_render_primary(void)
{
	struct logo_config logo = { 0 };

	if (!CONFIG(BOOT_SPLASH_HANDOFF) || bootsplash_get_handoff() ||
	    boot_splash_overwritten)
		return;
	platform_get_logo_config(&logo);
	render_logo_to_framebuffer(&logo);
	if (bootsplash_get_handoff())
		timestamp_add_now(TS_FIRMWARE_SPLASH_RENDERED);
}

static void render_primary_logo(void *argument)
{
	bootsplash_render_primary();
}

static void release_logo(void *arg_unused)
{
	bmp_release_logo();
}

BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_EXIT, release_logo, NULL);

BOOT_STATE_INIT_ENTRY(BS_POST_DEVICE, BS_ON_EXIT, render_primary_logo, NULL);
