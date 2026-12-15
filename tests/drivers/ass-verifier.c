/* SPDX-License-Identifier: GPL-2.0-only */

#include <test/test_certs.h>
#include <tests/test.h>

#include "ass_verify.h"

static struct ass_crypto_owner crypto;
static const uint8_t leaf[] = TEST_SRV_CRT_RSA_SHA256_DER;
static const uint8_t issuer[] = TEST_CA_CRT_RSA_SHA256_DER;

static void private_binding_with_issuer(void **unused)
{
	struct ass_cms_verified_signer signer = {
		.digest_algorithm = ASS_HASH_SHA256,
		.signer_certificate = { leaf, sizeof(leaf) },
		.certificates = { { leaf, sizeof(leaf) }, { issuer, sizeof(issuer) } },
		.certificate_count = 1,
	};
	struct ass_private_binding binding;

	assert_int_equal(ass_private_binding_derive(&crypto, &signer, &binding), ASS_VERIFY_OK);
	const struct ass_span existing = { binding.digest, binding.size };

	/* Including the issuer leaves the single signer's EDK2 binding unchanged. */
	signer.certificate_count = 2;
	assert_int_equal(ass_private_binding_match(&crypto, &signer, &existing), ASS_VERIFY_OK);
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(private_binding_with_issuer),
	};

	return cb_run_group_tests(tests, NULL, NULL);
}
