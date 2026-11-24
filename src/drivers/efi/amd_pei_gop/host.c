/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * The PEI services that the AMD IA32 GOP PEIM uses. Ramstage loads this
 * rmodule below 4 GiB and calls _start() in protected mode.
 */

#include <commonlib/bsd/compiler.h>
#include <commonlib/bsd/helpers.h>
#include <stdbool.h>
#include <string.h>
#include <PiPei.h>
#include <Pi/PiHob.h>
#include <Ppi/Graphics.h>

#include "amd_pei_gop.h"

#define MAX_PPIS		32
#define POOL_ALIGNMENT		8
/* A present 32-bit interrupt gate for ring 0. */
#define INTERRUPT_GATE		0x8e

/* The build embeds the IA32 PE32 driver as it is. */
extern const UINT8 _binary_amd_gop_efi_start[];
extern const UINT8 _binary_amd_gop_efi_end[];

/* __builtin_setjmp() needs five words. */
static void *abort_jump[5];

static const EFI_PEI_PPI_DESCRIPTOR *ppis[MAX_PPIS];
static size_t ppi_count;
static uintptr_t pool_end;
static uintptr_t pool_next;

static struct {
	EFI_HOB_HANDOFF_INFO_TABLE phit;
	EFI_HOB_GUID_TYPE input;
	UINT32 input_data[4];
	EFI_HOB_GENERIC_HEADER end;
} hobs = {
	.phit = {
		.Header = { EFI_HOB_TYPE_HANDOFF, sizeof(hobs.phit) },
		.Version = EFI_HOB_HANDOFF_TABLE_VERSION,
		.BootMode = BOOT_WITH_FULL_CONFIGURATION,
	},
	/*
	 * The Phoenix PEIM (PI 1.2.0.0d) reads three fields without checking
	 * whether the GUID lookup succeeded. Supply the HOB to avoid reads
	 * from low memory. A value >= 0x100 in input_data[2] skips the
	 * optional data.
	 */
	.input = {
		.Header = { EFI_HOB_TYPE_GUID_EXTENSION,
			    sizeof(hobs.input) + sizeof(hobs.input_data) },
		.Name = { 0xa90f3dfd, 0xdb05, 0x4e73,
			  { 0x86, 0x75, 0x0d, 0xd1, 0x0f, 0x66, 0x9e, 0x0f } },
	},
	.input_data = { [2] = 0x100 },
	.end = { EFI_HOB_TYPE_END_OF_HOB_LIST, sizeof(hobs.end) },
};

static void EFIAPI copy_memory(void *dst, void *src, UINTN size)
{
	memmove(dst, src, size);
}

static bool same_guid(const EFI_GUID *a, const EFI_GUID *b)
{
	return a && b && !memcmp(a, b, sizeof(*a));
}

