# SPDX-License-Identifier: GPL-2.0-only

# Native ASS sources, also compiled by the host tests.
authvar_libraries := candidate authority \
	set_preflight certdb mode format route fv ftw store \
	record writer view private_trust private_binding trust_store trust_anchor \
	signature_db default_store
authvar_sources := $(addprefix src/lib/payload_mm_authvar_,$(addsuffix .c,$(authvar_libraries))) \
	src/lib/authvar_media.c src/lib/authvar_owner.c src/lib/authvar_policy.c \
	src/lib/payload_mm_crypto/cms.c src/lib/payload_mm_crypto/crypto.c \
	src/lib/payload_mm_crypto/owner.c \
	src/lib/payload_mm_crypto/mbedtls_verify_wrap.c
authvar_mbedtls := asn1parse bignum bignum_core constant_time md oid pk pkparse \
	platform_util rsa sha256 sha512 x509 x509_crt
authvar_sources += $(addprefix 3rdparty/mbedtls/library/,$(addsuffix .c,$(authvar_mbedtls)))
