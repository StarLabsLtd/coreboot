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

starlabs-rw-a-regions := $(call strip_quotes,$(CONFIG_STARLABS_VBOOT_CAPSULE_REGIONS_RW_A))
starlabs-ordinary-regions := $(call strip_quotes,$(CONFIG_STARLABS_CAPSULE_REGIONS_NO_VBOOT))

ifneq ($(filter y,$(CONFIG_PAYLOAD_EDK2) $(CONFIG_PAYLOAD_EDIIE)),)
ifeq ($(CONFIG_VBOOT),y)
# Both ordinary defaults can be carried over from a saved configuration.
ifeq ($(EFI_CAPSULE_REGIONS),COREBOOT)
EFI_CAPSULE_REGIONS := $(starlabs-rw-a-regions)
else ifeq ($(EFI_CAPSULE_REGIONS),COREBOOT EC)
EFI_CAPSULE_REGIONS := $(starlabs-rw-a-regions)
endif
else ifeq ($(EFI_CAPSULE_REGIONS),$(starlabs-rw-a-regions))
EFI_CAPSULE_REGIONS := $(starlabs-ordinary-regions)
else ifeq ($(CONFIG_STARLABS_VBOOT_RELEASE_POLICY):$(EFI_CAPSULE_REGIONS),y:COREBOOT)
# Resolve saved ordinary defaults against the current EC selection.
EFI_CAPSULE_REGIONS := $(starlabs-ordinary-regions)
else ifeq ($(CONFIG_STARLABS_VBOOT_RELEASE_POLICY):$(EFI_CAPSULE_REGIONS),y:COREBOOT EC)
EFI_CAPSULE_REGIONS := $(starlabs-ordinary-regions)
endif
endif
