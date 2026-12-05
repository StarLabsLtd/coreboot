## SPDX-License-Identifier: GPL-2.0-only

ramstage-$(CONFIG_ASS) += ramstage.c
smm-$(CONFIG_ASS) += smi.c private_store.c capsule_store.c

ifeq ($(CONFIG_ASS),y)
ifeq ($(CONFIG_VBOOT_SLOTS_RW_AB)$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),yy)
$(error Native ASS A/B capsules require active-slot and boot acknowledgement support)
endif
include $(src)/lib/authvar_sources.mk
smm-y += native_smm.c native_media.c native_variables.c native_capsule.c native_capsule_source.c
smm-y += $(addprefix ../../../,$(authvar_sources))

smm-c-ccopts += -I$(top)/src/lib -I$(top)/src/lib/payload_mm_crypto \
	-isystem $(top)/3rdparty/mbedtls/include -isystem $(top)/3rdparty/mbedtls/library \
	-DPAYLOAD_MM_AUTHVAR_CRYPTO -DMBEDTLS_CONFIG_FILE=\"payload_mm_mbedtls_config.h\"

ifeq ($(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),y)
ass-mldsa-dir := $(top)/3rdparty/mldsa-native
smm-y += capsule_mldsa.c ../../../src/lib/payload_mm_crypto/capsule_x509.c
smm-c-ccopts += -DPAYLOAD_MM_CAPSULE_CRYPTO
ass-mldsa-objects := $(obj)/smm/drivers/efi_variable_service/capsule_mldsa.o \
	$(addprefix $(obj)/smm/lib/payload_mm_crypto/,cms.o capsule_x509.o)
$(ass-mldsa-objects): private CPPFLAGS_smm += -I$(abspath $(ass-mldsa-dir))/mldsa \
	-I$(top)/src/drivers/efi_variable_service -DMLD_CONFIG_FILE=\"capsule_mldsa_config.h\"
# mldsa-native includes the compiler's cet.h when X64 CET is enabled.
ifeq ($(CONFIG_ARCH_SMM_X86_64),y)
$(obj)/smm/drivers/efi_variable_service/capsule_mldsa.o: private CPPFLAGS_smm += \
	-idirafter $(shell $(CC_smm) -print-file-name=include)
endif

# Extend algorithm parsing only for calls from the SMM X.509 parser.
$(obj)/smm/mbedtls/library/x509_crt.o: private CPPFLAGS_smm += \
	-Dmbedtls_pk_parse_subpubkey=ass_capsule_parse_subpubkey \
	-Dmbedtls_x509_get_sig_alg=ass_capsule_get_sig_alg

ass-capsule-trust := $(call strip_quotes,$(CONFIG_DRIVERS_EFI_CAPSULE_TRUSTED_PUBLIC_CERT))
ifeq ($(ass-capsule-trust),)
$(error Native ASS capsule verification requires a public trust certificate)
endif
smm-y += capsule_trust.S native_capsule_platform.c
smm-S-ccopts += -DASS_CAPSULE_TRUST_DER=\"$(absobj)/ass/capsule-trust.der\"
$(obj)/smm/drivers/efi_variable_service/capsule_trust.o: $(obj)/ass/capsule-trust.der

$(obj)/ass/capsule-trust.der: $(DOTCONFIG) $(ass-capsule-trust)
	@printf "    X509       %s\n" "$@"
	@mkdir -p $(dir $@)
	openssl x509 -in "$(ass-capsule-trust)" -outform DER -out "$@.tmp"
	mv "$@.tmp" "$@"
endif
endif
