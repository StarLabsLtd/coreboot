## SPDX-License-Identifier: GPL-2.0-only

subdirs-y += variants/$(VARIANT_DIR)

bootblock-y += bootblock.c

romstage-y += romstage.c
romstage-y += port_descriptors.c

ramstage-$(CONFIG_ADD_APCB_SOURCES) += apcb.c
# PSP directory parser for apcb.c
ramstage-$(CONFIG_ADD_APCB_SOURCES) += $(top)/src/vendorcode/amd/psp/psp_fw_parser.c
ramstage-$(CONFIG_ADD_APCB_SOURCES) += $(top)/src/vendorcode/amd/psp/psp_fw_bhd.c
ramstage-$(CONFIG_ADD_APCB_SOURCES) += $(top)/src/vendorcode/amd/psp/psp_fw_psp.c
ramstage-$(CONFIG_ADD_APCB_SOURCES) += $(top)/src/vendorcode/amd/psp/psp_fw_efs.c
ramstage-$(CONFIG_ADD_APCB_SOURCES) += $(top)/src/vendorcode/amd/psp/psp_fw_cmb.c
ramstage-$(CONFIG_ADD_APCB_SOURCES) += $(top)/src/vendorcode/amd/psp/psp_fw_ish.c
ramstage-$(CONFIG_ADD_APCB_SOURCES) += $(top)/src/vendorcode/amd/psp/psp_fw_util.c
ramstage-$(CONFIG_DRIVERS_OPTION_CFR) += cfr.c
ramstage-$(CONFIG_SYSTEM_TYPE_LAPTOP) += hda.c
ramstage-y += mainboard.c
ramstage-y += port_descriptors.c

ifeq ($(CONFIG_ADD_APCB_SOURCES),y)
APCB_SOURCES = $(call strip_quotes, $(CONFIG_APCB_SOURCES_PATH))/APCB_CZN_D4_Updatable.bin
APCB_SOURCES_68 = $(call strip_quotes,$(CONFIG_APCB_SOURCES_PATH))/APCB_CZN_D4_Updatable_68.bin
APCB_SOURCES_RECOVERY = $(call strip_quotes,$(CONFIG_APCB_SOURCES_PATH))/APCB_CZN_D4_DefaultRecovery.bin
ifeq ($(CONFIG_SOC_AMD_CEZANNE_ROM_ARMOR2),y)
# apcb.c saves the memory SPDs in the APCB.
OPT_PSP_APCB_WRITABLE = --apcb-writable
endif
endif
