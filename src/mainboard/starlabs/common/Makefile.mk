# SPDX-License-Identifier: GPL-2.0-only

ifeq ($(CONFIG_STARLABS_VBOOT_RELEASE_POLICY),y)
ifeq ($(CONFIG_VBOOT),y)
starlabs-vboot-localversion := $(call strip_quotes,$(CONFIG_LOCALVERSION))
starlabs-vboot-release-major := $(shell printf '%s\n' '$(starlabs-vboot-localversion)' | \
	sed -n 's/^[^0-9]*\([0-9][0-9]*\)[.]\([0-9][0-9]*\).*/\1/p')
starlabs-vboot-release-minor := $(shell printf '%s\n' '$(starlabs-vboot-localversion)' | \
	sed -n 's/^[^0-9]*\([0-9][0-9]*\)[.]\([0-9][0-9]*\).*/\2/p')
starlabs-vboot-release-version := $(shell \
	major='$(starlabs-vboot-release-major)'; minor='$(starlabs-vboot-release-minor)'; \
	if test -n "$$major" && test "$$major" -le 255 && test "$$minor" -le 255; then \
		expr "$$major" \* 256 + "$$minor"; \
	fi)
ifeq ($(starlabs-vboot-release-version),)
$(error Star Labs VBOOT requires a major.minor CONFIG_LOCALVERSION with each component <= 255)
endif
ifeq ($(CONFIG_DRIVERS_EFI_FW_INFO),y)
ifneq ($(call _toint,$(CONFIG_DRIVERS_EFI_MAIN_FW_VERSION)),0)
$(error Star Labs VBOOT derives the EFI version from CONFIG_LOCALVERSION; explicit override forbidden)
endif
ifneq ($(call _toint,$(CONFIG_DRIVERS_EFI_MAIN_FW_LSV)),0)
$(error Star Labs VBOOT derives the EFI LSV from CONFIG_LOCALVERSION; explicit override forbidden)
endif
endif
ifneq ($(words $(filter y,$(CONFIG_BOOTMEDIA_LOCK_CONTROLLER) \
	$(CONFIG_BOOTMEDIA_LOCK_WPRO_VBOOT_RO) \
	$(CONFIG_BOOTMEDIA_LOCK_FAILURE_FATAL) \
	$(CONFIG_SOC_INTEL_COMMON_BLOCK_FAST_SPI))),4)
