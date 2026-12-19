# SPDX-License-Identifier: GPL-2.0-only

tests-y += smm-protection-test smm-protection-fc-test

smm-protection-test-stage := smm
smm-protection-test-srcs += tests/soc/intel/smm-protection-test.c tests/stubs/console.c
smm-protection-test-cflags += -Isrc/soc/intel/alderlake/include \
	-Isrc/soc/intel/common/block/include -Isrc/soc/intel/common/pch/include
smm-protection-test-config += CONFIG_ASS=1

$(call copy-test,smm-protection-test,smm-protection-fc-test)
smm-protection-fc-test-config += CONFIG_SECURITY_FAIL_CLOSED=1
