# SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_DRIVERS_EFI_FW_INFO),y)
starlabs-guid-lower = $(subst A,a,$(subst B,b,$(subst C,c, \
	$(subst D,d,$(subst E,e,$(subst F,f,$(1)))))))
starlabs-saved-guid := $(strip $(call starlabs-guid-lower,$(EFI_MAIN_FW_GUID)))
starlabs-vboot-guid := $(call strip_quotes,$(CONFIG_STARLABS_VBOOT_FW_GUID))
starlabs-ordinary-guid := $(call strip_quotes,$(CONFIG_STARLABS_FW_GUID_NO_VBOOT))

ifeq ($(CONFIG_VBOOT),y)
starlabs-active-guid := $(starlabs-vboot-guid)
else
starlabs-active-guid := $(starlabs-ordinary-guid)
endif

# A saved configuration can carry either of this board's layout GUIDs or
# coreboot's old generic default. The installed generic GUID is ambiguous:
# migrate such systems by verifying the board and flashing its ROM directly.
ifeq ($(filter 00112233-4455-6677-8899-aabbccddeeff $(starlabs-ordinary-guid) $(starlabs-vboot-guid),$(starlabs-saved-guid)),)
$(error EFI firmware GUID $(starlabs-saved-guid) is not assigned to $(CONFIG_MAINBOARD_PART_NUMBER); use $(starlabs-active-guid))
endif
override EFI_MAIN_FW_GUID := $(starlabs-active-guid)
endif
