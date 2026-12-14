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

tests-y += efi-store-migration-test
efi-store-migration-test-srcs += tests/drivers/efi-store-migration.c \
	$(ass-dir)/ftw.c \
	src/drivers/efi/efivars.c src/lib/crc_byte.c src/commonlib/region.c \
	tests/stubs/console.c
efi-store-migration-test-cflags += -I $(ass-dir) \
	-I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include \
	-I src/vendorcode/intel/edk2/UDK2017/MdePkg/Include/Ia32 \
	-I src/vendorcode/intel/edk2/UDK2017/MdeModulePkg/Include

tests-y += ass-capsule-test
ass-capsule-test-srcs += tests/drivers/ass-capsule.c tests/stubs/console.c
ass-capsule-test-srcs += $(addprefix $(ass-dir)/, \
	capsule.c capsule_source.c crypto/arena.c)
ass-capsule-test-srcs += 3rdparty/mbedtls/library/sha256.c
ass-capsule-test-cflags += -I $(ass-dir) -I $(ass-dir)/crypto \
	-isystem 3rdparty/mbedtls/include \
	-isystem 3rdparty/mbedtls/library -DMBEDTLS_CONFIG_FILE=\"ass_mbedtls_config.h\"
