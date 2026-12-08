/* SPDX-License-Identifier: GPL-2.0-only */

#include <arch/io.h>
#include <console/console.h>
#include <cpu/x86/smm.h>
#include <reset.h>
#include <smm_call.h>
#include <stdint.h>

static void apmc_log(const char *fn, u8 cmd)
{
	switch (cmd) {
	case APM_CNT_ACPI_DISABLE:
		printk(BIOS_DEBUG, "%s: Disabling ACPI.\n", fn);
		break;
	case APM_CNT_ACPI_ENABLE:
		printk(BIOS_DEBUG, "%s: Enabling ACPI.\n", fn);
		break;
	case APM_CNT_FINALIZE:
		printk(BIOS_DEBUG, "%s: Finalizing SMM.\n", fn);
		break;
	case APM_CNT_ELOG_GSMI:
		break;
	case APM_CNT_SMMSTORE:
	case APM_CNT_EFI_VARIABLE_SERVICE:
		break;
	case APM_CNT_CFR_RUNTIME_APPLY:
		if (CONFIG(DRIVERS_OPTION_CFR_RUNTIME_APPLY))
			break;
		printk(BIOS_DEBUG, "%s: Unknown APMC 0x%02x.\n", fn, cmd);
		break;
	case APM_CNT_ROM_ARMOR:
		break;
	case APM_CNT_SMMINFO:
		break;
	default:
		printk(BIOS_DEBUG, "%s: Unknown APMC 0x%02x.\n", fn, cmd);
		break;
	}
}

#if ENV_TEST
u32 apm_control_call_smm(u8 cmd);
#else
static u32 apm_control_call_smm(u8 cmd)
{
	return call_smm(cmd, 0, NULL);
}
#endif

enum cb_err apm_control(u8 cmd)
{
	/* Never proceed inside SMI handler or without one. */
	if (ENV_SMM || !CONFIG(HAVE_SMI_HANDLER))
		return CB_ERR;

	apmc_log(__func__, cmd);

	/* Now raise the SMI. */
	u32 ret = apm_control_call_smm(cmd);
	if (ENV_RAMSTAGE && CONFIG(ASS) && cmd == APM_CNT_FINALIZE) {
		/* A pending reboot means the service never became ready. */
		const bool ready =
			!(ret & (APM_FINALIZE_EFI_ERROR | APM_FINALIZE_REBOOT_REQUIRED));
		const bool capsule_ready = ready && !(ret & APM_FINALIZE_CAPSULE_UNAVAILABLE);

		efi_variable_service_publish(ready, capsule_ready);
	}

	if (CONFIG(SOC_INTEL_COMMON_BLOCK_SMM) && cmd == APM_CNT_FINALIZE && ret) {
		const bool reboot = CONFIG(ASS) && (ret & APM_FINALIZE_REBOOT_REQUIRED);
		const u32 errors = CONFIG(ASS) ? ret & ~(APM_FINALIZE_REBOOT_REQUIRED |
			APM_FINALIZE_CAPSULE_UNAVAILABLE) : ret;

		if (errors) {
			printk(BIOS_ERR, "APMC command 0x%02x failed.\n", cmd);
			if (CONFIG(SECURITY_FAIL_CLOSED))
				die("SMM finalization failed\n");
			return CB_ERR;
		}
		if (reboot) {
			printk(BIOS_INFO, "Rebooting after rewriting the EFI variable store\n");
			board_reset();
		}
	}

	printk(BIOS_DEBUG, "APMC done.\n");
	return CB_SUCCESS;
}

u8 apm_get_apmc(void)
{
	/* Read command byte from APMC SMI IO port */
	u8 cmd = inb(pm_acpi_smi_cmd_port());

	apmc_log("SMI#", cmd);
	return cmd;
}
