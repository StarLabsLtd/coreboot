/* SPDX-License-Identifier: GPL-2.0-only */

#include <boot/coreboot_tables.h>
#include <drivers/option/cfr_frontend.h>
#include <ec/starlabs/merlin/cfr.h>
#if CONFIG(SOC_INTEL_COMMON_BLOCK_ASPM)
#include <intelblocks/aspm.h>
#endif
#include <intelblocks/cfr.h>
#include <common/cfr.h>

void cfr_card_reader_update(struct sm_object *new_obj)
{
	/* The card reader shares a hub with the right USB 2.0 port */
	if (CONFIG(BOARD_STARLABS_STARBOOK_TGL) || CONFIG(BOARD_STARLABS_STARBOOK_ADL) ||
	    CONFIG(BOARD_STARLABS_STARBOOK_ADL_N) || CONFIG(BOARD_STARLABS_STARBOOK_RPL) ||
	    CONFIG(BOARD_STARLABS_STARBOOK_MTL))
		new_obj->sm_bool.ui_helptext =
			"Enable or disable the built-in card reader and the right USB 2.0 port";
}

#if CONFIG(SOC_INTEL_COMMON_BLOCK_ASPM)
#if !CONFIG(BOARD_STARLABS_STARBOOK_RPL_U)
static const struct pcie_pm_option_names pciexp_wifi_names = {
	.clk_pm = "pciexp_wifi_clk_pm",
	.aspm = "pciexp_wifi_aspm",
	.l1ss = "pciexp_wifi_l1ss",
	.speed = "pciexp_speed",
};
#endif

static const struct pcie_pm_option_names pciexp_ssd_names = {
	.clk_pm = "pciexp_ssd_clk_pm",
	.aspm = "pciexp_ssd_aspm",
	.l1ss = "pciexp_ssd_l1ss",
	.speed = "pciexp_speed",
};

void mainboard_get_pcie_pm_options(const struct pcie_rp_config *rp_cfg,
				   unsigned int index,
				   bool is_cpu_rp,
				   struct pcie_pm_option_names *names)
{
	(void)rp_cfg;

	if (!names)
		return;

#if CONFIG(BOARD_STARLABS_STARBOOK_RPL) || CONFIG(BOARD_STARLABS_STARBOOK_RPL_U)
	if (is_cpu_rp) {
		if (index == CPU_RP(1))
			*names = pciexp_ssd_names;
		return;
	}
#else
	if (is_cpu_rp)
		return;
#endif

#if CONFIG(BOARD_STARLABS_STARBOOK_ADL)
	switch (index) {
	case PCH_RP(5):
		*names = pciexp_wifi_names;
		return;
	case PCH_RP(9):
		*names = pciexp_ssd_names;
		return;
	}
#elif CONFIG(BOARD_STARLABS_STARBOOK_ADL_N)
	switch (index) {
	case PCH_RP(7):
		*names = pciexp_wifi_names;
		return;
	case PCH_RP(9):
		*names = pciexp_ssd_names;
		return;
	}
#elif CONFIG(BOARD_STARLABS_STARBOOK_MTL)
	switch (index) {
	case PCH_RP(9):
		*names = pciexp_wifi_names;
		return;
	case PCH_RP(10):
		*names = pciexp_ssd_names;
		return;
	}
#elif CONFIG(BOARD_STARLABS_STARBOOK_RPL)
	if (index == PCH_RP(5))
		*names = pciexp_wifi_names;
#endif
}
#endif

static struct sm_obj_form audio_video_group = {
	.ui_name = "Audio/Video",
	.obj_list = (const struct sm_object *[]) {
		&microphone,
		#if !CONFIG(BOARD_STARLABS_STARBOOK_RPL_U) && \
		    !CONFIG(BOARD_STARLABS_STARBOOK_ADL_N) && \
		    !CONFIG(BOARD_STARLABS_STARBOOK_MTL)
		&hda_subsystem_id,
		#endif
		&webcam,
		NULL
	},
};

static struct sm_obj_form power_group = {
	.ui_name = "Power",
	.obj_list = (const struct sm_object *[]) {
		#if CONFIG(EC_STARLABS_CHARGING_SPEED)
		&charging_speed,
		#endif
		#if CONFIG(EC_STARLABS_CHARGING_POLICY)
		&charging_policy,
		#endif
		#if CONFIG(EC_STARLABS_MAX_CHARGE)
		&max_charge,
		#endif
		#if CONFIG(EC_STARLABS_POWER_REPORTING)
		&power_reporting,
		#endif
		#if CONFIG(STARLABS_AUTOMATIC_START)
		&automatic_start,
		#else
		&power_on_after_fail_bool,
		#if CONFIG(EC_STARLABS_ADAPTER_AUTO_POWER_ON)
		&power_on_ac,
		#endif
		#endif
		NULL
	},
};

