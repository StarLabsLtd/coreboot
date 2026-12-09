/* SPDX-License-Identifier: GPL-2.0-only */

/*
 * CFR enums and structs which are used to control EC settings.
 */

#include <drivers/option/cfr_frontend.h>
#include "ec.h"

/*
 * Keyboard Backlight Timeout
 */
static const struct sm_object kbl_timeout = SM_DECLARE_ENUM({
	.opt_name	= "kbl_timeout",
	.ui_name	= "Keyboard Backlight Timeout",
	.ui_helptext	= "Set the amount of time before the keyboard backlight turns off"
			  " when un-used",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.KLTE))",
	.default_value	= SEC_30,
	.values		= (struct sm_enum_value[]) {
			{ "30 seconds",		SEC_30	},
			{ "1 minute",		MIN_1	},
			{ "3 minutes",		MIN_3	},
			{ "5 minutes",		MIN_5	},
			{ "Never",		NEVER	},
			SM_ENUM_VALUE_END		},
});


/*
 * Function-Control Swap
 */
static const struct sm_object fn_ctrl_swap = SM_DECLARE_BOOL({
	.opt_name	= "fn_ctrl_swap",
	.ui_name	= "Fn Ctrl Reverse",
	.ui_helptext	= "Swap the functions of the [Fn] and [Ctrl] keys",
	.runtime_method	= CONFIG(BOARD_STARLABS_LABTOP_KBL) && !CONFIG(EC_STARLABS_MERLIN) ?
			  "\\_SB.PCI0.LPCB.EC.ECWR(x, RefOf(\\_SB.PCI0.LPCB.EC.KBFL))" :
			  "\\_SB.PCI0.LPCB.EC.ECWR(x, RefOf(\\_SB.PCI0.LPCB.EC.FCLA))",
	.default_value	= false,
});

/*
 * Maximum Battery Charge Level
 */
static const struct sm_object max_charge = SM_DECLARE_ENUM({
	.opt_name	= "max_charge",
	.ui_name	= "Maximum Charge Level",
	.ui_helptext	= "Set the maximum level the battery will charge to.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.BFCP))",
	.default_value	= CHARGE_100,
	.values		= (const struct sm_enum_value[]) {
			{ "100%",		CHARGE_100	},
			{ "80%",		CHARGE_80	},
			{ "60%",		CHARGE_60	},
			SM_ENUM_VALUE_END			},
});

/*
 * Power Reporting
 */
static const struct sm_object power_reporting = SM_DECLARE_ENUM({
	.opt_name	= "power_reporting",
	.ui_name	= "Power Reporting",
	.ui_helptext	= "Control battery discharge reporting while external power is"
			  " connected.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.PWRP))",
	.default_value	= POWER_REPORTING_TRUTHFUL,
	.values		= (const struct sm_enum_value[]) {
			{ "Truthful",	POWER_REPORTING_TRUTHFUL	},
			{ "Quiet",	POWER_REPORTING_QUIET		},
			SM_ENUM_VALUE_END				},
});

/*
 * Fan Mode
 */
static const struct sm_object fan_mode = SM_DECLARE_ENUM({
	.opt_name	= "fan_mode",
	.ui_name	= "Fan Mode",
	.ui_helptext	= "Adjust the fan curve to prioritize performance or noise levels.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.FANM))",
	.default_value	= FAN_NORMAL,
	.values		= (const struct sm_enum_value[]) {
			{ "Normal",		FAN_NORMAL	},
			{ "Aggressive",		FAN_AGGRESSIVE	},
			{ "Quiet",		FAN_QUIET	},
			{ "Disabled",		FAN_DISABLED	},
			SM_ENUM_VALUE_END			},
});

/*
 * Charging Speed
 */
static const struct sm_object charging_speed = SM_DECLARE_ENUM({
	.opt_name	= "charging_speed",
	.ui_name	= "Charging Speed",
	.ui_helptext	= "Set the maximum speed to charge the battery. Charging faster"
		  " will increase heat and battery wear.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.CHSP))",
	.default_value	= SPEED_1_0C,
	.values		= (const struct sm_enum_value[]) {
			{ "1.0C",		SPEED_1_0C	},
			{ "0.5C",		SPEED_0_5C	},
			{ "0.2C",		SPEED_0_2C	},
			SM_ENUM_VALUE_END			},
});

