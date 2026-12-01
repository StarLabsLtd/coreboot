# SPDX-License-Identifier: GPL-2.0-only

ifndef efi-capsule-mk-included
efi-capsule-mk-included := y
efi-capsule-makefiles := $(top)/src/drivers/efi/capsule.mk

EFI_MAIN_FW_GUID := $(call strip_quotes,$(CONFIG_DRIVERS_EFI_MAIN_FW_GUID))
EFI_CAPSULE_REGIONS := $(strip $(call strip_quotes,$(CONFIG_DRIVERS_EFI_CAPSULE_REGIONS)))

ifneq ($(filter y,$(CONFIG_STARLABS_VBOOT_RELEASE_POLICY) $(CONFIG_BOARD_STARLABS_STARBOOK_MTL)),)
efi-capsule-makefiles += $(top)/src/mainboard/starlabs/common/capsule.mk
include $(top)/src/mainboard/starlabs/common/capsule.mk
endif

endif
