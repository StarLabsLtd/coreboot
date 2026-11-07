# SPDX-License-Identifier: GPL-2.0-only

tests-y += efivars-test

efivars-test-srcs += tests/drivers/efivars.c
efivars-test-srcs += src/drivers/efi/efivars.c
efivars-test-srcs += tests/stubs/console.c
efivars-test-srcs += src/commonlib/region.c

efivars-test-cflags += -I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include/
efivars-test-cflags += -I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include/Ia32/
efivars-test-cflags += -I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include/Pi/
efivars-test-cflags += -I src/vendorcode/intel/edk2/UDK2017/MdeModulePkg/Include/

tests-y += opensil-memory-test
opensil-memory-test-srcs += tests/drivers/opensil-memory-test.c
opensil-memory-test-srcs += src/drivers/amd/opensil/memmap.c tests/stubs/console.c
opensil-memory-test-config += CONFIG_OPENSIL_MAX_HOLES=18
opensil-memory-test-cflags += -include tests/drivers/include/opensil-memory-msr.h

ass-dir := src/drivers/efi_variable_service
# EFIAPI is a calling convention of the firmware build, not of the host.
ass-edk2-cflags := -DEFIAPI= $(addprefix -I src/vendorcode/intel/edk2/UDK2017/, \
	MdePkg/Include MdePkg/Include/Ia32 MdeModulePkg/Include)

ass-cflags := -I $(ass-dir) -I tests/drivers/ass/include $(ass-edk2-cflags)
ass-config := CONFIG_ASS=1 CONFIG_USE_UEFI_VARIABLE_STORE=1 CONFIG_OPTION_BACKEND_NONE=0 \
	CONFIG_SMMSTORE_BLOCK_SIZE=4096
# Everything but the SMI handler.
ass-srcs := src/drivers/efi/efivars.c src/commonlib/region.c tests/stubs/console.c \
	$(addprefix $(ass-dir)/,$(addsuffix .c, \
	banks keys names owner policy signature store store_prepare variables))

tests-y += ass-store-test ass-store-fc-test ass-convert-test
ass-store-test-srcs += tests/drivers/ass-store.c $(ass-srcs)
ass-store-test-cflags += $(ass-cflags)
ass-store-test-config += $(ass-config)

ass-store-fc-test-srcs := $(ass-store-test-srcs)
ass-store-fc-test-cflags := $(ass-cflags)
ass-store-fc-test-config := $(ass-config) CONFIG_SECURITY_FAIL_CLOSED=1

ass-convert-test-srcs += tests/drivers/ass-convert.c $(ass-dir)/convert.c $(ass-srcs)
ass-convert-test-cflags += $(ass-cflags)
ass-convert-test-config += $(ass-config) CONFIG_ASS_CONVERT_EDK2_VS=1

tests-y += ass-capsule-test
ass-capsule-test-srcs += tests/drivers/ass-capsule.c tests/stubs/console.c
ass-capsule-test-srcs += src/commonlib/region.c
ass-capsule-test-srcs += $(ass-dir)/capsule.c
ass-capsule-test-cflags += -I tests/drivers/ass/include -I $(ass-dir) \
	$(ass-edk2-cflags)

vbnv-test-2lib := $(abspath $(VBOOT_SOURCE))/firmware/2lib
tests-y += vbnv-flash-redundant-test
vbnv-flash-redundant-test-srcs += tests/drivers/vbnv-flash.c src/commonlib/region.c \
	tests/stubs/console.c $(vbnv-test-2lib)/2nvstorage.c \
	$(vbnv-test-2lib)/2crc8.c
vbnv-flash-redundant-test-cflags += -I tests/drivers/vbnv-flash-include \
	-I $(vbnv-test-2lib)/include
vbnv-flash-redundant-test-config += CONFIG_ROM_SIZE=0x2000
