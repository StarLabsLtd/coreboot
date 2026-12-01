## SPDX-License-Identifier: GPL-2.0-only

ifeq ($(wildcard payloads/external/ediie/ediie/Kconfig),)
$(error Prepare edIIe before configuring coreboot)
endif
ifneq ($(CONFIG_ASS),y)
$(error edIIe requires ASS)
endif
ifneq ($(CONFIG_LINEAR_FRAMEBUFFER),y)
$(error edIIe requires a linear framebuffer)
endif
ifeq ($(CONFIG_VBOOT),y)
ifneq ($(CONFIG_VBOOT_ALWAYS_ENABLE_DISPLAY),y)
$(error edIIe requires display initialization on verified boots)
endif
endif
ifeq ($(CONFIG_VBE_LINEAR_FRAMEBUFFER),y)
# The built-in modes are text, indexed color, or packed 15/16/24-bit color.
# Firmware-specific modes are checked against the actual handoff at runtime.
ediie-vesa-mode := $(shell printf '%x' "$(CONFIG_FRAMEBUFFER_VESA_MODE)")
ifneq ($(filter 100 101 102 103 104 105 106 107 108 109 10a 10b 10c 10d 10e 10f \
	110 111 112 113 114 115 116 117 118 119 11a 11b,$(ediie-vesa-mode)),)
$(error edIIe requires a 32-bit linear framebuffer; choose native graphics or a 32-bit VESA mode)
endif
endif
ifneq ($(filter y,$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES)),$(filter y,$(CONFIG_EDIIE_CAPSULE)))
$(error coreboot and edIIe must agree on capsule update support)
endif
ifeq ($(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),y)
ifneq ($(CONFIG_DRIVERS_EFI_CAPSULE_DISK_ONLY)$(CONFIG_DRIVERS_EFI_CAPSULE_ON_DISK_SUPPORT),yy)
$(error edIIe firmware updates require capsule-on-disk only)
endif
ediie-capsule-policy := $(obj)/ediie-capsule-policy.checked
ediie-capsule-limits := $(src)/drivers/efi_variable_service/capsule_limits.h
ediie-fw-version-check := $(obj)/ediie-check-fw-version
$(ediie-fw-version-check): util/efi_capsule/check-fw-version.c \
		$(src)/drivers/efi/fw_version.h $(obj)/config.h
	$(HOSTCC) $(HOSTCFLAGS) -I"$(src)/drivers/efi" -include "$(obj)/config.h" -o "$@" "$<"

$(ediie-capsule-policy): $(obj)/fmap_config.h $(DOTCONFIG) $(ediie-capsule-limits) \
		util/efi_capsule/check-ass-regions.py $(efi-capsule-makefiles) $(ediie-fw-version-check)
	"$(ediie-fw-version-check)"
	python3 util/efi_capsule/check-ass-regions.py "$<" "$(ediie-capsule-limits)" \
		"$(EFI_CAPSULE_REGIONS)" "$(CONFIG_SMMSTORE_SRK_PIN)"
	touch "$@"
endif

EDIIE_SOURCE := payloads/external/ediie/ediie
# Kconfig reads the canonical path before this makefile is included.
ifneq ($(realpath $(EDIIE_SOURCE)),$(realpath payloads/external/ediie/ediie))
$(error Point payloads/external/ediie/ediie at the prepared EDIIE_SOURCE checkout before configuring)
endif
EDIIE_OUTPUT := $(obj)/ediie
EDIIE_PAYLOAD := $(EDIIE_OUTPUT)/native/ediie-coreboot-image.elf
override CONFIG_PAYLOAD_FILE := $(EDIIE_PAYLOAD)

cbfs-files-$(CONFIG_EDIIE_SCREEN_READER) += ediie/speech
ediie/speech-file := $(EDIIE_OUTPUT)/native/spoken-drivers.bin
ediie/speech-type := raw
ediie/speech-compression := none

# coreboot-stage generates the speech bundle alongside the payload.
$(EDIIE_OUTPUT)/native/spoken-drivers.bin: $(EDIIE_PAYLOAD)

ifeq ($(CONFIG_EDIIE_SECURE_BOOT_FIXED_KEYS),y)
.PHONY: ediie-fixed-policy-check
ediie-fixed-policy-check:

$(obj)/ass/fixed_policy.h: ediie-fixed-policy-check | $(EDIIE_PAYLOAD)
	@mkdir -p "$(dir $@)"
ifneq ($(findstring n,$(filter-out --%,$(firstword $(MAKEFLAGS)))),)
	@echo "Generate edIIe fixed policy header $@"
