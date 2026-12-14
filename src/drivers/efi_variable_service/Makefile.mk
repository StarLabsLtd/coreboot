## SPDX-License-Identifier: GPL-2.0-only

ramstage-$(CONFIG_ASS) += ramstage.c

ifeq ($(CONFIG_ASS),y)
bootblock-$(CONFIG_USE_UEFI_VARIABLE_STORE) += ftw.c
romstage-$(CONFIG_USE_UEFI_VARIABLE_STORE) += ftw.c
ramstage-$(CONFIG_USE_UEFI_VARIABLE_STORE) += ftw.c

smm-y += certdb.c
smm-y += crypto/arena.c
smm-y += ftw.c
smm-y += media.c
smm-y += names.c
smm-y += owner.c
smm-y += policy.c
smm-y += smi.c
smm-y += store.c
smm-y += variables.c
smm-y += view.c
smm-y += write.c
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule.c
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule_platform.c
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule_source.c
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule_store.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += authority.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += crypto/cms.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += crypto/crypto.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += signature_db.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += trust.c

# The memory overwrite lock and capsule pinning need only constant_time and sha256.
ass_mbedtls := constant_time sha256
ass_mbedtls_verifier := asn1parse bignum bignum_core md oid pk pk_wrap pkparse \
	platform_util rsa rsa_alt_helpers sha512 x509 x509_crt
smm-y += $(addprefix ../../../3rdparty/mbedtls/library/,$(addsuffix .c,$(ass_mbedtls)))
smm-$(CONFIG_ASS_UEFI_VERIFIER) += $(addprefix ../../../3rdparty/mbedtls/library/, \
	$(addsuffix .c,$(ass_mbedtls_verifier)))

# Only ASS and the Mbed TLS files it builds see the Mbed TLS headers and configuration.
ass-ccopts := -I$(top)/src/drivers/efi_variable_service \
	-I$(top)/src/drivers/efi_variable_service/crypto \
	-isystem $(top)/3rdparty/mbedtls/include \
	-DMBEDTLS_CONFIG_FILE=\"ass_mbedtls_config.h\"
$(obj)/smm/drivers/efi_variable_service/%.o: CFLAGS_smm += $(ass-ccopts)
$(obj)/smm/mbedtls/library/%.o: CFLAGS_smm += $(ass-ccopts)

# cms.c needs one declaration that Mbed TLS keeps in a private header.
$(obj)/smm/drivers/efi_variable_service/crypto/cms.o: CFLAGS_smm += \
	-isystem $(top)/3rdparty/mbedtls/library
endif
