/* SPDX-License-Identifier: GPL-2.0-only */

/* WLAN root port: WLAN_WAKE_N (GPIO_18) wakes through GPE 0x0E. */
Scope (GP12)
{
	Name (_S0W, 0x03)
	Method (_PRW, 0, NotSerialized)
	{
		Return (Package () { 0x0E, 0x04 })
	}
}
