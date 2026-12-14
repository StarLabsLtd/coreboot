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
# Mbed TLS is an optional submodule. Tests that need it run when it is checked out.
ass-mbedtls := $(if $(wildcard 3rdparty/mbedtls/library/sha256.c),y)

tests-y += efi-store-reinit-test
efi-store-reinit-test-srcs += tests/drivers/efi-store-reinit.c \
	src/drivers/efi/efivars.c src/commonlib/region.c tests/stubs/console.c
efi-store-reinit-test-cflags += $(ass-edk2-cflags)

tests-y += efi-store-migration-test
efi-store-migration-test-config += CONFIG_ASS=1 CONFIG_USE_UEFI_VARIABLE_STORE=1 \
	CONFIG_OPTION_BACKEND_NONE=0 CONFIG_SMMSTORE_BLOCK_SIZE=4096
efi-store-migration-test-srcs += tests/drivers/efi-store-migration.c \
	$(ass-dir)/ftw.c $(ass-dir)/media.c \
	src/drivers/efi/efivars.c src/drivers/efi/option.c src/lib/crc_byte.c src/commonlib/region.c \
	tests/stubs/console.c
efi-store-migration-test-cflags += -I $(ass-dir) $(ass-edk2-cflags)

ifeq ($(ass-mbedtls),y)
tests-y += ass-store-faults-test
endif
ass-store-faults-test-config += CONFIG_ASS_UEFI_VERIFIER=1 CONFIG_ASS_CHECK_SB_OBJECTS=1 \
	CONFIG_DRIVERS_EFI_UPDATE_CAPSULES=1 CONFIG_ASS=1 CONFIG_USE_UEFI_VARIABLE_STORE=1 \
	CONFIG_OPTION_BACKEND_NONE=0 CONFIG_SMMSTORE_BLOCK_SIZE=4096 \
	CONFIG_ASS_CONVERT_EDK2_VS=1
ass-store-faults-test-srcs += tests/drivers/ass-store-faults.c tests/stubs/console.c
ass-store-faults-test-srcs += src/drivers/efi/efivars.c src/drivers/efi/option.c src/commonlib/region.c \
	src/lib/crc_byte.c
ass-store-faults-test-srcs += $(addprefix $(ass-dir)/,$(addsuffix .c, \
	authority certdb ftw media names owner policy store variables view write))
ass-store-faults-test-cflags += -I $(ass-dir) -I $(ass-dir)/crypto \
	-I 3rdparty/mbedtls/include \
	-DMBEDTLS_CONFIG_FILE=\"ass_mbedtls_config.h\" $(ass-edk2-cflags)

# Fail-closed takes different branches through the same store and dispatch code.
ifeq ($(ass-mbedtls),y)
tests-y += ass-store-faults-fc-test
endif
ass-store-faults-fc-test-srcs := $(ass-store-faults-test-srcs)
ass-store-faults-fc-test-cflags := $(ass-store-faults-test-cflags)
ass-store-faults-fc-test-config := $(ass-store-faults-test-config) CONFIG_SECURITY_FAIL_CLOSED=1

# Without the conversion, a store in 64 KiB blocks is replaced by an empty one.
ifeq ($(ass-mbedtls),y)
tests-y += ass-store-faults-noconv-test
endif
ass-store-faults-noconv-test-srcs := $(ass-store-faults-test-srcs)
ass-store-faults-noconv-test-cflags := $(ass-store-faults-test-cflags)
ass-store-faults-noconv-test-config := $(ass-store-faults-test-config) \
	CONFIG_ASS_CONVERT_EDK2_VS=0

ifeq ($(ass-mbedtls),y)
tests-y += ass-verifier-test
endif
ass-verifier-test-config += CONFIG_ASS_UEFI_VERIFIER=1 CONFIG_ASS_CHECK_SB_OBJECTS=1
ass-verifier-test-srcs += tests/drivers/ass-verifier.c $(ass-dir)/crypto/arena.c \
	$(ass-dir)/crypto/crypto.c \
	$(ass-dir)/signature_db.c $(ass-dir)/store.c $(ass-dir)/trust.c
ass-verifier-test-srcs += $(addprefix 3rdparty/mbedtls/library/,$(addsuffix .c, \
	constant_time sha256 asn1parse bignum bignum_core md oid pk pk_wrap pkparse \
	platform_util rsa rsa_alt_helpers sha512 x509 x509_crt))
ass-verifier-test-cflags += -I $(ass-dir) -I $(ass-dir)/crypto \
	-I tests/drivers/ass/include \
	-isystem 3rdparty/mbedtls/include -isystem 3rdparty/mbedtls/library \
	-isystem 3rdparty/mbedtls/tests/include -DMBEDTLS_CONFIG_FILE=\"ass_mbedtls_config.h\" \
	$(ass-edk2-cflags)

# The store on the production verifier, with nothing stubbed.
ifeq ($(ass-mbedtls),y)
tests-y += ass-signed-write-test
endif
ass-signed-write-test-config += CONFIG_ASS_UEFI_VERIFIER=1 CONFIG_ASS_CHECK_SB_OBJECTS=1 \
	CONFIG_DRIVERS_EFI_UPDATE_CAPSULES=1 CONFIG_ASS=1 CONFIG_USE_UEFI_VARIABLE_STORE=1 \
	CONFIG_OPTION_BACKEND_NONE=0 CONFIG_SMMSTORE_BLOCK_SIZE=4096
ass-signed-write-test-srcs += tests/drivers/ass-signed-write.c tests/stubs/console.c
ass-signed-write-test-srcs += src/drivers/efi/efivars.c src/drivers/efi/option.c \
	src/commonlib/region.c src/lib/crc_byte.c
ass-signed-write-test-srcs += $(addprefix $(ass-dir)/,$(addsuffix .c, \
	authority certdb crypto/arena crypto/cms crypto/crypto ftw media names owner policy \
	signature_db store trust variables view write))
ass-signed-write-test-srcs += $(addprefix 3rdparty/mbedtls/library/,$(addsuffix .c, \
	constant_time sha256 asn1parse bignum bignum_core md oid pk pk_wrap pkparse \
	platform_util rsa rsa_alt_helpers sha512 x509 x509_crt))
ass-signed-write-test-cflags += -I $(ass-dir) -I $(ass-dir)/crypto \
	-I tests/drivers/ass/include \
	-isystem 3rdparty/mbedtls/include -isystem 3rdparty/mbedtls/library \
	-isystem 3rdparty/mbedtls/tests/include -DMBEDTLS_CONFIG_FILE=\"ass_mbedtls_config.h\" \
	$(ass-edk2-cflags)

ifeq ($(ass-mbedtls),y)
tests-y += ass-capsule-test
endif
ass-capsule-test-srcs += tests/drivers/ass-capsule.c tests/stubs/console.c
ass-capsule-test-srcs += $(addprefix $(ass-dir)/, \
	capsule.c capsule_source.c crypto/arena.c)
ass-capsule-test-srcs += 3rdparty/mbedtls/library/sha256.c
ass-capsule-test-cflags += -I $(ass-dir) -I $(ass-dir)/crypto \
	-isystem 3rdparty/mbedtls/include \
	-isystem 3rdparty/mbedtls/library -DMBEDTLS_CONFIG_FILE=\"ass_mbedtls_config.h\" \
	$(ass-edk2-cflags)
