/* SPDX-License-Identifier: GPL-2.0-only */

#if CONFIG(DRIVERS_OPTION_CFR_RUNTIME)

#include <common/touchpad.h>

#define TP_LO(value)		((value) & 0xff)
#define TP_HI(value)		((value) >> 8)
#define TP_FEATURE(id)		((I2C_HID_REPORT_TYPE_FEATURE << 4) | (id))

#if CONFIG(SOC_AMD_COMMON)
Scope (\_SB.I2C0)
#else
Scope (\_SB.PCI0.I2C0)
#endif
{
	External (TPPR, FieldUnitObj)
	External (TPRL, FieldUnitObj)
	External (TPFV, FieldUnitObj)

	Name (TPCN, ResourceTemplate ()
	{
		I2cSerialBusV2 (STARLABS_TOUCHPAD_I2C_ADDR, ControllerInitiated, 400000,
			AddressingMode7Bit, STARLABS_TOUCHPAD_I2C_PATH)
	})

	OperationRegion (TPOR, GenericSerialBus, Zero, 0x100)

	Field (TPOR, BufferAcc, NoLock, Preserve)
	{
		Connection (TPCN),
		AccessAs (BufferAcc, AttribSendReceive),
		TWAK, 8
	}

#if CONFIG(STARLABS_TOUCHPAD_CST)
	#include "cst.asl"
#else
	#include "pixart.asl"
#endif

	/* Allowed values in TPWR selector order. */
	Name (TPVL, Package ()
	{
		Package ()
		{
			STARLABS_TOUCHPAD_HAPTICS_LOW,
			STARLABS_TOUCHPAD_HAPTICS_MEDIUM,
			STARLABS_TOUCHPAD_HAPTICS_HIGH,
#if CONFIG(STARLABS_TOUCHPAD_CST)
			STARLABS_TOUCHPAD_HAPTICS_DEFAULT,
#else
			STARLABS_TOUCHPAD_HAPTICS_MIN,
#endif
			STARLABS_TOUCHPAD_HAPTICS_MAX
		},
		Package ()
		{
			STARLABS_TOUCHPAD_PRESS_FORCE_MINIMAL,
			STARLABS_TOUCHPAD_PRESS_FORCE_LOW,
			STARLABS_TOUCHPAD_PRESS_FORCE_AVERAGE,
			STARLABS_TOUCHPAD_PRESS_FORCE_HIGH,
			STARLABS_TOUCHPAD_PRESS_FORCE_HULK
		},
		Package ()
		{
			STARLABS_TOUCHPAD_RELEASE_FORCE_MINIMAL,
			STARLABS_TOUCHPAD_RELEASE_FORCE_LOW,
			STARLABS_TOUCHPAD_RELEASE_FORCE_AVERAGE,
			STARLABS_TOUCHPAD_RELEASE_FORCE_HIGH,
			STARLABS_TOUCHPAD_RELEASE_FORCE_HULK
		},
#if !CONFIG(STARLABS_TOUCHPAD_CST)
		Package ()
		{
			STARLABS_TOUCHPAD_RATE_RELAXED,
			STARLABS_TOUCHPAD_RATE_BALANCED,
			STARLABS_TOUCHPAD_RATE_FAST,
			STARLABS_TOUCHPAD_RATE_LUDICROUS,
			STARLABS_TOUCHPAD_RATE_PLAID
		}
#endif
	})

	Method (TPWR, 2, Serialized)
	{
		If (Arg0 >= SizeOf (TPVL))
		{
			Return (One)
		}
		If (Match (DerefOf (TPVL[Arg0]), MEQ, Arg1, MTR, 0, 0) == Ones)
		{
			Return (One)
		}

		Local0 = (Arg0 == One || Arg0 == 2)
		If (Local0)
		{
			If (!CondRefOf (TPFV))
			{
				Return (One)
			}
			If (TPFV != One)
			{
				Return (One)
			}

			If (Arg0 == One)
			{
				Local1 = Arg1
				Local2 = TPRL
			}
			Else
			{
				Local1 = TPPR
				Local2 = Arg1
			}
		}

		/* The touchpad ignores the first transfer after it has gone idle. */
		Local3 = TWAK
		Sleep (STARLABS_TOUCHPAD_WAKE_DELAY_MS)

		If (Local0)
		{
			TPFV = Zero
			Local3 = TPFR (Local1, Local2)
		}
#if !CONFIG(STARLABS_TOUCHPAD_CST)
		ElseIf (Arg0 == 3)
		{
			Local3 = TPRT (Arg1)
		}
#endif
		Else
		{
			Local3 = TPHV (Arg1)
		}

		/* The first byte returned by GenericSerialBus is the transfer status. */
		If (DerefOf (Local3[0]) != Zero)
		{
			Return (One)
		}
		If (Local0)
		{
			TPPR = Local1
			TPRL = Local2
			TPFV = One
		}

		Return (Zero)
	}
}

#endif
