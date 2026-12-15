/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/endian.h>
#include <string.h>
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

/* Both keys enroll the test CA. Observe which authority validates the update. */
static uint32_t last_key;

const struct ass_store_entry *ass_key_find(const struct ass_store_index *index, uint32_t key)
{
	last_key = key;
	return index->entries;
}

static void enrolled_authorities(void **unused)
{
	/* EFI_SIGNATURE_LIST with one X.509 signature and a zero owner GUID. */
	uint8_t list[28 + 16 + sizeof(issuer)] = {
		0xa1, 0x59, 0xc0, 0xa5, 0xe4, 0x94, 0xa7, 0x4a,
		0x87, 0xb5, 0xab, 0x15, 0x5c, 0x2b, 0xf0, 0x72,
	};
	struct ass_store_entry entry = {
		.attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS |
			EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS,
		.data_size = sizeof(list),
	};
	const struct ass_store_index index = {
		.store = list,
		.store_size = sizeof(list),
		.entries = &entry,
		.entry_count = 1,
	};
	struct ass_cms_verified_signer signer = {
		.signer_certificate = { issuer, sizeof(issuer) },
		.certificates = { { issuer, sizeof(issuer) } },
		.certificate_count = 1,
	};

	write_le32(list + 16, sizeof(list));
	write_le32(list + 24, 16 + sizeof(issuer));
	memcpy(list + 28 + 16, issuer, sizeof(issuer));

	assert_int_equal(ass_trust_store_verify(&crypto, &signer, &index, ASS_TARGET_KEK),
			 ASS_VERIFY_OK);
	assert_int_equal(last_key, ASS_TARGET_PK);
	assert_int_equal(ass_trust_store_verify(&crypto, &signer, &index, ASS_TARGET_DB),
			 ASS_VERIFY_OK);
	assert_int_equal(last_key, ASS_TARGET_PK);

	/* The issued certificate authorizes db through KEK. */
	signer.signer_certificate = (struct ass_span) { leaf, sizeof(leaf) };
	signer.certificates[0] = signer.signer_certificate;
	assert_int_equal(ass_trust_store_verify(&crypto, &signer, &index, ASS_TARGET_DB),
			 ASS_VERIFY_OK);
	assert_int_equal(last_key, ASS_TARGET_KEK);
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(private_binding_with_issuer),
		cmocka_unit_test(enrolled_authorities),
	};

	return cb_run_group_tests(tests, NULL, NULL);
}
