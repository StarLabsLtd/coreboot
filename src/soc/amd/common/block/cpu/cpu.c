/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <amdblocks/cpu.h>
#include <amdblocks/msr_zen.h>
#include <console/console.h>
#include <cpu/amd/cpuid.h>
#include <cpu/amd/msr.h>
#include <cpu/cpu.h>
#include <cpu/x86/mp.h>
#include <cpu/x86/msr.h>
#include <device/device.h>
#include <types.h>

int get_cpu_count_from_cpuid(void)
{
	return 1 + (cpuid_ecx(0x80000008) & 0xff);
}

/* SoCs with multiple packages may supply a discovered system-wide count. */
int get_cpu_count(void)
{
	if (CONFIG(SOC_AMD_COMMON_BLOCK_CPU_COUNT_FROM_TOPOLOGY))
		return soc_get_cpu_count();

	return get_cpu_count_from_cpuid();
}

int cpu_node_id(void)
{
	return ((cpuid_ecx(CPUID_ECX_NODE_ID) & CPUID_ECX_NODE_ID_MASK))
		>> CPUID_ECX_NODE_ID_SHIFT;
}

unsigned int get_threads_per_core(void)
{
	return 1 + ((cpuid_ebx(CPUID_EBX_CORE_ID) & CPUID_EBX_THREADS_MASK)
		    >> CPUID_EBX_THREADS_SHIFT);
}

/* Being called via mp_run_on_all_cpus() ensures this will run on the BSP first, then APs */
static void sync_psp_addr_msr(void *unused)
{
	static msr_t psp_addr_base;
	msr_t msr_temp;

	if (psp_addr_base.raw == 0ul) {
		msr_temp = rdmsr(PSP_ADDR_MSR);
		if (msr_temp.raw == 0ul) {
			printk(BIOS_ERR, "PSP_ADDR_MSR on BSP is 0; cannot program MSR on APs\n");
			return;
		}
		psp_addr_base.lo = msr_temp.lo;
		printk(BIOS_SPEW, "Read PSP_ADDR_MSR 0x%x from BSP\n", psp_addr_base.lo);
	} else {
		msr_temp = rdmsr(PSP_ADDR_MSR);
		if (msr_temp.raw == 0ul) {
			wrmsr(PSP_ADDR_MSR, psp_addr_base);
			printk(BIOS_SPEW, "Wrote PSP_ADDR_MSR 0x%x to AP\n", psp_addr_base.lo);
		}
	}
}

/* Per-thread settings that the FSP only restores on the APs when resuming from S3 */
static const uint32_t resume_msrs[] = {
	MCA_CTL_MASK_MSR(0),	/* Load-store unit */
	MCA_CTL_MASK_MSR(2),	/* L2 cache */
	MCA_CTL_MASK_MSR(6),	/* Floating point unit */
	HWCR_MSR,
	0xc00110dc,
	0xc00110de,
};

/* Runs on the BSP first, so without an AP the BSP gets its own values back */
static void read_resume_msrs(void *arg)
{
	msr_t *msrs = arg;

	if (cpu_index() > 1)
		return;

	for (size_t i = 0; i < ARRAY_SIZE(resume_msrs); i++)
		msrs[i] = rdmsr(resume_msrs[i]);
}

static void restore_bsp_msrs(void)
{
	msr_t msrs[ARRAY_SIZE(resume_msrs)];

	if (mp_run_on_all_cpus_synchronously(read_resume_msrs, msrs) != CB_SUCCESS)
		return;

	for (size_t i = 0; i < ARRAY_SIZE(resume_msrs); i++)
		wrmsr(resume_msrs[i], msrs[i]);
}

static void post_mp_init(struct device *unused)
{
	if (CONFIG(SOC_AMD_COMMON_BLOCK_CPU_SYNC_PSP_ADDR_MSR))
		mp_run_on_all_cpus(sync_psp_addr_msr, NULL);

	if (CONFIG(SOC_AMD_COMMON_BLOCK_CPU_RESTORE_BSP_MSRS) && acpi_is_wakeup_s3())
		restore_bsp_msrs();
}

struct device_operations amd_cpu_bus_ops = {
	.read_resources	= noop_read_resources,
	.set_resources	= noop_set_resources,
	.init		= mp_cpu_bus_init,
#if CONFIG(HAVE_ACPI_TABLES)
	.acpi_fill_ssdt	= generate_cpu_entries,
#endif
	.final = post_mp_init,
};