static EFI_STATUS EFIAPI install_ppi(const EFI_PEI_SERVICES **pei,
				     const EFI_PEI_PPI_DESCRIPTOR *list)
{
	UINTN count = 0;

	if (!list)
		return EFI_INVALID_PARAMETER;

	for (;;) {
		if (count >= ARRAY_SIZE(ppis) - ppi_count)
			return EFI_OUT_OF_RESOURCES;
		if (!(list[count].Flags & EFI_PEI_PPI_DESCRIPTOR_PPI) || !list[count].Guid)
			return EFI_INVALID_PARAMETER;
		if (list[count++].Flags & EFI_PEI_PPI_DESCRIPTOR_TERMINATE_LIST)
			break;
	}

	for (UINTN i = 0; i < count; i++)
		ppis[ppi_count++] = &list[i];

	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI locate_ppi(const EFI_PEI_SERVICES **pei, const EFI_GUID *guid,
				    UINTN instance, EFI_PEI_PPI_DESCRIPTOR **descriptor,
				    void **ppi)
{
	if (!guid || !ppi)
		return EFI_INVALID_PARAMETER;

	for (UINTN i = 0; i < ppi_count; i++) {
		if (!same_guid(guid, ppis[i]->Guid))
			continue;
		if (instance--)
			continue;
		if (descriptor)
			*descriptor = (EFI_PEI_PPI_DESCRIPTOR *)ppis[i];
		*ppi = ppis[i]->Ppi;
		return EFI_SUCCESS;
	}

	return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI get_hobs(const EFI_PEI_SERVICES **pei, void **list)
{
	if (!list)
		return EFI_INVALID_PARAMETER;

	*list = &hobs;
	return EFI_SUCCESS;
}

/* The driver ignores the result, and nothing reads the HOBs it would add. */
static EFI_STATUS EFIAPI create_hob(const EFI_PEI_SERVICES **pei, UINT16 type, UINT16 length,
				    void **result)
{
	return EFI_OUT_OF_RESOURCES;
}

static EFI_STATUS EFIAPI allocate_pool(const EFI_PEI_SERVICES **pei, UINTN size, void **result)
{
	const UINTN start = ALIGN_UP(pool_next, POOL_ALIGNMENT);

	if (!result)
		return EFI_INVALID_PARAMETER;
	if (size > pool_end - start)
		return EFI_OUT_OF_RESOURCES;

	*result = (void *)start;
	pool_next = start + size;
	hobs.phit.EfiFreeMemoryBottom = pool_next;

	return EFI_SUCCESS;
}

struct idtr {
	UINT16 limit;
	UINT32 base;
} __packed;

struct gate {
	UINT16 low;
	UINT16 selector;
	UINT8 zero;
	UINT8 flags;
	UINT16 high;
} __packed;

static struct gate gates[256] __aligned(16);

/* Runs on the faulting stack at the same privilege, so it can unwind to _start. */
static void __noreturn fault(void)
{
	asm volatile("cld");
	__builtin_longjmp(abort_jump, 1);
}

static void install_idt(struct idtr *saved)
{
	const struct idtr next = {sizeof(gates) - 1, (UINTN)gates};
	UINT16 selector;

	asm volatile("sidt %0" : "=m"(*saved));
	asm volatile("mov %%cs, %0" : "=r"(selector));
	for (UINTN i = 0; i < ARRAY_SIZE(gates); i++) {
		gates[i] = (struct gate){
			.low = (UINTN)fault & 0xffff,
			.selector = selector,
			.flags = INTERRUPT_GATE,
			.high = (UINTN)fault >> 16,
		};
	}
	asm volatile("lidt %0" ::"m"(next) : "memory");
}

static EFI_GUID graphics_guid = EFI_PEI_GRAPHICS_PPI_GUID;

static const EFI_PEI_SERVICES services = {
	.Hdr = {
		.Signature = PEI_SERVICES_SIGNATURE,
		.Revision = PEI_SERVICES_REVISION,
		.HeaderSize = sizeof(services),
	},
	.InstallPpi = install_ppi,
	.LocatePpi = locate_ppi,
	.GetHobList = get_hobs,
	.CreateHob = create_hob,
	.AllocatePool = allocate_pool,
	.CopyMem = copy_memory,
};
static const EFI_PEI_SERVICES *services_pointer = &services;

static void initialize(const struct gop_range32 *pool)
{
	pool_next = pool->base;
	pool_end = pool->base + pool->size;

	hobs.phit.EfiMemoryBottom = pool_next;
	hobs.phit.EfiMemoryTop = pool_end;
	hobs.phit.EfiFreeMemoryBottom = pool_next;
	hobs.phit.EfiFreeMemoryTop = pool_end;
	hobs.phit.EfiEndOfHobList = (UINTN)&hobs.end;
}

static EFI_STATUS read_mode(const EFI_PEI_GRAPHICS_PPI *graphics, struct gop_mode *output)
{
	EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mode;
	EFI_STATUS status;

	memset(&mode, 0, sizeof(mode));
	status = graphics->GraphicsPpiGetMode(&mode);
	if (EFI_ERROR(status))
		return status;
	if (!mode.Info || mode.SizeOfInfo < sizeof(*mode.Info))
		return EFI_PROTOCOL_ERROR;

	*output = (struct gop_mode) {
		.framebuffer = mode.FrameBufferBase,
		.framebuffer_size = mode.FrameBufferSize,
		.width = mode.Info->HorizontalResolution,
		.height = mode.Info->VerticalResolution,
		.scanline = mode.Info->PixelsPerScanLine,
		.pixel_format = mode.Info->PixelFormat,
	};

	return EFI_SUCCESS;
}

static EFI_STATUS run_peim(uintptr_t entry, struct gop_init_policy *policy,
			   struct gop_mode *output)
{
	EFI_PEI_GRAPHICS_PPI *graphics;
	EFI_STATUS status;

	status = ((EFI_PEIM_ENTRY_POINT2)entry)((void *)_binary_amd_gop_efi_start,
						&services_pointer);
	if (EFI_ERROR(status))
		return status;

	status = locate_ppi(&services_pointer, &graphics_guid, 0, NULL, (void **)&graphics);
	if (EFI_ERROR(status))
		return status;
	if (!graphics || !graphics->GraphicsPpiInit || !graphics->GraphicsPpiGetMode)
		return EFI_PROTOCOL_ERROR;

	status = graphics->GraphicsPpiInit(policy);
	if (EFI_ERROR(status))
		return status;

	return read_mode(graphics, output);
}

/* The rmodule entry point has no header to declare it. */
UINT32 EFIAPI _start(struct gop_context *context, struct gop_init_policy *policy,
		     struct gop_mode *output);

UINT32 EFIAPI _start(struct gop_context *context, struct gop_init_policy *policy,
		     struct gop_mode *output)
{
	EFI_STATUS status;
	struct idtr saved;
	uintptr_t entry;

	initialize(&context->pool);
	memset(output, 0, sizeof(*output));

	entry = load_pe32(_binary_amd_gop_efi_start,
			  _binary_amd_gop_efi_end - _binary_amd_gop_efi_start,
			  (void *)(uintptr_t)context->image.base, context->image.size);
	if (!entry)
		return EFI_LOAD_ERROR;

	install_idt(&saved);
	if (__builtin_setjmp(abort_jump))
		status = EFI_ABORTED;
	else
		status = run_peim(entry, policy, output);
	asm volatile("lidt %0" :: "m"(saved) : "memory");
	return status;
}
