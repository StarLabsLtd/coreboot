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
#define MAX_NOTIFICATIONS	16
#define HOB_LIST_SIZE		(16 * KiB)
#define HOB_ALIGNMENT		8
/* The largest aligned length that the 16-bit HobLength can hold. */
#define MAX_HOB_LENGTH		0xfff8
#define POOL_ALIGNMENT		8
/* A present 32-bit interrupt gate for ring 0. */
#define INTERRUPT_GATE		0x8e

/* The build wraps the PEIM in an FFS file with a single PE32 section. */
extern const UINT8 _binary_amd_gop_ffs_start[];
extern const UINT8 _binary_amd_gop_ffs_end[];

static struct gop_context *active_context;
/* __builtin_setjmp() needs five words. */
static void *abort_jump[5];
static EFI_STATUS abort_status;

static EFI_PEI_SERVICES services;
static const EFI_PEI_SERVICES *services_pointer = &services;
static const EFI_PEI_PPI_DESCRIPTOR *ppis[MAX_PPIS];
static const EFI_PEI_NOTIFY_DESCRIPTOR *notifications[MAX_NOTIFICATIONS];
static size_t ppi_count;
static size_t notify_count;
static uintptr_t pool_start;
static uintptr_t pool_end;
static uintptr_t pool_next;
static UINT64 hobs[HOB_LIST_SIZE / sizeof(UINT64)];
static size_t hob_end;

static const UINT8 *peim_sections(void)
{
	return _binary_amd_gop_ffs_start + sizeof(EFI_FFS_FILE_HEADER);
}

static const UINT8 *peim_image(void)
{
	return peim_sections() + sizeof(EFI_COMMON_SECTION_HEADER);
}

static void log_text(const char *text)
{
	char *trace = (char *)(uintptr_t)active_context->trace.base;

	while (*text && active_context->trace_used < active_context->trace.size)
		trace[active_context->trace_used++] = *text++;
}

static void log_hex(UINT32 value)
{
	static const char digits[] = "0123456789abcdef";
	char text[] = "00000000\n";

	for (int i = 0; i < 8; i++)
		text[i] = digits[(value >> (28 - 4 * i)) & 0xf];

	log_text(text);
}

/* Abandon graphics initialization and return the status from _start. */
static void __noreturn abort_peim(EFI_STATUS status, const char *message)
{
	log_text(message);
	abort_status = status;
	__builtin_longjmp(abort_jump, 1);
}

static void EFIAPI copy_memory(void *dst, void *src, UINTN size)
{
	memmove(dst, src, size);
}

static void EFIAPI fill_memory(void *dst, UINTN size, UINT8 value)
{
	memset(dst, value, size);
}

static bool same_guid(const EFI_GUID *a, const EFI_GUID *b)
{
	return a && b && !memcmp(a, b, sizeof(*a));
}

static void notify_one(const EFI_PEI_PPI_DESCRIPTOR *ppi)
{
	size_t count = notify_count;

	for (size_t i = 0; i < count; i++) {
		const EFI_PEI_NOTIFY_DESCRIPTOR *n = notifications[i];

		if (same_guid(ppi->Guid, n->Guid))
			n->Notify((EFI_PEI_SERVICES **)&services_pointer,
				  (EFI_PEI_NOTIFY_DESCRIPTOR *)n, ppi->Ppi);
	}
}

