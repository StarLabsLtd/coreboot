## SPDX-License-Identifier: GPL-2.0-only

ramstage-$(CONFIG_ASS) += ramstage.c

ifeq ($(CONFIG_ASS),y)
bootblock-$(CONFIG_USE_UEFI_VARIABLE_STORE) += ftw.c
romstage-$(CONFIG_USE_UEFI_VARIABLE_STORE) += ftw.c
ramstage-$(CONFIG_USE_UEFI_VARIABLE_STORE) += ftw.c

smm-y += smi.c variables.c
smm-y += media.c owner.c policy.c candidate.c set_preflight.c certdb.c mode.c format.c
smm-y += route.c ftw.c store.c writer.c view.c crypto/arena.c
smm-$(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES) += capsule.c capsule_platform.c capsule_source.c \
	capsule_store.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += authority.c private_trust.c private_binding.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += trust_store.c trust_anchor.c signature_db.c
smm-$(CONFIG_ASS_UEFI_VERIFIER) += crypto/cms.c crypto/crypto.c

# The MOR lock and capsule pinning need only constant_time and sha256.
ass_mbedtls := constant_time sha256
ass_mbedtls_verifier := asn1parse bignum bignum_core md oid pk pk_wrap pkparse \
	platform_util rsa rsa_alt_helpers sha512 x509 x509_crt
smm-y += $(addprefix ../../../3rdparty/mbedtls/library/,$(addsuffix .c,$(ass_mbedtls)))
smm-$(CONFIG_ASS_UEFI_VERIFIER) += $(addprefix ../../../3rdparty/mbedtls/library/, \
	$(addsuffix .c,$(ass_mbedtls_verifier)))

smm-c-ccopts += -I$(top)/src/drivers/efi_variable_service \
	-I$(top)/src/drivers/efi_variable_service/crypto \
	-isystem $(top)/3rdparty/mbedtls/include -isystem $(top)/3rdparty/mbedtls/library \
	-DMBEDTLS_CONFIG_FILE=\"ass_mbedtls_config.h\"
endif