else
	+$(MAKE) -C $(EDIIE_SOURCE) fixed-policy-header \
		COREBOOT_SOURCE="$(abspath .)" \
		COREBOOT_CONFIG="$(abspath $(DOTCONFIG))" \
		COREBOOT_CONFIG_HEADER="$(abspath $(obj)/config.h)" \
		EDIIE_BUILD_DIR="$(abspath $(EDIIE_OUTPUT))" \
		EDIIE_KCONFIG_TOOL="$(abspath $(objutil)/kconfig/conf)" \
		EDIIE_FIXED_POLICY_HEADER="$(abspath $@)" \
		HOSTCC="$(HOSTCC)" CC="$(CC_x86_64)" \
		EDIIE_NATIVE_LD="$(EDIIE_NATIVE_LD)" \
		EDIIE_NATIVE_OBJCOPY="$(OBJCOPY_x86_64)" \
		EDIIE_NATIVE_NM="$(NM_x86_64)" \
		EDIIE_NATIVE_READELF="$(READELF_x86_64)"
endif
endif

# Native relocatable objects use the default ELF emulation. EFI modules use i386pep.
ediie-linker-supported = $(shell LC_ALL=C "$(1)" --verbose 2>/dev/null | \
	grep -q '^OUTPUT_FORMAT."elf64-x86-64"' && \
	LC_ALL=C "$(1)" -V 2>/dev/null | grep -qx '[[:space:]]*i386pep' && printf y)
ifeq ($(origin EDIIE_NATIVE_LD),undefined)
EDIIE_NATIVE_LD := $(firstword $(foreach linker,$(firstword $(LD_x86_64)) \
	x86_64-linux-gnu-ld x86_64-linux-gnu-ld.bfd ld.bfd ld, \
	$(if $(call ediie-linker-supported,$(linker)),$(linker))))
endif
ifneq ($(call ediie-linker-supported,$(EDIIE_NATIVE_LD)),y)
$(error Set EDIIE_NATIVE_LD to an x86-64 GNU linker with default elf_x86_64 and i386pep emulations)
endif
ifeq ($(CONFIG_STARLABS_VBOOT_RELEASE_POLICY)$(CONFIG_VBOOT),yy)
override ediie-release-pin := --release
endif
.PHONY: ediie-source-check
ediie-source-check:
	@sh payloads/external/ediie/verify-source.sh "$(EDIIE_SOURCE)" $(ediie-release-pin)

$(EDIIE_PAYLOAD): ediie-source-check $(DOTCONFIG) $(obj)/config.h $(objutil)/kconfig/conf \
	$(ediie-capsule-policy)
# A dry run does not generate the configuration needed by coreboot-stage.
ifneq ($(findstring n,$(filter-out --%,$(firstword $(MAKEFLAGS)))),)
	@echo "Build edIIe payload $(EDIIE_PAYLOAD)"
else
	+$(MAKE) -C $(EDIIE_SOURCE) coreboot-stage \
		COREBOOT_SOURCE="$(abspath .)" \
		COREBOOT_CONFIG="$(abspath $(DOTCONFIG))" \
		COREBOOT_CONFIG_HEADER="$(abspath $(obj)/config.h)" \
		COREBOOT_OUTPUT_DIR="$(abspath $(EDIIE_OUTPUT))" \
		EDIIE_KCONFIG_TOOL="$(abspath $(objutil)/kconfig/conf)" \
		HOSTCC="$(HOSTCC)" CC="$(CC_x86_64)" \
		EDIIE_NATIVE_LD="$(EDIIE_NATIVE_LD)" \
		OBJCOPY="$(OBJCOPY_x86_64)" NM="$(NM_x86_64)" \
		READELF="$(READELF_x86_64)"
ifeq ($(CONFIG_EDIIE_SCREEN_READER),y)
	@set -e; size=$$(wc -c < "$(EDIIE_OUTPUT)/native/spoken-drivers.bin"); \
		limit=$$(( $$(sed -n 's/^#define LB_EDIIE_SPEECH_MAX_BYTES //p' \
			src/commonlib/include/commonlib/coreboot_tables.h) )); \
		if [ "$$size" -eq 0 ] || [ "$$size" -gt "$$limit" ]; then \
			echo "edIIe speech bundle is $$size bytes; expected 1 to $$limit" >&2; \
			exit 1; \
		fi
endif
ifeq ($(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),y)
	@grep -qx 'CONFIG_EDIIE_NATIVE_SYSTEM_FMP=y' "$(EDIIE_OUTPUT)/.config" && \
		grep -qx 'CONFIG_EDIIE_NATIVE_CAPSULE_DISK_SCANNER=y' "$(EDIIE_OUTPUT)/.config" || { \
		echo 'Firmware updates require edIIe system FMP and the disk capsule scanner' >&2; exit 1; }
endif
endif