/*
 * Charging Policy
 */
static const struct sm_object charging_policy = SM_DECLARE_ENUM({
	.opt_name	= "charging_policy",
	.ui_name	= "Charging Priority",
	.ui_helptext	= "Choose whether battery charging or system performance gets"
		  " priority when external power is limited.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.CHPL))",
	.default_value	= CHARGING_POLICY_AUTO,
	.values		= (const struct sm_enum_value[]) {
			{ "Automatic",		CHARGING_POLICY_AUTO		},
			{ "Charging",		CHARGING_POLICY_CHARGING	},
			{ "Performance",	CHARGING_POLICY_PERFORMANCE	},
			SM_ENUM_VALUE_END					},
});

/*
 * Lid Switch
 */
static const struct sm_object lid_switch = SM_DECLARE_ENUM({
	.opt_name	= "lid_switch",
	.ui_name	= "Lid Switch",
	.ui_helptext	= "Configure what opening or closing the lid will do.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.LDSW))",
	.default_value	= SWITCH_NORMAL,
	.values		= (const struct sm_enum_value[]) {
			{ "Normal",		SWITCH_NORMAL		},
			{ "Sleep Only",		SWITCH_SLEEP_ONLY	},
			{ "Disabled",		SWITCH_DISABLED		},
			SM_ENUM_VALUE_END				},
});

const struct sm_enum_value led_brightness[] = {
	{ "Normal",	LED_NORMAL	},
	{ "Reduced",	LED_REDUCED	},
	{ "Off",	LED_OFF		},
	SM_ENUM_VALUE_END
};

/*
 * Power LED Brightness
 */
static const struct sm_object power_led = SM_DECLARE_ENUM({
	.opt_name	= "power_led",
	.ui_name	= "Power LED Brightness",
	.ui_helptext	= "Control the maximum brightness of the power LED",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.PWLD))",
	.default_value	= LED_NORMAL,
	.values		= led_brightness,
});

/*
 * Charge LED Brightness
 */
static const struct sm_object charge_led = SM_DECLARE_ENUM({
	.opt_name	= "charge_led",
	.ui_name	= "Charge LED Brightness",
	.ui_helptext	= "Control the maximum brightness of the charge LED",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.CHLD))",
	.default_value	= LED_NORMAL,
	.values		= led_brightness,
});

#if CONFIG(STARLABS_AUTOMATIC_START)
/*
 * Automatic power-on policy
 */
static const struct sm_object automatic_start = SM_DECLARE_ENUM({
	.opt_name	= "automatic_start",
	.ui_name	= "Automatic Start",
	.ui_helptext	= "Choose when the system starts without pressing the power button.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ASTW(0, x)",
	.default_value	= AUTOMATIC_START_DEFAULT,
	.values		= (const struct sm_enum_value[]) {
			{ "On AC Connect",	AUTOMATIC_START_ALWAYS		},
			{ "After Power Loss",	AUTOMATIC_START_AFTER_FAILURE	},
			{ "Never",		AUTOMATIC_START_NEVER		},
			SM_ENUM_VALUE_END
	},
});
#elif CONFIG(EC_STARLABS_ADAPTER_AUTO_POWER_ON)
/*
 * Power on when adapter is connected
 */
static const struct sm_object power_on_ac = SM_DECLARE_BOOL({
	.opt_name	= "power_on_ac",
	.ui_name	= "Power On AC Connect",
	.ui_helptext	= "Power on automatically when a charger is connected.",
	.runtime_method	= "\\_SB.PCI0.LPCB.EC.ECWR(x, "
			  "RefOf(\\_SB.PCI0.LPCB.EC.PWAC))",
	.default_value	= ADAPTER_AUTO_POWER_ON_DEFAULT,
});
#endif
