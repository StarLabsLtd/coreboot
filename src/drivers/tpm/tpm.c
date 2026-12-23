/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>
#include <bootstate.h>
#include <security/tpm/tspi.h>

static void init_tpm_dev(void *unused)
{
	bool s3resume = acpi_is_wakeup_s3();
	tpm_result_t rc = tpm_setup(s3resume);

	if (CONFIG(TPM_MEASURED_BOOT) && CONFIG(SECURITY_FAIL_CLOSED) && rc != TPM_SUCCESS)
		die("Unable to initialize measured boot\n");
}

BOOT_STATE_INIT_ENTRY(BS_DEV_INIT, BS_ON_EXIT, init_tpm_dev, NULL);
