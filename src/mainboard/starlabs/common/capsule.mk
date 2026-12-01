# SPDX-License-Identifier: GPL-2.0-only

# Follow the selected layout when a full .config retains the old board default.
starlabs-fmd-dir := src/mainboard/$(call strip_quotes,$(CONFIG_MAINBOARD_DIR))
starlabs-fmd-dir := $(starlabs-fmd-dir)/variants/$(call strip_quotes,$(CONFIG_VARIANT_DIR))
starlabs-board-fmd := $(starlabs-fmd-dir)/board.fmd
starlabs-vboot-fmd := $(starlabs-fmd-dir)/vboot.fmd

ifeq ($(CONFIG_VBOOT),y)
ifeq ($(abspath $(call strip_quotes,$(CONFIG_FMDFILE))),$(abspath $(starlabs-board-fmd)))
CONFIG_FMDFILE := $(starlabs-vboot-fmd)
endif
else ifeq ($(abspath $(call strip_quotes,$(CONFIG_FMDFILE))),$(abspath $(starlabs-vboot-fmd)))
CONFIG_FMDFILE := $(starlabs-board-fmd)
endif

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

starlabs-rw-a-regions := $(call strip_quotes,$(CONFIG_STARLABS_VBOOT_CAPSULE_REGIONS_RW_A))
starlabs-ordinary-regions := $(call strip_quotes,$(CONFIG_STARLABS_CAPSULE_REGIONS_NO_VBOOT))

starlabs-rw-ab-regions := $(call strip_quotes,$(CONFIG_STARLABS_VBOOT_CAPSULE_REGIONS_RW_AB))

ifneq ($(filter y,$(CONFIG_PAYLOAD_EDK2) $(CONFIG_PAYLOAD_EDIIE)),)
ifeq ($(CONFIG_PAYLOAD_EDIIE)$(CONFIG_VBOOT_SLOTS_RW_AB),yy)
ifeq ($(EFI_CAPSULE_REGIONS),$(starlabs-rw-a-regions))
EFI_CAPSULE_REGIONS := $(starlabs-rw-ab-regions)
else ifeq ($(EFI_CAPSULE_REGIONS),$(starlabs-ordinary-regions))
EFI_CAPSULE_REGIONS := $(starlabs-rw-ab-regions)
else ifeq ($(EFI_CAPSULE_REGIONS),COREBOOT)
EFI_CAPSULE_REGIONS := $(starlabs-rw-ab-regions)
else ifeq ($(EFI_CAPSULE_REGIONS),COREBOOT EC)
EFI_CAPSULE_REGIONS := $(starlabs-rw-ab-regions)
endif
else ifeq ($(CONFIG_VBOOT),y)
# Both ordinary defaults can be carried over from a saved configuration.
ifeq ($(EFI_CAPSULE_REGIONS),COREBOOT)
EFI_CAPSULE_REGIONS := $(starlabs-rw-a-regions)
else ifeq ($(EFI_CAPSULE_REGIONS),COREBOOT EC)
EFI_CAPSULE_REGIONS := $(starlabs-rw-a-regions)
else ifeq ($(EFI_CAPSULE_REGIONS),$(starlabs-rw-ab-regions))
EFI_CAPSULE_REGIONS := $(starlabs-rw-a-regions)
endif
else ifeq ($(EFI_CAPSULE_REGIONS),$(starlabs-rw-a-regions))
EFI_CAPSULE_REGIONS := $(starlabs-ordinary-regions)
else ifeq ($(EFI_CAPSULE_REGIONS),$(starlabs-rw-ab-regions))
EFI_CAPSULE_REGIONS := $(starlabs-ordinary-regions)
else ifeq ($(CONFIG_STARLABS_VBOOT_RELEASE_POLICY):$(EFI_CAPSULE_REGIONS),y:COREBOOT)
# Resolve saved ordinary defaults against the current EC selection.
EFI_CAPSULE_REGIONS := $(starlabs-ordinary-regions)
else ifeq ($(CONFIG_STARLABS_VBOOT_RELEASE_POLICY):$(EFI_CAPSULE_REGIONS),y:COREBOOT EC)
EFI_CAPSULE_REGIONS := $(starlabs-ordinary-regions)
endif
endif
