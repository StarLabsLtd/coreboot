## SPDX-License-Identifier: GPL-2.0-only

$(obj)/ramstage/drivers/efi_variable_service/ramstage.o \
$(obj)/smm/drivers/efi_variable_service/native_capsule_platform.o: $(efi-capsule-makefiles)
$(obj)/ramstage/drivers/efi_variable_service/ramstage.o: private CPPFLAGS_ramstage += \
	-DEFI_MAIN_FW_GUID='"$(EFI_MAIN_FW_GUID)"'
$(obj)/smm/drivers/efi_variable_service/native_capsule_platform.o: private CPPFLAGS_smm += \
	-DEFI_CAPSULE_REGIONS='"$(EFI_CAPSULE_REGIONS)"'

ramstage-$(CONFIG_ASS) += ramstage.c
smm-$(CONFIG_ASS) += smi.c private_store.c capsule_store.c

ifeq ($(CONFIG_ASS),y)
ifeq ($(CONFIG_ASS_VBOOT_AB),y)
ifneq ($(CONFIG_VBOOT_VBNV_FLASH):$(CONFIG_VBOOT_VBNV_CMOS),y:)
$(error edIIe A/B requires flash as the primary VBNV backend)
endif
ifneq ($(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES)$(CONFIG_EDIIE_ASS_LATE_EXIT),yy)
$(error edIIe A/B requires capsule support and late boot acknowledgement)
endif
ifeq ($(CONFIG_VBOOT_MARK_BOOT_SUCCESSFUL_AFTER_BOOTMEDIA_LOCKDOWN),y)
$(error edIIe A/B acknowledges boot success at the payload handoff)
endif
smm-y += native_vboot.c
else ifeq ($(CONFIG_VBOOT_SLOTS_RW_AB)$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),yy)
$(error Native ASS A/B capsules require active-slot and boot acknowledgement support)
endif
include $(src)/lib/authvar_sources.mk
smm-y += native_smm.c native_media.c native_variables.c native_capsule.c native_capsule_source.c
smm-y += $(addprefix ../../../,$(authvar_sources))

ifeq ($(CONFIG_EDIIE_SECURE_BOOT_FIXED_KEYS),y)
smm-y += native_fixed.c
$(obj)/smm/drivers/efi_variable_service/native_fixed.o: $(obj)/ass/fixed_policy.h
$(obj)/smm/drivers/efi_variable_service/native_fixed.o: private CPPFLAGS_smm += -I$(obj)/ass
endif
smm-c-ccopts += -I$(top)/src/lib -I$(top)/src/lib/payload_mm_crypto \
	-isystem $(top)/3rdparty/mbedtls/include -isystem $(top)/3rdparty/mbedtls/library \
	-DPAYLOAD_MM_AUTHVAR_CRYPTO -DMBEDTLS_CONFIG_FILE=\"payload_mm_mbedtls_config.h\"

ifeq ($(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),y)
ass-capsule-trust := $(call strip_quotes,$(CONFIG_DRIVERS_EFI_CAPSULE_TRUSTED_PUBLIC_CERT))
ifeq ($(ass-capsule-trust),)
$(error Native ASS capsule verification requires a public trust certificate)
endif
ifeq ($(filter /%,$(ass-capsule-trust)),)
ifneq ($(CONFIG_PAYLOAD_EDK2),y)
$(error Native ASS capsule verification requires an absolute trust certificate path without EDK2)
endif
ass-edk2-repo := $(call strip_quotes,$(CONFIG_EDK2_REPOSITORY))
ass-edk2-dir := payloads/external/edk2/workspace/$(word 3,$(subst /, ,$(ass-edk2-repo)))
ass-capsule-trust := $(ass-edk2-dir)/$(ass-capsule-trust)
ass-edk2-payload := $(obj)/$(if $(filter y,$(CONFIG_EDK2_UEFIPAYLOAD)),UEFIPAYLOAD.fd,UniversalPayload.fit)

# Make the certificate available after the normal EDK2 checkout and build.
$(ass-capsule-trust): $(ass-edk2-payload)
	@test -f "$@"
endif
smm-y += capsule_trust.S native_capsule_platform.c
smm-S-ccopts += -DASS_CAPSULE_TRUST_DER=\"$(absobj)/ass/capsule-trust.der\"
$(obj)/smm/drivers/efi_variable_service/capsule_trust.o: $(obj)/ass/capsule-trust.der

$(obj)/ass/capsule-trust.der: $(DOTCONFIG) $(ass-capsule-trust) $(ass-edk2-payload)
	@printf "    X509       %s\n" "$@"
	@mkdir -p $(dir $@)
	openssl x509 -in "$(ass-capsule-trust)" -outform DER -out "$@.tmp"
	mv "$@.tmp" "$@"
endif
endif
