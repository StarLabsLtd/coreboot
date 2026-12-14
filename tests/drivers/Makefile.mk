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