static EFI_STATUS EFIAPI install_ppi(const EFI_PEI_SERVICES **pei,
				     const EFI_PEI_PPI_DESCRIPTOR *list)
{
	UINTN first = ppi_count;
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

	for (UINTN i = 0; i < count; i++) {
		log_text("InstallPpi ");
		log_hex(list[i].Guid->Data1);
		ppis[ppi_count++] = &list[i];
	}
	for (UINTN i = 0; i < count; i++)
		notify_one(ppis[first + i]);

	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI locate_ppi(const EFI_PEI_SERVICES **pei, const EFI_GUID *guid,
				    UINTN instance, EFI_PEI_PPI_DESCRIPTOR **descriptor,
				    void **ppi)
{
	if (!guid || !ppi)
		return EFI_INVALID_PARAMETER;

	log_text("LocatePpi ");
	log_hex(guid->Data1);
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

static EFI_STATUS EFIAPI reinstall_ppi(const EFI_PEI_SERVICES **pei,
				       const EFI_PEI_PPI_DESCRIPTOR *old,
				       const EFI_PEI_PPI_DESCRIPTOR *new)
{
	if (!old || !new || !(new->Flags & EFI_PEI_PPI_DESCRIPTOR_PPI) ||
	    !same_guid(old->Guid, new->Guid))
		return EFI_INVALID_PARAMETER;

	for (UINTN i = 0; i < ppi_count; i++) {
		if (ppis[i] == old) {
			ppis[i] = new;
			notify_one(new);
			return EFI_SUCCESS;
		}
	}

	return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI notify_ppi(const EFI_PEI_SERVICES **pei,
				    const EFI_PEI_NOTIFY_DESCRIPTOR *list)
{
	const UINTN installed = ppi_count;
	UINTN count = 0;

	if (!list)
		return EFI_INVALID_PARAMETER;

	for (;;) {
		if (count >= ARRAY_SIZE(notifications) - notify_count)
			return EFI_OUT_OF_RESOURCES;
		if (!list[count].Guid || !list[count].Notify)
			return EFI_INVALID_PARAMETER;
		if (!(list[count].Flags & EFI_PEI_PPI_DESCRIPTOR_NOTIFY_CALLBACK) ||
		    (list[count].Flags & EFI_PEI_PPI_DESCRIPTOR_NOTIFY_DISPATCH))
			return EFI_UNSUPPORTED;
		if (list[count++].Flags & EFI_PEI_PPI_DESCRIPTOR_TERMINATE_LIST)
			break;
	}

	for (UINTN i = 0; i < count; i++)
		notifications[notify_count++] = &list[i];

	for (UINTN i = 0; i < count; i++) {
		for (UINTN j = 0; j < installed; j++)
			if (same_guid(list[i].Guid, ppis[j]->Guid))
				list[i].Notify((EFI_PEI_SERVICES **)pei,
					       (EFI_PEI_NOTIFY_DESCRIPTOR *)&list[i],
					       ppis[j]->Ppi);
	}

	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI get_boot_mode(const EFI_PEI_SERVICES **pei, EFI_BOOT_MODE *mode)
{
	if (!mode)
		return EFI_INVALID_PARAMETER;

	*mode = BOOT_WITH_FULL_CONFIGURATION;
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI get_hobs(const EFI_PEI_SERVICES **pei, void **list)
{
	if (!list)
		return EFI_INVALID_PARAMETER;

	*list = hobs;
	return EFI_SUCCESS;
}

static void end_hob_list(void)
{
	EFI_HOB_HANDOFF_INFO_TABLE *phit = (void *)hobs;
	EFI_HOB_GENERIC_HEADER *end = (void *)((UINT8 *)hobs + hob_end);

	end->HobType = EFI_HOB_TYPE_END_OF_HOB_LIST;
	end->HobLength = sizeof(*end);
	phit->EfiEndOfHobList = (UINTN)end;
}

static EFI_STATUS EFIAPI create_hob(const EFI_PEI_SERVICES **pei, UINT16 type, UINT16 length,
				    void **result)
{
	const UINTN size = ALIGN_UP((UINTN)length, HOB_ALIGNMENT);
	EFI_HOB_GENERIC_HEADER *hob = (void *)((UINT8 *)hobs + hob_end);

	if (!result || type == EFI_HOB_TYPE_END_OF_HOB_LIST ||
	    length < sizeof(EFI_HOB_GENERIC_HEADER) || size > MAX_HOB_LENGTH)
		return EFI_INVALID_PARAMETER;
	if (size > sizeof(hobs) - sizeof(EFI_HOB_GENERIC_HEADER) - hob_end)
		return EFI_OUT_OF_RESOURCES;

	/* Clear the new HOB and the end marker that follows it. */
	memset(hob, 0, size + sizeof(*hob));
	hob->HobType = type;
	hob->HobLength = size;
	hob_end += size;
	end_hob_list();
	*result = hob;

	return EFI_SUCCESS;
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
	((EFI_HOB_HANDOFF_INFO_TABLE *)hobs)->EfiFreeMemoryBottom = pool_next;

	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI allocate_pages(const EFI_PEI_SERVICES **pei, EFI_MEMORY_TYPE type,
					UINTN pages, EFI_PHYSICAL_ADDRESS *result)
{
	const UINTN start = ALIGN_UP(pool_next, EFI_PAGE_SIZE);
	EFI_HOB_MEMORY_ALLOCATION *hob;
	EFI_STATUS status;

	if (!result || !pages)
		return EFI_INVALID_PARAMETER;
	if (pages > (pool_end - start) / EFI_PAGE_SIZE)
		return EFI_OUT_OF_RESOURCES;

	status = create_hob(pei, EFI_HOB_TYPE_MEMORY_ALLOCATION, sizeof(*hob), (void **)&hob);
	if (EFI_ERROR(status))
		return status;

	hob->AllocDescriptor.MemoryBaseAddress = start;
	hob->AllocDescriptor.MemoryLength = pages * EFI_PAGE_SIZE;
	hob->AllocDescriptor.MemoryType = type;
	*result = start;
	pool_next = start + pages * EFI_PAGE_SIZE;
	((EFI_HOB_HANDOFF_INFO_TABLE *)hobs)->EfiFreeMemoryBottom = pool_next;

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

/* PEIMs read the PEI services pointer from the four bytes below the IDT. */
static struct {
	UINT32 padding;
	const EFI_PEI_SERVICES **pointer;
	struct gate gates[256];
} private_idt __aligned(16);

/* Runs on the faulting stack at the same privilege, so it can unwind to _start. */
static void __noreturn fault(void)
{
	asm volatile("cld");
	abort_peim(EFI_ABORTED, "Processor exception in GOP host\n");
}

static void install_idt(struct idtr *saved)
{
	const struct idtr next = {sizeof(private_idt.gates) - 1, (UINTN)private_idt.gates};
	UINT16 selector;

	asm volatile("sidt %0" : "=m"(*saved));
	asm volatile("mov %%cs, %0" : "=r"(selector));
	private_idt.pointer = &services_pointer;
	for (UINTN i = 0; i < ARRAY_SIZE(private_idt.gates); i++) {
		private_idt.gates[i] = (struct gate){
			.low = (UINTN)fault & 0xffff,
			.selector = selector,
			.flags = INTERRUPT_GATE,
			.high = (UINTN)fault >> 16,
		};
	}
	asm volatile("lidt %0" ::"m"(next) : "memory");
}

static EFI_GUID graphics_guid = EFI_PEI_GRAPHICS_PPI_GUID;

static EFI_STATUS EFIAPI report_code(const EFI_PEI_SERVICES **pei, EFI_STATUS_CODE_TYPE type,
				     EFI_STATUS_CODE_VALUE value, UINT32 instance,
				     const EFI_GUID *caller, const EFI_STATUS_CODE_DATA *data)
{
	log_text("PI status ");
	log_hex(type);
	log_hex(value);
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI register_shadow(EFI_PEI_FILE_HANDLE file)
{
	return file == (void *)_binary_amd_gop_ffs_start ? EFI_ALREADY_STARTED :
							    EFI_INVALID_PARAMETER;
}

static EFI_STATUS EFIAPI find_volume(const EFI_PEI_SERVICES **pei, UINTN instance,
				     EFI_PEI_FV_HANDLE *volume)
{
	if (!volume)
		return EFI_INVALID_PARAMETER;

	*volume = NULL;
	return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI find_section(const EFI_PEI_SERVICES **pei, EFI_SECTION_TYPE type,
				      EFI_PEI_FILE_HANDLE file, void **data)
{
	if (!data)
		return EFI_INVALID_PARAMETER;
	if (file != (void *)_binary_amd_gop_ffs_start || type != EFI_SECTION_PE32)
		return EFI_NOT_FOUND;

	*data = (void *)peim_image();
	return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI file_info(EFI_PEI_FILE_HANDLE file, EFI_FV_FILE_INFO *info)
{
	if (file != (void *)_binary_amd_gop_ffs_start || !info)
		return EFI_INVALID_PARAMETER;

	memset(info, 0, sizeof(*info));
	/* An FFS file starts with its name. */
	memcpy(&info->FileName, _binary_amd_gop_ffs_start, sizeof(info->FileName));
	info->FileType = EFI_FV_FILETYPE_PEIM;
	info->Buffer = (void *)peim_sections();
	info->BufferSize = _binary_amd_gop_ffs_end - peim_sections();
	return EFI_SUCCESS;
}

static void initialize(void)
{
	EFI_HOB_HANDOFF_INFO_TABLE *phit = (void *)hobs;

	memset(&services, 0, sizeof(services));
	services.Hdr.Signature = PEI_SERVICES_SIGNATURE;
	services.Hdr.Revision = PEI_SERVICES_REVISION;
	services.Hdr.HeaderSize = sizeof(services);
	services.InstallPpi = install_ppi;
	services.ReInstallPpi = reinstall_ppi;
	services.LocatePpi = locate_ppi;
	services.NotifyPpi = notify_ppi;
	services.GetBootMode = get_boot_mode;
	services.GetHobList = get_hobs;
	services.CreateHob = create_hob;
	services.AllocatePool = allocate_pool;
	services.AllocatePages = allocate_pages;
	services.CopyMem = copy_memory;
	services.SetMem = fill_memory;
	services.ReportStatusCode = report_code;
	services.RegisterForShadow = register_shadow;
	services.FfsFindNextVolume = find_volume;
	services.FfsFindSectionData = find_section;
	services.FfsGetFileInfo = file_info;

	memset(hobs, 0, sizeof(hobs));
	phit->Header.HobType = EFI_HOB_TYPE_HANDOFF;
	phit->Header.HobLength = sizeof(*phit);
	phit->Version = EFI_HOB_HANDOFF_TABLE_VERSION;
	phit->BootMode = BOOT_WITH_FULL_CONFIGURATION;
	phit->EfiMemoryBottom = pool_start;
	phit->EfiMemoryTop = pool_end;
	phit->EfiFreeMemoryBottom = pool_start;
	phit->EfiFreeMemoryTop = pool_end;
	hob_end = sizeof(*phit);
	end_hob_list();
}

static EFI_STATUS read_mode(const EFI_PEI_GRAPHICS_PPI *graphics, struct gop_mode *output)
{
	EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mode;
	EFI_STATUS status;

	memset(&mode, 0, sizeof(mode));
	status = graphics->GraphicsPpiGetMode(&mode);
	if (EFI_ERROR(status))
		return status;
	if (mode.SizeOfInfo < sizeof(*mode.Info))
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

	status = ((EFI_PEIM_ENTRY_POINT2)entry)((void *)_binary_amd_gop_ffs_start,
						&services_pointer);
	log_text("PEIM status ");
	log_hex(status);
	if (EFI_ERROR(status))
		return status;

	status = locate_ppi(&services_pointer, &graphics_guid, 0, NULL, (void **)&graphics);
	if (EFI_ERROR(status))
		return status;
	if (!graphics || !graphics->GraphicsPpiInit || !graphics->GraphicsPpiGetMode)
		return EFI_PROTOCOL_ERROR;

	status = graphics->GraphicsPpiInit(policy);
	log_text("GraphicsPpiInit status ");
	log_hex(status);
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

	active_context = context;
	pool_start = context->pool.base;
	pool_end = context->pool.base + context->pool.size;
	pool_next = pool_start;
	initialize();
	memset(output, 0, sizeof(*output));

	entry = load_pe32(peim_image(), _binary_amd_gop_ffs_end - peim_image(),
			  (void *)(uintptr_t)context->image.base, context->image.size);
	if (!entry)
		return EFI_LOAD_ERROR;

	install_idt(&saved);
	if (__builtin_setjmp(abort_jump))
		status = abort_status;
	else
		status = run_peim(entry, policy, output);
	asm volatile("lidt %0" :: "m"(saved) : "memory");
	return status;
}