$(error Star Labs VBOOT requires fail-closed Intel controller WP_RO locking)
endif
ifeq ($(CONFIG_VBOOT_CLEAR_RECOVERY_IN_RAMSTAGE),y)
$(error Star Labs VBOOT requires recovery clearing after boot-media lockdown)
endif
ifneq ($(CONFIG_VBOOT_CLEAR_RECOVERY_AFTER_BOOTMEDIA_LOCKDOWN),y)
$(error Star Labs VBOOT requires post-lockdown recovery clearing)
endif
ifeq ($(CONFIG_PAYLOAD_EDIIE),y)
ifeq ($(CONFIG_CACHE_MRC_SETTINGS)/$(CONFIG_MRC_SAVE_HASH_IN_TPM),y/)
$(error Star Labs verified edIIe requires TPM verification of cached memory training data)
endif
ifneq ($(CONFIG_TPM_HASH_SHA256),y)
$(error Star Labs verified edIIe requires the TPM SHA-256 bank)
endif
endif
ifeq ($(CONFIG_PAYLOAD_EDIIE)$(CONFIG_VBOOT_SLOTS_RW_AB),yy)
ifneq ($(CONFIG_VBOOT_CBFS_INTEGRATION)/$(CONFIG_VBOOT_PRESERVE_FALLBACK_ROLLBACK_FLOOR),/y)
$(error Star Labs edIIe A/B requires full-body verification and a preserved fallback rollback floor)
endif
ifneq ($(CONFIG_ASS)$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),yy)
$(error Star Labs edIIe A/B requires the native ASS capsule owner)
endif
ifneq ($(CONFIG_EDIIE_SECURE_BOOT)$(CONFIG_EDIIE_CAPSULE),yy)
$(error Star Labs edIIe A/B requires Secure Boot and capsule support)
endif
ifeq ($(CONFIG_DRIVERS_EFI_CAPSULE_EMBED_FMP_DXE),y)
$(error Star Labs edIIe A/B requires the installed FMP provider)
endif
starlabs-ab-regions := $(EFI_CAPSULE_REGIONS)
starlabs-ab-slots := FW_MAIN_A RW_FWID_A VBLOCK_A FW_MAIN_B RW_FWID_B VBLOCK_B
ifneq ($(starlabs-ab-regions),$(starlabs-ab-slots) EC)
ifneq ($(starlabs-ab-regions),$(starlabs-ab-slots))
ifneq ($(starlabs-ab-regions),EC)
$(error Star Labs edIIe A/B requires both RW slot tuples, EC, or both)
endif
endif
endif
else
ifneq ($(CONFIG_VBOOT_MARK_BOOT_SUCCESSFUL_AFTER_BOOTMEDIA_LOCKDOWN),y)
$(error Star Labs VBOOT requires post-lockdown boot acknowledgement)
endif
endif
ifeq ($(CONFIG_CONSOLE_SPI_FLASH),y)
$(error Star Labs VBOOT requires SMM BIOS write protection and cannot use the SPI flash console)
endif
ifneq ($(CONFIG_BOOTMEDIA_SMM_BWP),y)
$(error Star Labs VBOOT requires SMM BIOS write protection)
endif
ifeq ($(CONFIG_BOOTMEDIA_SMM_BWP_RUNTIME_OPTION),y)
$(error Star Labs VBOOT must not expose the BIOS lock runtime option)
endif
ifeq ($(CONFIG_VBOOT_MOCK_SECDATA),y)
$(error Refusing a Star Labs VBOOT image with mocked anti-rollback state)
endif
ifneq ($(words $(filter y,$(CONFIG_TPM) $(CONFIG_TPM2) $(CONFIG_TPM_MEASURED_BOOT) \
	$(CONFIG_VBOOT_VBNV_FLASH) $(CONFIG_VBOOT_VBNV_FLASH_PRIMARY))),5)
$(error Star Labs VBOOT requires TPM-backed anti-rollback state)
endif
ifneq ($(filter y,$(CONFIG_GBB_FLAG_DISABLE_FW_ROLLBACK_CHECK) \
	$(CONFIG_GBB_FLAG_FORCE_DEV_SWITCH_ON) $(CONFIG_GBB_FLAG_FORCE_DEV_BOOT_USB) \
	$(CONFIG_GBB_FLAG_FORCE_DEV_BOOT_ALTFW) $(CONFIG_GBB_FLAG_DEFAULT_DEV_BOOT_ALTFW)),)
$(error Refusing a Star Labs VBOOT image with rollback or developer boot enabled)
endif
ifeq ($(CONFIG_PAYLOAD_EDK2),y)
starlabs-vboot-edk2-revision := $(call strip_quotes,$(CONFIG_EDK2_TAG_OR_REV))
ifneq ($(shell printf '%s' '$(starlabs-vboot-edk2-revision)' | grep -Eq '^[0-9a-fA-F]{40}$$' && echo y),y)
$(error Star Labs VBOOT requires a pinned EDK2 revision)
endif
endif
ifeq ($(strip $(STARLABS_VBOOT_KEY_DIR)),)
$(error STARLABS_VBOOT_KEY_DIR must name the externally provisioned vboot key directory)
endif
starlabs-vboot-provisioned-key-files := $(addprefix $(STARLABS_VBOOT_KEY_DIR)/, \
	root_key.vbpubk recovery_key.vbpubk firmware_data_key.vbprivk \
	firmware.keyblock kernel_subkey.vbpubk)
