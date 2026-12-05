# SPDX-License-Identifier: GPL-2.0-only

include src/lib/authvar_sources.mk

MBEDTLS_DIR ?= 3rdparty/mbedtls
ASS_MLDSA_NATIVE_DIR ?= 3rdparty/mldsa-native
TEST_BUILD ?= build/native-capsule-test

driver := src/drivers/efi_variable_service
crypto := src/lib/payload_mm_crypto
sources := tests/drivers/native-capsule/verify.c \
	$(driver)/native_capsule.c $(driver)/native_capsule_source.c $(driver)/capsule_mldsa.c \
	src/lib/payload_mm_authvar_trust_anchor.c \
	$(addprefix $(crypto)/,capsule_x509.c cms.c crypto.c owner.c mbedtls_verify_wrap.c) \
	$(addprefix $(MBEDTLS_DIR)/library/,$(addsuffix .c,$(authvar_mbedtls)))
objects := $(addprefix $(TEST_BUILD)/,$(notdir $(sources:.c=.o)))
vpath %.c $(sort $(dir $(sources)))

CPPFLAGS += -Isrc/lib -I$(driver) -I$(crypto) -idirafter src/include -Isrc/commonlib/include \
	-Isrc/commonlib/bsd/include -isystem $(MBEDTLS_DIR)/include \
	-isystem $(MBEDTLS_DIR)/library -I$(ASS_MLDSA_NATIVE_DIR)/mldsa \
	-DPAYLOAD_MM_CAPSULE_CRYPTO -DMBEDTLS_CONFIG_FILE=\"payload_mm_mbedtls_config.h\" \
	-DMLD_CONFIG_FILE=\"capsule_mldsa_config.h\"
CFLAGS += -std=gnu11 -Os -Wall -Wextra -ffunction-sections -fdata-sections -fstack-usage

.PHONY: test
test: $(TEST_BUILD)/verify
	tests/drivers/native-capsule/run.sh "$<"

$(TEST_BUILD)/verify: $(objects)
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,--gc-sections,--wrap=mbedtls_rsa_parse_pubkey -o $@ $^

$(TEST_BUILD)/x509_crt.o: private CPPFLAGS += \
	-Dmbedtls_pk_parse_subpubkey=ass_capsule_parse_subpubkey \
	-Dmbedtls_x509_get_sig_alg=ass_capsule_get_sig_alg

$(addprefix $(TEST_BUILD)/,native_capsule.o payload_mm_authvar_trust_anchor.o verify.o): private CPPFLAGS += \
	-include tests/drivers/native-capsule/host_types.h

$(TEST_BUILD)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(objects:.o=.d)
