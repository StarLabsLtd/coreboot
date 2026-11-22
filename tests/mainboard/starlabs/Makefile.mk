# SPDX-License-Identifier: GPL-2.0-only

tests-y += phoenix-apcb-test
phoenix-apcb-test-srcs += tests/mainboard/starlabs/phoenix-apcb-test.c
phoenix-apcb-test-srcs += src/soc/amd/common/block/psp/psp.c src/commonlib/region.c tests/stubs/console.c
phoenix-apcb-test-cflags += -Isrc/soc/amd/common/block/include -Isrc/soc/amd/phoenix/include
phoenix-apcb-test-cflags += -Isrc/soc/amd/common/block/psp -Itests/include/tests/lib
phoenix-apcb-test-config += CONFIG_ROM_SIZE=0x1000000 CONFIG_AMD_FWM_POSITION=0x20000
phoenix-apcb-test-config += CONFIG_PSP_APOB_DRAM_ADDRESS=0x10001000 CONFIG_HAVE_ACPI_RESUME=0
phoenix-apcb-test-config += CONFIG_SOC_AMD_COMMON_BLOCK_PSP_GEN2=1

tests-y += phoenix-apcb-ab-test
$(call copy-test,phoenix-apcb-test,phoenix-apcb-ab-test)
phoenix-apcb-test-config += CONFIG_PSP_AB_RECOVERY=0
phoenix-apcb-ab-test-config += CONFIG_PSP_AB_RECOVERY=1
