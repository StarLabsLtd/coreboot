# SPDX-License-Identifier: GPL-2.0-only

tests-y += crb-test crb-ptt-test
crb-test-srcs += tests/drivers/crb.c src/drivers/crb/tis.c tests/stubs/console.c
crb-test-config += CONFIG_CRB_TPM_BASE_ADDRESS=0xfed40000 CONFIG_HAVE_MONOTONIC_TIMER=1 \
	CONFIG_HAVE_ACPI_TABLES=1 CONFIG_TPM_TREAT_ME_DISABLED_AS_ABSENT=0
$(call copy-test,crb-test,crb-ptt-test)
crb-test-config += CONFIG_HAVE_INTEL_PTT=0
crb-ptt-test-config += CONFIG_HAVE_INTEL_PTT=1

tests-y += efi-capsules-x86-32-test efi-capsules-x86-64-test
$(foreach test,efi-capsules-x86-32-test efi-capsules-x86-64-test,\
	$(eval $(test)-srcs += tests/drivers/efi-capsules.c src/lib/memrange.c \
		tests/stubs/console.c tests/stubs/die.c)\
	$(eval $(test)-config += CONFIG_CPU_PT_ROM_MAP_GB=4 \
		CONFIG_PLATFORM_HAS_DRAM_CLEAR=1 \
		CONFIG_DRIVERS_EFI_UPDATE_CAPSULES=1 \
		CONFIG_DRIVERS_EFI_CAPSULE_ON_DISK_SUPPORT=0 \
		CONFIG_ECAM_MMCONF_BASE_ADDRESS=0xe0000000 CONFIG_RAMPAYLOAD=0)\
	$(eval $(test)-cflags += -I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include \
		-I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include/X64))
efi-capsules-x86-32-test-cflags += -D__ARCH_x86_32__
efi-capsules-x86-64-test-cflags += -D__ARCH_x86_64__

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

tests-y += ass-store-test ass-store-fc-test ass-store-ranges-test ass-store-ranges-fc-test
tests-y += ass-convert-test
ass-store-test-srcs += tests/drivers/ass-store.c $(ass-srcs)
ass-store-test-cflags += $(ass-cflags)
ass-store-test-config += $(ass-config)

ass-store-fc-test-srcs := $(ass-store-test-srcs)
ass-store-fc-test-cflags := $(ass-cflags)
ass-store-fc-test-config := $(ass-config) CONFIG_SECURITY_FAIL_CLOSED=1

ass-store-ranges-test-srcs := $(ass-store-test-srcs) $(ass-dir)/replay.c $(ass-dir)/window.c \
	src/lib/crc_byte.c
ass-store-ranges-test-cflags := $(ass-cflags)
ass-store-ranges-test-config := $(ass-config) CONFIG_ASS_FLASH_RANGES=1

ass-store-ranges-fc-test-srcs := $(ass-store-ranges-test-srcs)
ass-store-ranges-fc-test-cflags := $(ass-cflags)
ass-store-ranges-fc-test-config := $(ass-store-ranges-test-config) CONFIG_SECURITY_FAIL_CLOSED=1

ass-convert-test-srcs += tests/drivers/ass-convert.c $(ass-dir)/convert.c $(ass-srcs)
ass-convert-test-cflags += $(ass-cflags)
ass-convert-test-config += $(ass-config) CONFIG_ASS_CONVERT_EDK2_VS=1

tests-y += ass-capsule-test
ass-capsule-test-srcs += tests/drivers/ass-capsule.c tests/stubs/console.c
ass-capsule-test-srcs += src/commonlib/region.c
ass-capsule-test-srcs += $(ass-dir)/capsule.c
ass-capsule-test-cflags += -I tests/drivers/ass/include -I $(ass-dir) \
	$(ass-edk2-cflags)
