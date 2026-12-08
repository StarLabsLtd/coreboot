/* SPDX-License-Identifier: GPL-2.0-only */

#include <common/touchpad.h>

#define TP_LO(value)		((value) & 0xff)
#define TP_HI(value)		((value) >> 8)
#define TP_FEATURE(id)		((I2C_HID_REPORT_TYPE_FEATURE << 4) | (id))
#define TP_EXTENDED_ID		0x0f

/*
 * Bytes sent after the command register's low byte: command register high
 * byte, report type and ID, opcode, extended report ID (rate only), data
 * register (LE16), report length (LE16), report ID, payload.
 */
#define TP_HAPTICS_LEN		9
#define TP_FORCE_LEN		12
#define TP_RATE_LEN		12

External (\_SB.PCI0.I2C0.TPPR, IntObj)
External (\_SB.PCI0.I2C0.TPRL, IntObj)

Scope (\_SB.PCI0.I2C0)
{
	Name (TPCN, ResourceTemplate ()
	{
		I2cSerialBusV2 (STARLABS_TOUCHPAD_I2C_ADDR, ControllerInitiated, 400000,
			AddressingMode7Bit, "\\_SB.PCI0.I2C0")
	})

	Mutex (TPMX, 0)

	OperationRegion (TPOR, GenericSerialBus, Zero, 0x100)

	Field (TPOR, BufferAcc, NoLock, Preserve)
	{
		Connection (TPCN),
		AccessAs (BufferAcc, AttribSendReceive),
		TWAK, 8
	}

	Field (TPOR, BufferAcc, NoLock, Preserve)
	{
		Connection (TPCN),
		AccessAs (BufferAcc, AttribBytes (TP_HAPTICS_LEN)),
		Offset (STARLABS_TOUCHPAD_FALLBACK_CMD_REG),
		THPW, 8
	}

	Field (TPOR, BufferAcc, NoLock, Preserve)
	{
		Connection (TPCN),
		AccessAs (BufferAcc, AttribBytes (TP_FORCE_LEN)),
		Offset (STARLABS_TOUCHPAD_FALLBACK_CMD_REG),
		TFCW, 8
	}

	Field (TPOR, BufferAcc, NoLock, Preserve)
	{
		Connection (TPCN),
		AccessAs (BufferAcc, AttribBytes (TP_RATE_LEN)),
		Offset (STARLABS_TOUCHPAD_FALLBACK_CMD_REG),
		TRTW, 8
	}

	/* The touchpad ignores the first transfer after it has gone idle. */
	Method (TPWK, 0, Serialized)
	{
		Local0 = TWAK
		Sleep (STARLABS_TOUCHPAD_WAKE_DELAY_MS)
		Return (Local0)
	}

	/* Return 0 if the GenericSerialBus status byte reports success. */
	Method (TPST, 1, Serialized)
	{
		If (DerefOf (Arg0[0]) == Zero)
		{
			Return (Zero)
		}

		Return (One)
	}

	Method (TFRC, 2, Serialized)
	{
		TPWK ()
		Local0 = Buffer (2 + TP_FORCE_LEN)
		{
			0, TP_FORCE_LEN,
			TP_HI (STARLABS_TOUCHPAD_FALLBACK_CMD_REG),
			TP_FEATURE (STARLABS_TOUCHPAD_FORCE_REPORT_ID),
			I2C_HID_OPCODE_SET_REPORT,
			TP_LO (STARLABS_TOUCHPAD_FALLBACK_DATA_REG),
			TP_HI (STARLABS_TOUCHPAD_FALLBACK_DATA_REG),
			7, 0,
			STARLABS_TOUCHPAD_FORCE_REPORT_ID
		}
		Local0[10] = TP_LO (Arg0)
		Local0[11] = TP_HI (Arg0)
		Local0[12] = TP_LO (Arg1)
		Local0[13] = TP_HI (Arg1)
		Return (TPST (TFCW = Local0))
	}

	Method (THAP, 1, Serialized)
	{
		If (Arg0 > STARLABS_TOUCHPAD_HAPTICS_MAX)
		{
			Return (One)
		}

		TPWK ()
		Local0 = Buffer (2 + TP_HAPTICS_LEN)
		{
			0, TP_HAPTICS_LEN,
			TP_HI (STARLABS_TOUCHPAD_FALLBACK_CMD_REG),
			TP_FEATURE (STARLABS_TOUCHPAD_HAPTICS_REPORT_ID),
			I2C_HID_OPCODE_SET_REPORT,
			TP_LO (STARLABS_TOUCHPAD_FALLBACK_DATA_REG),
			TP_HI (STARLABS_TOUCHPAD_FALLBACK_DATA_REG),
			4, 0,
			STARLABS_TOUCHPAD_HAPTICS_REPORT_ID
		}
		Local0[10] = Arg0
		Return (TPST (THPW = Local0))
	}

	Method (TFPR, 1, Serialized)
	{
		If (Match (Package () {
				STARLABS_TOUCHPAD_PRESS_FORCE_MINIMAL,
				STARLABS_TOUCHPAD_PRESS_FORCE_LOW,
				STARLABS_TOUCHPAD_PRESS_FORCE_AVERAGE,
				STARLABS_TOUCHPAD_PRESS_FORCE_HIGH,
				STARLABS_TOUCHPAD_PRESS_FORCE_HULK
			}, MEQ, Arg0, MTR, 0, 0) == Ones)
		{
			Return (One)
		}

		Acquire (TPMX, 0xFFFF)
		If (TFRC (Arg0, TPRL))
		{
			Release (TPMX)
			Return (One)
		}

		TPPR = Arg0
		Release (TPMX)
		Return (Zero)
	}

	Method (TFRL, 1, Serialized)
	{
		If (Match (Package () {
				STARLABS_TOUCHPAD_RELEASE_FORCE_MINIMAL,
				STARLABS_TOUCHPAD_RELEASE_FORCE_LOW,
				STARLABS_TOUCHPAD_RELEASE_FORCE_AVERAGE,
				STARLABS_TOUCHPAD_RELEASE_FORCE_HIGH,
				STARLABS_TOUCHPAD_RELEASE_FORCE_HULK
			}, MEQ, Arg0, MTR, 0, 0) == Ones)
		{
			Return (One)
		}

		Acquire (TPMX, 0xFFFF)
		If (TFRC (TPPR, Arg0))
		{
			Release (TPMX)
			Return (One)
		}

		TPRL = Arg0
		Release (TPMX)
		Return (Zero)
	}

	Method (TRPT, 1, Serialized)
	{
		If (Match (Package () {
				STARLABS_TOUCHPAD_RATE_RELAXED,
				STARLABS_TOUCHPAD_RATE_BALANCED,
				STARLABS_TOUCHPAD_RATE_FAST,
				STARLABS_TOUCHPAD_RATE_LUDICROUS,
				STARLABS_TOUCHPAD_RATE_PLAID
			}, MEQ, Arg0, MTR, 0, 0) == Ones)
		{
			Return (One)
		}

		TPWK ()
		Local0 = Buffer (2 + TP_RATE_LEN)
		{
			0, TP_RATE_LEN,
			TP_HI (STARLABS_TOUCHPAD_FALLBACK_CMD_REG),
			TP_FEATURE (TP_EXTENDED_ID),
			I2C_HID_OPCODE_SET_REPORT,
			STARLABS_TOUCHPAD_USER_REG_REPORT_ID,
			TP_LO (STARLABS_TOUCHPAD_FALLBACK_DATA_REG),
			TP_HI (STARLABS_TOUCHPAD_FALLBACK_DATA_REG),
			6, 0,
			STARLABS_TOUCHPAD_USER_REG_REPORT_ID,
			STARLABS_TOUCHPAD_USER_REG_ADDR_RATE,
			STARLABS_TOUCHPAD_USER_REG_BANK
		}
		Local0[13] = Arg0
		Return (TPST (TRTW = Local0))
	}
}
