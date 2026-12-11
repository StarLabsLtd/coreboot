/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <acpi/acpi.h>
#include <amdblocks/acpi.h>
#include <amdblocks/psp.h>
#include <amdblocks/smi.h>
#include <amdblocks/smm.h>
#include <arch/io.h>
#include <console/console.h>
#include <cpu/amd/amd64_save_state.h>
#include <cpu/amd/msr.h>
#include <cpu/x86/smm.h>
#include <delay.h>
#include <efi_variable_service.h>
#include <elog.h>
#include <security/tcg/opal_s3_smm.h>
#include <soc/smi.h>
#include <smmstore.h>
#include <types.h>

/* bits in smm_io_trap   */
#define SMM_IO_TRAP_PORT_OFFSET		16
#define SMM_IO_TRAP_PORT_ADDRESS_MASK	0xffff
#define SMM_IO_TRAP_RW			(1 << 0)
#define SMM_IO_TRAP_VALID		(1 << 1)

static inline u16 get_io_address(u32 info)
{
	return ((info >> SMM_IO_TRAP_PORT_OFFSET) &
		SMM_IO_TRAP_PORT_ADDRESS_MASK);
}

/* How long to wait for the CPU that raised the SMI to enter SMM. */
#define ISSUER_TIMEOUT_US 1000

static amd64_smm_state_save_area_t *find_issuer(int cmd)
{
	unsigned int core;
	amd64_smm_state_save_area_t *state;
	u32 smm_io_trap;
	u8 reg_al;

	/* Check all nodes looking for the one that issued the IO */
	for (core = 0; core < CONFIG_MAX_CPUS; core++) {
		state = smm_get_current_save_state(core);
		if (!state)
			continue;
		smm_io_trap = state->smm_io_trap_offset;
		/* Check for Valid IO Trap Word (bit1==1) */
		if (!(smm_io_trap & SMM_IO_TRAP_VALID))
			continue;
		/* Make sure it was a write (bit0==0) */
		if (smm_io_trap & SMM_IO_TRAP_RW)
			continue;
		/* Check for APMC IO port */
		if (pm_acpi_smi_cmd_port() != get_io_address(smm_io_trap))
			continue;
		/* Check AL against the requested command */
		reg_al = state->rax;
		if (reg_al == cmd)
			return state;
	}
	return NULL;
}

static void *find_save_state(int cmd)
{
	amd64_smm_state_save_area_t *state = find_issuer(cmd);

	for (int elapsed = 0; !state && elapsed < ISSUER_TIMEOUT_US; elapsed++) {
		udelay(1);
		state = find_issuer(cmd);
	}
	return state;
}

void handle_smi_gsmi(void)
{
	u8 sub_command;
	amd64_smm_state_save_area_t *io_smi;
	u32 reg_ebx;

	io_smi = find_save_state(APM_CNT_ELOG_GSMI);
	if (!io_smi)
		return;
	/* Command and return value in EAX */
	sub_command = (io_smi->rax >> 8) & 0xff;

	/* Parameter buffer in EBX */
	reg_ebx = io_smi->rbx;

	/* drivers/elog/gsmi.c */
	io_smi->rax = gsmi_exec(sub_command, &reg_ebx);
}

void handle_smi_store(void)
{
	u8 sub_command;
	amd64_smm_state_save_area_t *io_smi;
	u32 reg_ebx;

	io_smi = find_save_state(APM_CNT_SMMSTORE);
	if (!io_smi)
		return;
	/* Command and return value in EAX */
	sub_command = (io_smi->rax >> 8) & 0xff;

	/* Parameter buffer in EBX */
	reg_ebx = io_smi->rbx;

	/* drivers/smmstore/smi.c */
	io_smi->rax = smmstore_exec(sub_command, (void *)(uintptr_t)reg_ebx);
}

static void handle_smi_rom_armor(void)
{
	u8 sub_command;
	amd64_smm_state_save_area_t *io_smi;
	u32 reg_ebx;

	io_smi = find_save_state(APM_CNT_ROM_ARMOR);
	if (!io_smi)
		return;
	/* Command and return value in EAX */
	sub_command = (io_smi->rax >> 8) & 0xff;

	/* Parameter buffer in EBX */
	reg_ebx = io_smi->rbx;

	/* ROM Armor handler */
	io_smi->rax = rom_armor_exec(sub_command, (void *)(uintptr_t)reg_ebx);
}

/* ASS keeps its state in SMRAM, so SMRAM must be closed to everything but SMM. */
static bool smram_locked(void)
{
	const msr_t addr = rdmsr(SMM_ADDR_MSR);
	const msr_t mask = rdmsr(SMM_MASK_MSR);
	uintptr_t base;
	size_t size;

	smm_region(&base, &size);
	/* Bits 16:0 of the mask hold the valid bits and the memory types. */
	return is_smm_locked() && (mask.lo & SMM_TSEG_VALID) && addr.raw == base &&
	       ALIGN_DOWN(mask.lo, 128 * KiB) == (uint32_t)~(size - 1);
}

static void handle_smi_finalize(void)
{
	amd64_smm_state_save_area_t *io_smi = find_save_state(APM_CNT_FINALIZE);
	enum cb_err ret = CB_ERR;

	if (smram_locked())
		ret = ass_finalize();
	else
		printk(BIOS_ERR, "ASS: SMRAM is not locked\n");
	if (io_smi)
		io_smi->rax = ret == CB_SUCCESS ? 0 : 1;
}

static void handle_smi_ass(void)
{
	amd64_smm_state_save_area_t *io_smi = find_save_state(APM_CNT_EFI_VARIABLE_SERVICE);

	if (io_smi)
		io_smi->rax = ass_communicate();
}

void fch_apmc_smi_handler(void)
{
	const uint8_t cmd = apm_get_apmc();

	switch (cmd) {
	case APM_CNT_ACPI_ENABLE:
		fch_disable_power_button_smi();
		acpi_clear_pm_gpe_status();
		acpi_enable_sci();
		break;
	case APM_CNT_ACPI_DISABLE:
		acpi_disable_sci();
		fch_enable_power_button_smi();
		break;
	case APM_CNT_ELOG_GSMI:
		if (CONFIG(ELOG_GSMI))
			handle_smi_gsmi();
		break;
	case APM_CNT_SMMSTORE:
		if (CONFIG(SMMSTORE))
			handle_smi_store();
		break;
	case APM_CNT_ROM_ARMOR:
		if (CONFIG(SOC_AMD_COMMON_BLOCK_PSP_ROM_ARMOR3))
			handle_smi_rom_armor();
		break;
	case APM_CNT_FINALIZE:
		if (CONFIG(ASS))
			handle_smi_finalize();
		break;
	case APM_CNT_EFI_VARIABLE_SERVICE:
		if (CONFIG(ASS))
			handle_smi_ass();
		break;
	case APM_CNT_SMMINFO:
		psp_notify_smm();
		break;
	}

	if (opal_s3_smi_apmc(cmd))
		return;

	mainboard_smi_apmc(cmd);
}