#if !CONFIG(BOARD_STARLABS_STARBOOK_RPL_U)
static struct sm_obj_form io_expansion_group = {
	.ui_name = "I/O / Expansion",
	.obj_list = (const struct sm_object *[]) {
		&card_reader,
		NULL
	},
};
#endif

static struct sm_obj_form keyboard_group = {
	.ui_name = "Keyboard",
	.obj_list = (const struct sm_object *[]) {
		&fn_ctrl_swap,
		&kbl_timeout,
		NULL
	},
};

#if CONFIG(STARLABS_TOUCHPAD)
static struct sm_obj_form trackpad_group = {
	.ui_name = "Trackpad",
	.obj_list = (const struct sm_object *[]) {
		&touchpad_haptics,
		&touchpad_force_press,
		&touchpad_force_release,
#if CONFIG(STARLABS_TOUCHPAD_PIXART)
		&touchpad_report_rate,
#endif
		NULL
	},
};
#endif

#if CONFIG(EC_STARLABS_POWER_LED) || CONFIG(EC_STARLABS_CHARGE_LED)
static struct sm_obj_form leds_group = {
	.ui_name = "LEDs",
	.obj_list = (const struct sm_object *[]) {
		#if CONFIG(EC_STARLABS_CHARGE_LED)
		&charge_led,
		#endif
		#if CONFIG(EC_STARLABS_POWER_LED)
		&power_led,
		#endif
		NULL
	},
};
#endif

static struct sm_obj_form pcie_power_management_group = {
	.ui_name = "PCIe Power Management",
	.obj_list = (const struct sm_object *[]) {
		#if CONFIG(SOC_INTEL_COMMON_BLOCK_ASPM)
		#if CONFIG(BOARD_STARLABS_STARBOOK_RPL_U)
		&pciexp_ssd_clk_pm,
		&pciexp_ssd_aspm,
		&pciexp_ssd_l1ss,
		#elif CONFIG(BOARD_STARLABS_STARBOOK_ADL) || CONFIG(BOARD_STARLABS_STARBOOK_ADL_N) || \
		      CONFIG(BOARD_STARLABS_STARBOOK_MTL) || CONFIG(BOARD_STARLABS_STARBOOK_RPL)
		&pciexp_wifi_clk_pm,
		&pciexp_wifi_aspm,
		&pciexp_wifi_l1ss,
		&pciexp_ssd_clk_pm,
		&pciexp_ssd_aspm,
		&pciexp_ssd_l1ss,
		#else
		&pciexp_aspm,
		&pciexp_clk_pm,
		&pciexp_l1ss,
		#endif
		#endif
		NULL
	},
};

static struct sm_obj_form performance_group = {
	.ui_name = "Performance",
	.obj_list = (const struct sm_object *[]) {
		&fan_mode,
		#if CONFIG(BOARD_HAS_GNA)
		&gna,
		#endif
		#if CONFIG(BOARD_SUPPORTS_HT)
		&hyper_threading,
		#endif
		#if CONFIG(BOARD_STARLABS_STARBOOK_RPL_U)
		&memory_speed,
		#endif
		&power_profile,
		&pl1_override,
		&pl2_override,
		#if CONFIG(STARLABS_LEGACY_PL4)
		&pl4_override,
		#endif
		&tcc_temp,
		#if CONFIG(SOC_INTEL_METEORLAKE)
		&vpu,
		#endif
		NULL
	},
};

static struct sm_obj_form security_group = {
	.ui_name = "Security",
	.obj_list = (const struct sm_object *[]) {
		&bios_lock,
		#if CONFIG(BOARD_HAS_FPR)
		&fingerprint_reader,
		#endif
		&intel_tme,
		&me_state,
		&me_state_counter,
		#if CONFIG(SOC_INTEL_TIGERLAKE) || CONFIG(SOC_INTEL_ALDERLAKE) || \
		    CONFIG(SOC_INTEL_RAPTORLAKE) || CONFIG(SOC_INTEL_METEORLAKE)
		&ibecc,
		#endif
		NULL
	},
};

static struct sm_obj_form suspend_lid_group = {
	.ui_name = "Suspend & Lid",
	.obj_list = (const struct sm_object *[]) {
		#if CONFIG(EC_STARLABS_LID_SWITCH)
		&lid_switch,
		#endif
		&s0ix_enable,
		NULL
	},
};

static struct sm_obj_form wireless_group = {
	.ui_name = "Wireless",
	.obj_list = (const struct sm_object *[]) {
		&bluetooth,
		&wifi,
		NULL
	},
};

static struct sm_obj_form *sm_root[] = {
	&audio_video_group,
#if !CONFIG(BOARD_STARLABS_STARBOOK_RPL_U)
	&io_expansion_group,
#endif
	&keyboard_group,
#if CONFIG(STARLABS_TOUCHPAD)
	&trackpad_group,
#endif
#if CONFIG(EC_STARLABS_POWER_LED) || CONFIG(EC_STARLABS_CHARGE_LED)
	&leds_group,
#endif
	&pcie_power_management_group,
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
