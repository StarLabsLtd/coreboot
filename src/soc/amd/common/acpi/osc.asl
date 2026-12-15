/* SPDX-License-Identifier: GPL-2.0-only */

#include <acpi/acpi_osc.h>

/*
 * Platform-Wide _OSC Operating System Capabilities
 *
 * Arg0: A Buffer containing a UUID
 * Arg1: An Integer containing a Revision ID of the buffer format
 * Arg2: An Integer containing a count of entries in Arg3
 * Arg3: A Buffer containing a list of DWORD capabilities
 */
Method (_OSC, 4, NotSerialized) {
	CreateDWordField (Arg3, 0, CDW1)
	If (Arg0 == ToUUID (OSC_SB_UUID)) {
		/* Don't mask any capability bits off. */
		Return (Arg3)
	}
#ifdef ACPI_OSC_USB4
	If (Arg0 == ToUUID (OSC_USB4_UUID)) {
		If (Arg1 != One) {
			CDW1 |= OSC_CDW1_UNRECOGNIZED_REVISION
			Return (Arg3)
		}
		If (Arg2 != 3 || SizeOf (Arg3) < 12) {
			CDW1 |= OSC_CDW1_UNKNOWN_FAILURE
			Return (Arg3)
		}
		CreateDWordField (Arg3, 8, CDW3)
		Local0 = CDW3 & OSC_USB4_CONTROL_MASK
		If (Local0 != CDW3) {
			CDW1 |= OSC_CDW1_CAPABILITIES_MASKED
			CDW3 = Local0
		}
		Return (Arg3)
	}
#endif
	CDW1 |= OSC_CDW1_UNRECOGNIZED_UUID
	Return (Arg3)
}
