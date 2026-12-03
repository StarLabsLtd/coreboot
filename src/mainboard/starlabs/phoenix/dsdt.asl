/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi.h>

DefinitionBlock (
	"dsdt.aml",
	"DSDT",
	ACPI_DSDT_REV_2,
	OEM_ID,
	ACPI_TABLE_CREATOR,
	0x00010001	/* OEM Revision */
	)
{
	#include <acpi/dsdt_top.asl>
	#define ACPI_OSC_USB4
	#include <soc.asl>
	#undef ACPI_OSC_USB4

	Name(LIDS, 0)

	Scope (\_SB.PCI0)
	{
		/* PS/2 Keyboard */
		#include <drivers/pc80/pc/ps2_keyboard.asl>

		#include "acpi/pcie_power.asl"
		#include "acpi/usb4.asl"
	}

	#include <mainboard/starlabs/common/acpi/mainboard.asl>
	#include <mainboard/starlabs/common/acpi/touchpad.asl>

	/* General Purpose Events */
	#include "acpi/gpe.asl"
}
