/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/coreboot_tables.h>
#include <drivers/option/cfr_frontend.h>
#include <ec/starlabs/merlin/cfr.h>
#include <intelblocks/cfr.h>
#include <variants.h>
#include <common/cfr.h>

static struct sm_obj_form audio_video_group = {
	.ui_name = "Audio/Video",
	.obj_list = (const struct sm_object *[]) {
	#if !CONFIG(BOARD_STARLABS_LITE_ADL)
		&hda_subsystem_id,
	#endif
		&webcam,
		NULL
	},
};

static struct sm_obj_form power_group = {
	.ui_name = "Power",
	.obj_list = (const struct sm_object *[]) {
		&power_on_after_fail_bool,
		NULL
	},
};

static struct sm_obj_form io_expansion_group = {
	.ui_name = "I/O / Expansion",
	.obj_list = (const struct sm_object *[]) {
		&card_reader,
		NULL
	},
};

static struct sm_obj_form keyboard_group = {
	.ui_name = "Keyboard",
	.obj_list = (const struct sm_object *[]) {
		&fn_ctrl_swap,
		&kbl_timeout,
		NULL
	},
};

static struct sm_obj_form security_group = {
	.ui_name = "Security",
	.obj_list = (const struct sm_object *[]) {
#if CONFIG(BOOTMEDIA_SMM_BWP_RUNTIME_OPTION)
		&bios_lock,
#endif
		NULL
	},
};

static struct sm_obj_form performance_group = {
	.ui_name = "Performance",
	.obj_list = (const struct sm_object *[]) {
		&power_profile,
		&pl1_override,
		&pl2_override,
		&tcc_temp,
		NULL
	},
};

static const struct sm_object lite_s0ix_enable = SM_DECLARE_BOOL({
	.flags		= CFR_OPTFLAG_RUNTIME,
	.opt_name	= "s0ix_enable",
	.ui_name	= "Modern Standby (S0ix)",
	.ui_helptext	= "Enabled: Use S0ix for device sleep.\n"
			  "Disabled: Use ACPI S3 for device sleep.\n"
			  "Requires Intel ME to be enabled.",
	.default_value	= false,
});

static struct sm_obj_form suspend_lid_group = {
	.ui_name = "Suspend & Lid",
	.obj_list = (const struct sm_object *[]) {
		&lite_s0ix_enable,
		NULL
	},
};

static const struct sm_object lite_wireless = SM_DECLARE_BOOL({
	.flags		= CFR_OPTFLAG_LOCK_AT_BOOT,
	.opt_name	= "wifi",
	.ui_name	= "Wi-Fi and Bluetooth",
	.ui_helptext	= "Enable or disable Wi-Fi and Bluetooth together",
	.default_value	= true,
});

static struct sm_obj_form wireless_group = {
	.ui_name = "Wireless",
	.obj_list = (const struct sm_object *[]) {
		&lite_wireless,
		NULL
	},
};

static struct sm_obj_form *sm_root[] = {
	&audio_video_group,
	&io_expansion_group,
	&keyboard_group,
	&performance_group,
	&power_group,
	&security_group,
	&suspend_lid_group,
	&wireless_group,
	NULL
};

void mb_cfr_setup_menu(struct lb_cfr *cfr_root)
{
	starlabs_cfr_register_overrides();
	cfr_write_setup_menu(cfr_root, sm_root);
}
