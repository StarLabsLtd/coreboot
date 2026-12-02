## SPDX-License-Identifier: GPL-2.0-only

ramstage-$(CONFIG_ASS) += ramstage.c
smm-$(CONFIG_ASS) += smi.c capsule_store.c

ifeq ($(CONFIG_ASS),y)
include $(src)/lib/authvar_sources.mk
smm-y += native_smm.c native_media.c native_variables.c native_capsule.c native_capsule_source.c
smm-y += $(addprefix ../../../3rdparty/mbedtls/library/,$(addsuffix .c,$(authvar_mbedtls)))

smm-c-ccopts += -I$(top)/src/lib -I$(top)/src/lib/payload_mm_crypto \
	-isystem $(top)/3rdparty/mbedtls/include -isystem $(top)/3rdparty/mbedtls/library \
	-DPAYLOAD_MM_AUTHVAR_CRYPTO -DMBEDTLS_CONFIG_FILE=\"payload_mm_mbedtls_config.h\"

ifeq ($(CONFIG_DRIVERS_EFI_UPDATE_CAPSULES),y)
smm-y += native_capsule_platform.c
endif
endif
