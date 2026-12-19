## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_ASS),y)
bootblock-y += banks.c
romstage-y += banks.c

# Ramstage prepares the store.
ramstage-y += banks.c
ramstage-y += handoff.c
ramstage-y += names.c
ramstage-y += store.c
ramstage-y += store_prepare.c
ramstage-$(CONFIG_ASS_CONVERT_EDK2_VS) += convert.c

# SMM serves it.
smm-y += banks.c
smm-y += keys.c
smm-y += names.c
smm-y += owner.c
smm-y += policy.c
smm-y += signature.c
smm-y += smi.c
smm-y += store.c
smm-y += variables.c
ifneq ($(CONFIG_SOC_INTEL_COMMON_BLOCK_SMM),y)
smm-y += plain_flash.c
endif
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule.c
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule_platform.c
endif
