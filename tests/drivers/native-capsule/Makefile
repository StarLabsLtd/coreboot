# SPDX-License-Identifier: GPL-2.0-only

MBEDTLS_DIR ?= 3rdparty/mbedtls
TEST_BUILD ?= build/native-capsule-test

driver := src/drivers/efi_variable_service
sources := tests/drivers/native-capsule/verify.c \
	$(driver)/native_capsule.c $(driver)/native_capsule_source.c \
	src/lib/payload_mm_crypto/owner.c $(MBEDTLS_DIR)/library/sha256.c
objects := $(addprefix $(TEST_BUILD)/,$(notdir $(sources:.c=.o)))
vpath %.c $(sort $(dir $(sources)))

CPPFLAGS += -Isrc/lib -Isrc/lib/payload_mm_crypto -I$(driver) -idirafter src/include \
	-Isrc/commonlib/include -Isrc/commonlib/bsd/include -isystem $(MBEDTLS_DIR)/include \
	-isystem $(MBEDTLS_DIR)/library \
	-DPAYLOAD_MM_AUTHVAR_CRYPTO -DMBEDTLS_CONFIG_FILE=\"payload_mm_mbedtls_config.h\"
CFLAGS += -std=gnu11 -Os -Wall -Wextra -ffunction-sections -fdata-sections -fstack-usage

.PHONY: test
test: $(TEST_BUILD)/verify
	$<

$(TEST_BUILD)/verify: $(objects)
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,--gc-sections -o $@ $^

$(addprefix $(TEST_BUILD)/,native_capsule.o verify.o): private CPPFLAGS += \
	-include tests/drivers/native-capsule/host_types.h

$(TEST_BUILD)/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(objects:.o=.d)