starlabs-vboot-key-files := \
	$(call strip_quotes,$(CONFIG_VBOOT_ROOT_KEY)) \
	$(call strip_quotes,$(CONFIG_VBOOT_RECOVERY_KEY)) \
	$(call strip_quotes,$(CONFIG_VBOOT_FIRMWARE_PRIVKEY)) \
	$(call strip_quotes,$(CONFIG_VBOOT_KEYBLOCK)) \
	$(call strip_quotes,$(CONFIG_VBOOT_KERNEL_KEY))
ifneq ($(starlabs-vboot-key-files),$(starlabs-vboot-provisioned-key-files))
$(error Configured vboot key inputs must match STARLABS_VBOOT_KEY_DIR)
endif
starlabs-vboot-missing-key-files := \
	$(filter-out $(wildcard $(starlabs-vboot-key-files)),$(starlabs-vboot-key-files))
ifneq ($(strip $(starlabs-vboot-missing-key-files)),)
$(error Missing vboot key inputs: $(starlabs-vboot-missing-key-files))
endif
starlabs-vboot-development-key-detected := $(shell \
	for candidate in $(starlabs-vboot-key-files); do \
		if find "$(VBOOT_SOURCE)/tests" -type f -path '*/devkeys*/*' \
			-exec cmp -s "$$candidate" {} \; -print -quit | grep -q .; then \
			printf 1; exit; \
		fi; \
	done)
ifneq ($(starlabs-vboot-development-key-detected),)
ifneq ($(STARLABS_VBOOT_ALLOW_TEST_KEYS),1)
$(error Refusing in-tree vboot test keys; set STARLABS_VBOOT_ALLOW_TEST_KEYS=1 only for development builds)
endif
endif
endif
endif

CPPFLAGS_common += -I$(src)/mainboard/$(MAINBOARDDIR)/include

bootblock-$(CONFIG_BOARD_STARLABS_ADL_SERIES) += bootblock.c
bootblock-$(CONFIG_BOARD_STARLABS_STARFIGHTER_SERIES) += bootblock.c

ifneq ($(filter y,$(CONFIG_BOARD_STARLABS_LITE_SERIES) \
		$(CONFIG_BOARD_STARLABS_STARBOOK_SERIES) \
		$(CONFIG_STARLABS_VBOOT_RELEASE_POLICY)),)
verstage-$(CONFIG_VBOOT) += vboot.c
romstage-$(CONFIG_VBOOT) += vboot.c
endif

ramstage-$(CONFIG_BOARD_STARLABS_STARBOOK_SERIES) += mainboard.c
ramstage-$(CONFIG_BOARD_STARLABS_STARFIGHTER_SERIES) += mainboard.c
ramstage-$(CONFIG_VENDOR_STARLABS) += fadt.c
ramstage-$(CONFIG_DRIVERS_OPTION_CFR) += cfr_policy.c

ifneq ($(filter y,$(CONFIG_BOARD_STARLABS_LITE_SERIES) \
		$(CONFIG_BOARD_STARLABS_LABTOP_KBL) $(CONFIG_BOARD_STARLABS_LABTOP_CML)),)
ramstage-$(CONFIG_MAINBOARD_USE_LIBGFXINIT) += gma-mainboard.ads
endif

subdirs-$(CONFIG_VENDOR_STARLABS) += cfr
subdirs-$(CONFIG_VENDOR_STARLABS) += hda
subdirs-$(CONFIG_STARLABS_TOUCHPAD) += touchpad
subdirs-$(CONFIG_VENDOR_STARLABS) += powercap
subdirs-$(CONFIG_VENDOR_STARLABS) += fsp_params
subdirs-$(CONFIG_VENDOR_STARLABS) += pin_mux
subdirs-$(CONFIG_VENDOR_STARLABS) += smbios

CPPFLAGS_common += -I$(src)/mainboard/starlabs/common/include

verstage-$(CONFIG_DAVE_MODE) += dave_vboot.c
ramstage-$(CONFIG_DAVE_MODE) += dave_payload.c

ramstage-$(CONFIG_STARLABS_ACPI_EFI_OPTION_SMI) += gnvs.c
smm-$(CONFIG_STARLABS_ACPI_EFI_OPTION_SMI) += smihandler.c
smm-y += smi_apmc.c
