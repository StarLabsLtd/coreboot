/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi_gnvs.h>
#include <common/gnvs.h>

size_t size_of_dnvs(void)
{
	if (CONFIG(DRIVERS_OPTION_CFR_RUNTIME) && CONFIG(STARLABS_TOUCHPAD))
		return sizeof(struct starlabs_device_nvs);

	return CONFIG(STARLABS_ACPI_EFI_OPTION_SMI) ? sizeof(struct starlabs_dnvs_efiopt) : 0;
}
