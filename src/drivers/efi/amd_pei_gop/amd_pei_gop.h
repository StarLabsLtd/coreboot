/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef DRIVERS_EFI_AMD_PEI_GOP_H
#define DRIVERS_EFI_AMD_PEI_GOP_H

#include <commonlib/bsd/compiler.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Ramstage runs in long mode and the host in protected mode. The structures
 * they share use fixed-width fields and 32-bit addresses.
 */
struct gop_range32 {
	uint32_t base;
	uint32_t size;
};

/* Memory below 4 GiB that ramstage gives to the host. */
struct gop_context {
	struct gop_range32 pool;	/* PEI pool and page allocations */
	struct gop_range32 image;	/* The relocated PEIM */
	struct gop_range32 trace;	/* Log text for ramstage to print */
	uint32_t trace_used;
};

#define GOP_POLICY_FORMAT	1
#define GOP_POLICY_CONTENT	1

/* The policy layout that the AMD PEI GOP driver expects, revision 1. */
struct gop_init_policy {
	uint16_t length;
	uint8_t format;
	uint8_t content;
	uint32_t bars[6];	/* The GPU's base address registers */
	uint32_t vbios;		/* Address of the ATOMBIOS image */
	uint8_t lid_closed;
	uint32_t width;		/* Zero selects the panel's preferred mode */
	uint32_t height;
} __packed;

/* The mode that the PEIM set. pixel_format is an EFI_GRAPHICS_PIXEL_FORMAT. */
struct gop_mode {
	uint64_t framebuffer;
	uint64_t framebuffer_size;
	uint32_t width;
	uint32_t height;
	uint32_t scanline;
	uint32_t pixel_format;
};

_Static_assert(sizeof(struct gop_context) == 28, "Cross-mode ABI size");
_Static_assert(sizeof(struct gop_init_policy) == 41, "IA32 policy ABI");
_Static_assert(sizeof(struct gop_mode) == 32, "Mode output ABI");

/* Ramstage: load the IA32 host rmodule and return its entry point, or 0. */
uintptr_t amd_pei_gop_load_rmodule(void *blob, size_t size, void *destination, size_t capacity);

/* Host: load the PEIM and return its entry point, or 0. */
uintptr_t load_pe32(const uint8_t *file, size_t length, void *destination, size_t capacity);

#endif
