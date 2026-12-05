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

tests-y += efi-store-migration-test
efi-store-migration-test-srcs += tests/drivers/efi-store-migration.c \
	src/lib/payload_mm_authvar_ftw.c src/lib/payload_mm_authvar_fv.c \
	src/drivers/efi/efivars.c src/lib/crc_byte.c src/commonlib/region.c \
	tests/stubs/console.c
efi-store-migration-test-cflags += -I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include \
	-I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include/Ia32 \
	-I src/vendorcode/intel/edk2/UDK2017/MdeModulePkg/Include

tests-y += ass-finalize-test
ass-finalize-test-srcs += tests/drivers/ass-finalize.c tests/stubs/console.c
ass-finalize-test-stage := ramstage
ass-finalize-test-config += CONFIG_ASS=1 CONFIG_HAVE_SMI_HANDLER=1 \
	CONFIG_SOC_INTEL_COMMON_BLOCK_SMM=1

tests-y += ass-store-faults-test
ass-store-faults-test-srcs += tests/drivers/ass-store-faults.c tests/stubs/console.c
ass-store-faults-test-srcs += src/drivers/efi_variable_service/native_media.c
ass-store-faults-test-srcs += src/drivers/efi_variable_service/native_variables.c
ass-store-faults-test-srcs += src/drivers/efi/efivars.c src/commonlib/region.c \
	src/lib/crc_byte.c
ass-store-faults-test-srcs += src/lib/authvar_media.c src/lib/authvar_owner.c \
	src/lib/authvar_policy.c
ass-store-faults-test-srcs += $(addprefix src/lib/payload_mm_authvar_,$(addsuffix .c, \
	candidate set_preflight certdb mode format route fv ftw store record writer \
	view default_store authority))
ass-store-faults-test-cflags += -I src/lib -I src/lib/payload_mm_crypto \
	-I src/drivers/efi_variable_service -I 3rdparty/mbedtls/include \
	-I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include \
	-I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include/Ia32 \
	-I src/vendorcode/intel/edk2/UDK2017/MdeModulePkg/Include \
	-DMBEDTLS_CONFIG_FILE=\"payload_mm_mbedtls_config.h\"
