/* SPDX-License-Identifier: GPL-2.0-only */

#include <cpu/x86/msr.h>
#include <tests/test.h>

static msr_t test_rdmsr(unsigned int index);
#define rdmsr test_rdmsr
#include "../../../src/soc/intel/common/block/smm/smihandler.c"

#define SMRAM_BASE 0x7b000000
#define SMRAM_SIZE (16 * MiB)

static uint32_t smrr_base = SMRAM_BASE, smrr_size, smrr_capability = MTRR_CAP_SMRR,
	smrr_valid = MTRR_PHYS_MASK_VALID, feature_control,
	code_access_check = SMM_CODE_ACCESS_CHK_MASK;

static msr_t test_rdmsr(unsigned int index)
{
	switch (index) {
	case MTRR_CAP_MSR:
		return (msr_t) { .lo = smrr_capability };
	case IA32_SMRR_PHYS_BASE:
		return (msr_t) { .lo = smrr_base | MTRR_TYPE_WRBACK };
	case IA32_SMRR_PHYS_MASK:
		return (msr_t) { .lo = ~(smrr_size - 1) | smrr_valid };
	case SMM_MCA_CAP_MSR:
		return (msr_t) { .hi = code_access_check };
	case SMM_FEATURE_CONTROL_MSR:
		return (msr_t) { .lo = SMM_FEATURE_CONTROL_MSR_LOCK | feature_control };
	default:
		fail();
		return (msr_t) { 0 };
	}
}

void smm_region(uintptr_t *start, size_t *size)
{
	*start = SMRAM_BASE;
	*size = SMRAM_SIZE;
}

static bool may_start(uint32_t size, uint32_t control)
{
	smrr_size = size;
	feature_control = control;
	return smm_protected(enable_smm_code_access_check());
}

static void smrr_must_cover_smram(void **state)
{
	assert_true(may_start(SMRAM_SIZE, SMM_CODE_CHK_MSR_EN));
	assert_false(may_start(SMRAM_SIZE / 2, SMM_CODE_CHK_MSR_EN));

	/* An SMRR that starts after SMRAM does, or ends before it. */
	smrr_base = SMRAM_BASE + SMRAM_SIZE / 2;
	assert_false(may_start(SMRAM_SIZE, SMM_CODE_CHK_MSR_EN));
	smrr_base = SMRAM_BASE - SMRAM_SIZE / 2;
	assert_false(may_start(SMRAM_SIZE, SMM_CODE_CHK_MSR_EN));
	smrr_base = SMRAM_BASE;
	/* A CPU without SMRR, or with it disabled, covers nothing. */
	smrr_capability = 0;
	assert_false(may_start(SMRAM_SIZE, SMM_CODE_CHK_MSR_EN));
	smrr_capability = MTRR_CAP_SMRR;
	smrr_valid = 0;
	assert_false(may_start(SMRAM_SIZE, SMM_CODE_CHK_MSR_EN));
	smrr_valid = MTRR_PHYS_MASK_VALID;
	assert_true(may_start(SMRAM_SIZE, SMM_CODE_CHK_MSR_EN));
}

static void only_fail_closed_needs_code_access_check(void **state)
{
	assert_int_equal(may_start(SMRAM_SIZE, 0), !CONFIG(SECURITY_FAIL_CLOSED));
	code_access_check = 0;
	assert_int_equal(may_start(SMRAM_SIZE, 0), !CONFIG(SECURITY_FAIL_CLOSED));
}

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(smrr_must_cover_smram),
		cmocka_unit_test(only_fail_closed_needs_code_access_check),
	};

	return cb_run_group_tests(tests, NULL, NULL);
}
