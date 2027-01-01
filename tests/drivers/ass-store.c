/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/endian.h>
#include <crc_byte.h>
#include <drivers/efi/efivars.h>
#include <efi_variable_service.h>
#include <setjmp.h>

#include "ass_signature.h"
#include "ass/flash.h"

#define NV_BS (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS)
#define NV_BS_RT (NV_BS | EFI_VARIABLE_RUNTIME_ACCESS)
#define VARIABLES 4
#define BIG 50000

static const EFI_GUID guid = { 0x11223344, 0x5566, 0x7788, { 1, 2, 3, 4, 5, 6, 7, 8 } };
static const uint16_t names[VARIABLES][5] = { u"Var0", u"Var1", u"Var2", u"Var3" };
static const char *const early_names[VARIABLES] = { "Var0", "Var1", "Var2", "Var3" };

/* Each variable holds size bytes of fill, and none is empty */
struct contents {
	struct {
		uint32_t size;
		uint8_t fill;
	} variable[VARIABLES];
};

static struct contents now;
static uint8_t buffer[ASS_MAX_DATA_SIZE];

static uint32_t set(unsigned int i, uint32_t size, uint8_t fill)
{
	const struct ass_var var = {
		.guid = (const uint8_t *)&guid, .name = names[i], .name_size = sizeof(names[i]),
		.data = buffer, .data_size = size, .attributes = size ? NV_BS_RT : 0,
	};
	uint32_t status;

	memset(buffer, fill, size);
	status = ass_owner_set(&owner, &var, false);
	if (!status) {
		now.variable[i].size = size;
		now.variable[i].fill = size ? fill : 0;
	}
	return status;
}

static void store_contents(struct contents *contents, unsigned int i, const uint8_t *data,
			   uint32_t size)
{
	assert_true(size);
	assert_true(ass_bytes_are(data, size, data[0]));
	contents->variable[i].size = size;
	contents->variable[i].fill = data[0];
}

/* What the stages before ramstage read. */
static struct contents read_early(void)
{
	struct contents contents = { 0 };

	for (unsigned int i = 0; i < VARIABLES; i++) {
		uint32_t size = sizeof(buffer);

		if (efi_fv_get_option(&region, &guid, early_names[i], buffer, &size) ==
		    CB_SUCCESS)
			store_contents(&contents, i, buffer, size);
	}
	return contents;
}

static struct contents read_owner(void)
{
	struct contents contents = { 0 };
	struct ass_var var;

	for (unsigned int i = 0; i < VARIABLES; i++)
		if (!ass_owner_get(&owner, &guid, names[i], sizeof(names[i]), &var))
			store_contents(&contents, i, var.data, var.data_size);
	return contents;
}

static bool same(const struct contents *left, const struct contents *right)
{
	for (unsigned int i = 0; i < VARIABLES; i++)
		if (left->variable[i].size != right->variable[i].size ||
		    left->variable[i].fill != right->variable[i].fill)
			return false;
	return true;
}

static void assert_contents(const struct contents *expected)
{
	const struct contents early = read_early(), late = read_owner();

	assert_true(same(&early, expected));
	assert_true(same(&late, expected));
}

/*
 * Lose power in each cycle of a change. All variables must read as before it or as after it,
 * from the next reset on, and however often power fails again while the store is repaired.
 */
static void cut_everywhere(void (*prepare)(void), void (*change)(void))
{
	static uint8_t before_flash[FLASH_SIZE];
	struct contents before, after, choice;
	size_t last;

	blank_flash(NULL);
	memset(&now, 0, sizeof(now));
	boot();
	prepare();
	before = now;
	memcpy(before_flash, flash, sizeof(flash));

	boot();
	power_on(0);
	change();
	last = cycles;
	after = now;
	assert_contents(&after);
	assert_one_bank();
	boot();
	assert_contents(&after);
	assert_true(last);

	for (size_t cut = 1; cut <= last; cut++) {
		memcpy(flash, before_flash, sizeof(flash));
		boot();
		power_on(cut);
		change();
		assert_true(powered_off);

		power_on(0);
		choice = read_early();
		assert_true(same(&choice, &before) || same(&choice, &after));
		for (unsigned int again = 0; again < 3; again++) {
			struct contents early;

			power_on(1 + random32() % (again ? 4 : last));
			ass_open(&region, &workspace);
			power_on(0);
			early = read_early();
			assert_true(same(&early, &choice));
		}
		boot();
		assert_contents(&choice);
		/* The store still takes writes. */
		assert_int_equal(set(3, 5, 0x77), ASS_STATUS_SUCCESS);
		choice.variable[3].size = 5;
		choice.variable[3].fill = 0x77;
		assert_contents(&choice);
	}
}

static void small_store(void)
{
	assert_int_equal(set(0, 10, 0x11), 0);
	assert_int_equal(set(1, 300, 0x22), 0);
}

static void add(void)
{
	set(2, 200, 0x33);
}

static void grow(void)
{
	set(0, 130, 0x44);
}

static void delete(void)
{
	set(1, 0, 0);
}

/* Leave too little room in either bank size for another big variable. */
static void full_store(void)
{
	small_store();
	for (size_t i = 0; i < ASS_BANK_SIZE / BIG; i++)
		assert_int_equal(set(2, BIG, 0x55 + i), 0);
}

static void replace_by_rewrite(void)
{
	set(2, BIG, 0x57);
}

static void add_by_rewrite(void)
{
	set(3, BIG, 0x58);
}

static void ready(void)
{
	ass_owner_ready(&owner);
}

static void cut_while_writing(void **unused)
{
	cut_everywhere(small_store, add);
	cut_everywhere(small_store, grow);
	cut_everywhere(small_store, delete);
}

static void cut_while_rewriting(void **unused)
{
	cut_everywhere(full_store, replace_by_rewrite);
	cut_everywhere(full_store, add_by_rewrite);
	cut_everywhere(full_store, ready);
}

/* A first start that was cut short is finished without erasing anything. */
static void cut_while_formatting(void **unused)
{
	for (size_t cut = 1; cut <= 4; cut++) {
		for (unsigned int i = 0; i < 100; i++) {
			blank_flash(NULL);
			power_on(cut);
			ass_open(&region, &workspace);
			boot();
			memset(&now, 0, sizeof(now));
			assert_contents(&now);
			assert_int_equal(owner.bank.counter, 1);
		}
	}
}

/* The flash reports an error, but the machine stays on. */
static void failed_write(void **unused)
{
	struct contents before, found;

	for (unsigned int runtime = 0; runtime < 2; runtime++) {
		for (size_t failure = 1; failure < 10; failure++) {
			blank_flash(NULL);
			memset(&now, 0, sizeof(now));
			boot();
			small_store();
			before = now;
			if (runtime)
				ass_owner_enter_runtime(&owner);
			loses_power = false;
			power_on(failure);
			if (set(0, 130, 0x44) == ASS_STATUS_SUCCESS) {
				assert_true(cycles < failure);
				continue;
			}
			found = read_owner();
			if (!same(&found, &before)) {
				before.variable[0].size = 130;
				before.variable[0].fill = 0x44;
			}
			assert_contents(&before);

			/* Only a rewrite cleans up, and the operating system does not get one. */
			now = before;
			if (!owner.stored.clean && runtime)
				assert_int_equal(set(1, 4, 0x99),
						 ASS_STATUS_OUT_OF_RESOURCES);
			else
				assert_int_equal(set(1, 4, 0x99), ASS_STATUS_SUCCESS);
			assert_contents(&now);
			boot();
			assert_contents(&now);
		}
	}
}

static void no_rewrite_at_runtime(void **unused)
{
	struct ass_params_query query;

	memset(&now, 0, sizeof(now));
	boot();
	full_store();
	ass_owner_enter_runtime(&owner);
	power_on(0);
	assert_int_equal(set(2, BIG, 0x57), ASS_STATUS_OUT_OF_RESOURCES);
	assert_int_equal(cycles, 0);
	assert_contents(&now);

	boot();
	assert_int_equal(ass_owner_ready(&owner), ASS_STATUS_SUCCESS);
	ass_owner_enter_runtime(&owner);
	assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), ASS_STATUS_SUCCESS);
	assert_true(query.remaining_storage >= 64 * KiB);
	assert_int_equal(set(2, BIG, 0x57), ASS_STATUS_SUCCESS);
	assert_contents(&now);
}

/* The newest bank wins, also when the counter wraps. */
static void choose_bank(void **unused)
{
	static const struct {
		uint32_t counter[2];
		unsigned int index;
	} cases[] = {
		{ { 1, 2 }, 1 }, { { 3, 2 }, 0 }, { { 7, 7 }, 0 },
		{ { UINT32_MAX, 0 }, 1 }, { { 0, UINT32_MAX }, 0 },
	};
	struct ass_bank bank;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		blank_flash(NULL);
		for (unsigned int j = 0; j < 2; j++)
			efi_fv_format_bank(flash + j * ASS_BANK_SIZE, ASS_BANK_SIZE,
					   SMM_BLOCK_SIZE, cases[i].counter[j], true);
		assert_int_equal(ass_bank_find(&region, &bank), CB_SUCCESS);
		assert_int_equal(bank.index, cases[i].index);

		/* One changed bit anywhere in the header makes a bank invalid. */
		for (size_t bit = 0; bit < 96 * 8; bit++) {
			flash[bank.index * ASS_BANK_SIZE + bit / 8] ^= 1 << bit % 8;
			assert_int_equal(ass_bank_find(&region, &bank), CB_SUCCESS);
			assert_int_equal(bank.index, !cases[i].index);
			flash[!bank.index * ASS_BANK_SIZE + bit / 8] ^= 1 << bit % 8;
			assert_int_equal(ass_bank_find(&region, &bank), CB_SUCCESS);
		}
	}
}

/* Anything else in the region is replaced, unless the board refuses to. */
static void unknown_contents(void **unused)
{
	for (size_t i = 0; i < sizeof(flash); i++)
		flash[i] = random32();
	if (CONFIG(SECURITY_FAIL_CLOSED)) {
		assert_int_not_equal(ass_open(&region, &workspace), CB_SUCCESS);
		assert_int_equal(cycles, 0);
		assert_int_not_equal(start_owner(), ASS_STATUS_SUCCESS);
		return;
	}
	boot();
	memset(&now, 0, sizeof(now));
	assert_contents(&now);
}

/* Records that no writer makes are never read past the end of the bank. */
static void damaged_records(void **unused)
{
	static uint8_t good[FLASH_SIZE];

	memset(&now, 0, sizeof(now));
	boot();
	small_store();
	memcpy(good, flash, sizeof(flash));
	for (unsigned int i = 0; i < 2000; i++) {
		memcpy(flash, good, sizeof(flash));
		for (unsigned int j = 0; j <= i % 4; j++)
			flash[EFI_FV_PREFIX_SIZE + random32() % 160] = random32();
		boot();
	}
}

static uint32_t dispatch(struct ass_policy_list *policy, uint32_t command, const void *params,
			 size_t params_size, const void *name, size_t name_size,
			 uint32_t size, struct ass_mailbox *mailbox)
{
	static uint64_t copy[ASS_MAILBOX_SIZE / sizeof(uint64_t)];

	mailbox->command = command;
	mailbox->size = size;
	memcpy(mailbox->data, params, params_size);
	memcpy(mailbox->data + params_size, name, name_size);
	return ass_dispatch(&owner, policy, NULL, mailbox, copy);
}

/* The operating system may neither change nor delete the default Secure Boot keys. */
static void default_keys(void **unused)
{
	static uint64_t memory[ASS_MAILBOX_SIZE / sizeof(uint64_t)];
	static struct ass_policy_list policy;
	static const uint16_t name[] = u"KEKDefault";
	const size_t fixed = sizeof(struct ass_params_variable);
	const uint32_t size = fixed + sizeof(name);
	const struct ass_params_phase phase = { .phase = ASS_PHASE_READY_TO_BOOT };
	struct ass_mailbox *mailbox = (void *)memory;
	struct ass_params_variable params = {
		.attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
		.name_size = sizeof(name), .data_size = 4,
	};

	boot();
	memcpy(params.guid, &(EFI_GUID)EFI_GLOBAL_VARIABLE, sizeof(params.guid));
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, name,
		sizeof(name), size + 4, mailbox), ASS_STATUS_SUCCESS);
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_PHASE, &phase, sizeof(phase), name, 0,
		sizeof(phase), mailbox), ASS_STATUS_SUCCESS);
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, name,
		sizeof(name), size + 4, mailbox), ASS_STATUS_WRITE_PROTECTED);
	params.data_size = 0;
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, name,
		sizeof(name), size, mailbox), ASS_STATUS_WRITE_PROTECTED);
	params.attributes = 0;
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, name,
		sizeof(name), size, mailbox), ASS_STATUS_WRITE_PROTECTED);
}

/* Write one certificate to a key, or delete the key. The request carries no signature. */
static uint32_t change_key(enum ass_known known, uint16_t year, bool delete)
{
	static const EFI_GUID pkcs7 = EFI_CERT_TYPE_PKCS7_GUID, x509 = EFI_CERT_X509_GUID;
	/* ASS checks the DER header of a certificate, and nothing after it. */
	static const uint8_t certificate[] = { 0x30, 0x82, 0x00, 0x01, 0x00 };
	const struct ass_known_name *name = &ass_known_names[known];
	/* The time and the empty signature take 40 bytes. One signature list follows. */
	uint8_t request[40 + 28 + 16 + sizeof(certificate)] = { [2] = 1, [3] = 1 };
	const struct ass_var var = {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = request,
		.data_size = delete ? 40 : sizeof(request), .attributes = ASS_KEY_ATTRIBUTES,
	};

	write_le16(request, year);
	write_le32(request + 16, 24);
	write_le16(request + 20, 0x0200);
	write_le16(request + 22, WIN_CERT_TYPE_EFI_GUID);
	memcpy(request + 24, &pkcs7, sizeof(pkcs7));
	memcpy(request + 40, &x509, sizeof(x509));
	write_le32(request + 56, sizeof(request) - 40);
	write_le32(request + 64, 16 + sizeof(certificate));
	memcpy(request + 84, certificate, sizeof(certificate));
	return ass_owner_set(&owner, &var, false);
}

/* Only the payload can change the Secure Boot keys, and only before ReadyToBoot. */
static void unsigned_keys(void **unused)
{
	const struct ass_known_name *custom = &ass_known_names[ASS_CUSTOM_MODE];
	const uint8_t on = 1;
	struct ass_var pk;
	const struct ass_var custom_mode = {
		.guid = (const uint8_t *)&custom->guid, .name = custom->name,
		.name_size = custom->name_size, .data = &on, .data_size = 1,
		.attributes = NV_BS,
	};

	boot();
	assert_int_equal(change_key(ASS_KEK, 2024, false), ASS_STATUS_SUCCESS);
	assert_int_equal(change_key(ASS_PK, 2024, false), ASS_STATUS_SUCCESS);
	assert_true(ass_store_find_known(&owner.stored, ASS_PK, &pk));

	/* With a platform key, it takes Custom Mode. */
	assert_int_equal(change_key(ASS_DB, 2025, false), ASS_STATUS_SECURITY_VIOLATION);
	assert_int_equal(change_key(ASS_PK, 2025, true), ASS_STATUS_SECURITY_VIOLATION);
	assert_int_equal(ass_owner_set(&owner, &custom_mode, false), ASS_STATUS_SUCCESS);
	assert_int_equal(change_key(ASS_DB, 2025, false), ASS_STATUS_SUCCESS);
	assert_int_equal(change_key(ASS_PK, 2025, true), ASS_STATUS_SUCCESS);
	assert_false(ass_store_find_known(&owner.stored, ASS_PK, &pk));

	/* Setup Mode does not let the operating system in. */
	assert_int_equal(ass_owner_ready(&owner), ASS_STATUS_SUCCESS);
	power_on(0);
	assert_int_equal(change_key(ASS_PK, 2026, false), ASS_STATUS_SECURITY_VIOLATION);
	assert_int_equal(change_key(ASS_DB, 2026, true), ASS_STATUS_SECURITY_VIOLATION);
	ass_owner_enter_runtime(&owner);
	assert_int_equal(change_key(ASS_DB, 2026, true), ASS_STATUS_SECURITY_VIOLATION);
	assert_int_equal(cycles, 0);
}

static bool listed(enum ass_known known)
{
	const struct ass_known_name *name = &ass_known_names[known];
	struct ass_var var = { .guid = (const uint8_t *)&guid, .name = u"", .name_size = 2 };
	unsigned int seen = 0;

	while (!ass_owner_next(&owner, var.guid, var.name, var.name_size, &var))
		seen += var.name_size == name->name_size &&
			!memcmp(var.name, name->name, name->name_size);
	assert_true(seen <= 1);
	return seen;
}

static uint32_t set_custom_keys(uint8_t value)
{
	const struct ass_known_name *name = &ass_known_names[ASS_CUSTOM_KEYS];
	const struct ass_var var = {
		.guid = (const uint8_t *)&name->guid, .name = name->name,
		.name_size = name->name_size, .data = &value, .data_size = 1,
		.attributes = NV_BS,
	};

	return ass_owner_set(&owner, &var, false);
}

static bool stored(enum ass_known known)
{
	struct ass_var var;

	return ass_store_find_known(&owner.stored, known, &var);
}

/* The keys from CBFS serve until the payload changes one, and come back on a reset. */
static void cbfs_keys_until_changed(void **unused)
{
	/* The certificate that change_key() enrols, with a different owner. */
	static const uint8_t pk[] = {
		0xa1, 0x59, 0xc0, 0xa5, 0xe4, 0x94, 0xa7, 0x4a, 0x87, 0xb5, 0xab, 0x15,
		0x5c, 0x2b, 0xf0, 0x72, 49, 0, 0, 0, 0, 0, 0, 0, 21, 0, 0, 0,
		[28] = 0x77, [44] = 0x30, 0x82, 0x00, 0x01, 0x00,
	};
	uint8_t other[sizeof(pk)];
	const uint8_t on = 1;
	const struct ass_known_name *custom = &ass_known_names[ASS_CUSTOM_MODE];
	const struct ass_var custom_mode = {
		.guid = (const uint8_t *)&custom->guid, .name = custom->name,
		.name_size = custom->name_size, .data = &on, .data_size = 1,
		.attributes = NV_BS,
	};
	static const EFI_GUID pkcs7 = EFI_CERT_TYPE_PKCS7_GUID;
	uint8_t request[40 + sizeof(pk)];
	const struct ass_known_name *kek = &ass_known_names[ASS_KEK];
	const struct ass_var same_kek = {
		.guid = (const uint8_t *)&kek->guid, .name = kek->name,
		.name_size = kek->name_size, .data = request, .data_size = sizeof(request),
		.attributes = ASS_KEY_ATTRIBUTES,
	};
	struct ass_var var;

	cbfs_keys[ASS_PK] = (struct ass_span) { pk, sizeof(pk) };
	cbfs_keys[ASS_KEK] = cbfs_keys[ASS_PK];
	boot();
	assert_int_equal(ass_owner_get(&owner, &ass_known_names[ASS_PK].guid, u"PK", 6, &var),
			 ASS_STATUS_SUCCESS);
	assert_true(var.data_size == sizeof(pk) && !memcmp(var.data, pk, sizeof(pk)));
	assert_int_equal(ass_owner_get(&owner, &ass_known_names[ASS_VENDOR_KEYS].guid,
				       u"VendorKeys", 22, &var), ASS_STATUS_SUCCESS);
	assert_int_equal(*(const uint8_t *)var.data, 1);
	assert_true(listed(ASS_PK) && listed(ASS_KEK) && !listed(ASS_DB));
	assert_false(stored(ASS_PK));
	/* The payload decides whether Secure Boot starts on. */
	assert_false(ass_store_find_known(&owner.stored, ASS_SECURE_BOOT_ENABLE, &var));
	assert_int_equal(ass_owner_ready(&owner), ASS_STATUS_SUCCESS);
	assert_int_equal(change_key(ASS_DB, 2025, false), ASS_STATUS_SECURITY_VIOLATION);

	/* Writing the key that CBFS holds changes nothing, and the keys stay in CBFS. */
	boot();
	assert_int_equal(ass_owner_set(&owner, &custom_mode, false), ASS_STATUS_SUCCESS);
	memset(request, 0, 40);
	write_le32(request + 16, 24);
	write_le16(request + 20, 0x0200);
	write_le16(request + 22, WIN_CERT_TYPE_EFI_GUID);
	memcpy(request + 24, &pkcs7, sizeof(pkcs7));
	memcpy(request + 40, pk, sizeof(pk));
	assert_int_equal(ass_owner_set(&owner, &same_kek, false), ASS_STATUS_SUCCESS);
	assert_false(stored(ASS_PK) || stored(ASS_KEK));

	/* Changing one key stores them all. */
	assert_int_equal(change_key(ASS_DB, 2025, false), ASS_STATUS_SUCCESS);
	boot();
	assert_true(stored(ASS_PK) && stored(ASS_KEK) && stored(ASS_DB));
	assert_true(listed(ASS_DB));

	/* A reset drops them. */
	assert_int_equal(set_custom_keys(0), ASS_STATUS_SUCCESS);
	boot();
	assert_false(stored(ASS_PK) || stored(ASS_KEK) || stored(ASS_DB));
	assert_true(listed(ASS_PK) && !listed(ASS_DB));

	/* Older firmware enrolled the same platform key: the keys from CBFS take over. */
	cbfs_keys[ASS_PK].size = 0;
	blank_flash(NULL);
	boot();
	assert_int_equal(change_key(ASS_PK, 2024, false), ASS_STATUS_SUCCESS);
	cbfs_keys[ASS_PK].size = sizeof(pk);
	boot();
	assert_false(stored(ASS_PK));

	/* A certificate that CBFS holds in db may be in KEK in the store. */
	cbfs_keys[ASS_PK].size = 0;
	cbfs_keys[ASS_KEK].size = 0;
	cbfs_keys[ASS_DB] = (struct ass_span) { pk, sizeof(pk) };
	blank_flash(NULL);
	boot();
	assert_int_equal(change_key(ASS_KEK, 2024, false), ASS_STATUS_SUCCESS);
	assert_int_equal(change_key(ASS_PK, 2024, false), ASS_STATUS_SUCCESS);
	cbfs_keys[ASS_PK].size = sizeof(pk);
	boot();
	assert_false(stored(ASS_PK) || stored(ASS_KEK));

	/* One in db that CBFS holds only in KEK keeps them all. */
	cbfs_keys[ASS_PK].size = 0;
	cbfs_keys[ASS_DB].size = 0;
	blank_flash(NULL);
	boot();
	assert_int_equal(change_key(ASS_DB, 2024, false), ASS_STATUS_SUCCESS);
	assert_int_equal(change_key(ASS_PK, 2024, false), ASS_STATUS_SUCCESS);
	cbfs_keys[ASS_KEK] = (struct ass_span) { pk, sizeof(pk) };
	cbfs_keys[ASS_PK].size = sizeof(pk);
	boot();
	assert_true(stored(ASS_PK) && stored(ASS_DB));

	/* So does a different platform key. */
	memcpy(other, pk, sizeof(pk));
	other[sizeof(other) - 1] = 1;
	cbfs_keys[ASS_PK] = (struct ass_span) { other, sizeof(other) };
	blank_flash(NULL);
	cbfs_keys[ASS_PK].size = 0;
	boot();
	assert_int_equal(change_key(ASS_PK, 2024, false), ASS_STATUS_SUCCESS);
	cbfs_keys[ASS_PK].size = sizeof(other);
	boot();
	assert_true(stored(ASS_PK));
	assert_int_equal(set_custom_keys(0), ASS_STATUS_SUCCESS);
	assert_false(stored(ASS_PK));

	/* Firmware without the keys deletes CustomKeys. */
	memset(cbfs_keys, 0, sizeof(cbfs_keys));
	boot();
	assert_false(ass_store_find_known(&owner.stored, ASS_CUSTOM_KEYS, &var));
}

/* Firmware may make a variable read-only, but only before ReadyToBoot. */
static void policies(void **unused)
{
	static uint64_t memory[ASS_MAILBOX_SIZE / sizeof(uint64_t)];
	static struct ass_policy_list policy;
	const size_t fixed = sizeof(struct ass_params_variable);
	const uint32_t size = fixed + sizeof(names[0]) + 4;
	const struct ass_params_phase phase = { .phase = ASS_PHASE_READY_TO_BOOT };
	struct ass_mailbox *mailbox = (void *)memory;
	struct ass_params_variable params = {
		.attributes = NV_BS_RT, .name_size = sizeof(names[0]), .data_size = 4,
	};
	struct ass_params_policy lock = {
		.name_size = sizeof(names[0]), .lock = ASS_POLICY_LOCK_NOW,
	};

	boot();
	memcpy(params.guid, &guid, sizeof(guid));
	memcpy(lock.guid, &guid, sizeof(guid));
	assert_int_equal(dispatch(&policy, ASS_CMD_ADD_POLICY, &lock, sizeof(lock), names[0],
		sizeof(names[0]), sizeof(lock) + sizeof(names[0]), mailbox), ASS_STATUS_SUCCESS);
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, names[0],
		sizeof(names[0]), size, mailbox), ASS_STATUS_WRITE_PROTECTED);
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, names[1],
		sizeof(names[1]), size, mailbox), ASS_STATUS_SUCCESS);

	assert_int_equal(dispatch(&policy, ASS_CMD_SET_PHASE, &phase, sizeof(phase), names[0], 0,
		sizeof(phase), mailbox), ASS_STATUS_SUCCESS);
	assert_true(ass_status_error(dispatch(&policy, ASS_CMD_ADD_POLICY, &lock, sizeof(lock),
		names[1], sizeof(names[1]), sizeof(lock) + sizeof(names[1]), mailbox)));
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, names[0],
		sizeof(names[0]), size, mailbox), ASS_STATUS_WRITE_PROTECTED);
}

/* The operating system writes the mailbox, so no size in it can be trusted. */
static void hostile_mailbox(void **unused)
{
	static uint64_t memory[ASS_MAILBOX_SIZE / sizeof(uint64_t)];
	static struct ass_policy_list policy;
	struct ass_mailbox *mailbox = (void *)memory;
	const size_t fixed = sizeof(struct ass_params_variable);
	struct ass_params_variable params = {
		.attributes = NV_BS_RT, .name_size = sizeof(names[0]), .data_size = 4,
	};

	memset(&now, 0, sizeof(now));
	boot();
	memcpy(params.guid, &guid, sizeof(guid));
	const uint32_t size = fixed + sizeof(names[0]) + 4;

	for (uint32_t sent = 0; sent < size; sent++)
		assert_true(ass_status_error(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params,
			fixed, names[0], sizeof(names[0]), sent, mailbox)));
	assert_true(ass_status_error(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed,
		names[0], sizeof(names[0]), UINT32_MAX, mailbox)));
	params.data_size = UINT32_MAX;
	assert_true(ass_status_error(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed,
		names[0], sizeof(names[0]), size, mailbox)));
	params.data_size = 4;
	params.name_size = UINT32_MAX - fixed - 3;
	assert_true(ass_status_error(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed,
		names[0], sizeof(names[0]), size, mailbox)));
	assert_contents(&now);

	params.name_size = sizeof(names[0]);
	assert_int_equal(dispatch(&policy, ASS_CMD_SET_VARIABLE, &params, fixed, names[0],
		sizeof(names[0]), size, mailbox), ASS_STATUS_SUCCESS);
	params.data_size = 3;
	assert_int_equal(dispatch(&policy, ASS_CMD_GET_VARIABLE, &params, fixed, names[0],
		sizeof(names[0]), fixed + sizeof(names[0]), mailbox),
		ASS_STATUS_BUFFER_TOO_SMALL);
	assert_int_equal(((struct ass_params_variable *)mailbox->data)->data_size, 4);

	for (unsigned int i = 0; i < 20000; i++) {
		for (size_t j = 0; j < 16; j++)
			((uint32_t *)memory)[j] = random32() >> random32() % 32;
		ass_dispatch(&owner, &policy, NULL, mailbox, workspace.banks[0]);
	}
}

static bool ranges_on, store_lock_fails, seal_fails, store_lock, sealed;
static size_t cycles_at_lock;
static jmp_buf reset;

bool ass_soc_ranges_active(void)
{
	return ranges_on;
}

bool ass_soc_lock_store(void)
{
	if (!store_lock)
		cycles_at_lock = cycles;
	store_lock = !store_lock_fails;
	return store_lock;
}

bool ass_soc_seal_flash(void)
{
	sealed = store_lock && !seal_fails;
	return sealed;
}

__noreturn void ass_soc_reset(void)
{
	longjmp(reset, 1);
}

static struct ass_policy_list locked_names;

static uint32_t enter(uint32_t phase)
{
	static uint64_t memory[ASS_MAILBOX_SIZE / sizeof(uint64_t)];
	const struct ass_params_phase params = { .phase = phase };

	return dispatch(&locked_names, ASS_CMD_SET_PHASE, &params, sizeof(params), names[0], 0,
			sizeof(params), (void *)memory);
}

#if CONFIG(ASS_FLASH_RANGES)
static struct ass_replay_workspace replay_workspace;
static enum ass_replay_result replay_result;
#endif

static void boot_with_ranges(bool on, bool store_fails, bool last_fails)
{
	ranges_on = on;
	store_lock_fails = store_fails;
	seal_fails = last_fails;
	store_lock = sealed = false;
	power_on(0);
	assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
#if CONFIG(ASS_FLASH_RANGES)
	replay_result = ass_replay(&region, windows, &replay_workspace);
#endif
	boot();
#if CONFIG(ASS_FLASH_RANGES)
	owner.defer_writes = !replay_workspace.recovered;
#endif
}

static void firmware_runtime_options(void **unused)
{
	static uint64_t memory[ASS_MAILBOX_SIZE / sizeof(uint64_t)];
	struct {
		struct ass_params_variable params;
		uint16_t name[sizeof(u"BootOnly") / sizeof(uint16_t)];
		uint32_t value;
	} __packed request = {
		.params = { .attributes = NV_BS, .name_size = sizeof(u"BootOnly"),
			    .data_size = sizeof(uint32_t) },
		.name = u"BootOnly",
		.value = 1,
	};
	uint32_t value = 2;

	locked_names.count = 0;
	boot_with_ranges(true, false, false);
	memcpy(request.params.guid, &efi_coreboot_nv_data_guid, sizeof(request.params.guid));
	assert_int_equal(dispatch(&locked_names, ASS_CMD_SET_VARIABLE, &request, sizeof(request),
				  names[0], 0, sizeof(request), (void *)memory), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	assert_int_equal(ass_option(&owner, &locked_names, "BootOnly", &value, true), CB_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);

	const size_t before = cycles;

	/* The system can forge a change in a window, so a replay refuses this one. */
	const uint32_t expected = CONFIG(ASS_FLASH_RANGES) ? 2 : 3;

	value = 3;
	assert_int_equal(ass_option(&owner, &locked_names, "BootOnly", &value, true),
			 CONFIG(ASS_FLASH_RANGES) ? CB_EFI_ACCESS_ERROR : CB_SUCCESS);
	assert_true(CONFIG(ASS_FLASH_RANGES) ? cycles == before : cycles > before);
	assert_int_equal(ass_option(&owner, &locked_names, "BootOnly", &value, false), CB_SUCCESS);
	assert_int_equal(value, expected);
	value = 4;
	assert_int_equal(ass_option(&owner, &locked_names, "Runtime", &value, true), CB_SUCCESS);

	boot_with_ranges(true, false, false);
	assert_int_equal(ass_option(&owner, &locked_names, "BootOnly", &value, false), CB_SUCCESS);
	assert_int_equal(value, expected);
	assert_int_equal(ass_option(&owner, &locked_names, "Runtime", &value, false), CB_SUCCESS);
	assert_int_equal(value, 4);
}

#if CONFIG(ASS_FLASH_RANGES)
static void store_copy(uint8_t *copy)
{
	memcpy(copy, flash, FMAP_SECTION_SMMSTORE_SIZE);
}

static bool same_as_owner(void)
{
	const struct contents contents = read_owner();

	return same(&contents, &now);
}

/*
 * ReadyToBoot locks the store. ExitBootServices locks the boot window and seals
 * the SPI controller. The runtime window remains writable.
 */
static void lock_with_phases(void **unused)
{
	static uint8_t before[FMAP_SECTION_SMMSTORE_SIZE], after[sizeof(before)];
	struct ass_params_query query;

	memset(&now, 0, sizeof(now));
	boot_with_ranges(true, false, false);
	full_store();
	power_on(0);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	assert_true(store_lock && !sealed);
	assert_true(cycles_at_lock > 0);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), 0);
	assert_int_equal(cycles, cycles_at_lock);

	/* Changes go to the window and are read back. The store stays as it was. */
	store_copy(before);
	assert_int_equal(set(0, 5, 0x11), ASS_STATUS_SUCCESS);
	assert_int_equal(set(1, 0, 0), ASS_STATUS_SUCCESS);
	assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), ASS_STATUS_SUCCESS);
	assert_true(query.remaining_storage > 0 && query.remaining_storage < 64 * KiB);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
	assert_true(sealed);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), 0);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), 0);
	assert_true(owner.runtime);
	assert_int_equal(set(0, 6, 0x12), ASS_STATUS_SUCCESS);
	assert_int_equal(set(3, 7, 0x13), ASS_STATUS_SUCCESS);
	assert_true(same_as_owner());
	store_copy(after);
	assert_memory_equal(before, after, sizeof(before));

	/* The next boot has them in the store, and both windows are free again. */
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_CHANGED);
	assert_contents(&now);
	assert_int_equal(set(0, 5, 0x11), ASS_STATUS_SUCCESS);
	assert_contents(&now);
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_NOTHING);
	assert_contents(&now);
}

static void lock_without_ready_to_boot(void **unused)
{
	boot_with_ranges(true, false, false);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
	assert_true(store_lock && sealed);
}

/* ReadyToBoot reports a failed lock, and the operating system never starts with one. */
static void failed_locks(void **unused)
{
	boot_with_ranges(true, true, false);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_DEVICE_ERROR);
	store_lock_fails = false;
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_DEVICE_ERROR);
	assert_false(store_lock);
	if (!setjmp(reset)) {
		enter(ASS_PHASE_RUNTIME);
		fail_msg("ran on with an open store");
	}
	boot_with_ranges(true, false, true);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	if (!setjmp(reset)) {
		enter(ASS_PHASE_RUNTIME);
		fail_msg("ran on with an open flash controller");
	}
}

#endif

/* Without the ranges, SMM protects the store and keeps writing it. */
static void no_ranges(void **unused)
{
	memset(&now, 0, sizeof(now));
	boot_with_ranges(false, false, false);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
	assert_false(store_lock || sealed);
	assert_int_equal(set(0, 5, 0x11), ASS_STATUS_SUCCESS);
	assert_contents(&now);
}

static void deferred_saves(void **unused)
{
	const uint32_t value = 7;
	const struct ass_var temporary = {
		.guid = (const uint8_t *)&guid, .name = names[1], .name_size = sizeof(names[1]),
		.data = &value, .data_size = sizeof(value), .attributes = VARIABLE_ATTRIBUTE_BS_RT,
	};
	struct ass_params_query query;
	struct ass_var var;
	uint32_t option = value;

	locked_names.count = 0;
	store_lock = sealed = false;
	memset(&now, 0, sizeof(now));
	boot();
	assert_int_equal(set(0, 5, 0x11), ASS_STATUS_SUCCESS);
	owner.defer_writes = true;
	assert_int_equal(set(0, 5, 0x11), ASS_STATUS_DEVICE_ERROR);
	assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), ASS_STATUS_SUCCESS);
	assert_int_equal(query.remaining_storage, 0);
	assert_int_equal(query.maximum_variable, 0);
	assert_int_equal(set(2, 5, 0x22), ASS_STATUS_DEVICE_ERROR);
	assert_int_equal(ass_option(&owner, &locked_names, "Example", &option, true),
			 CB_EFI_ACCESS_ERROR);
	assert_contents(&now);
	assert_int_equal(ass_owner_query(&owner, VARIABLE_ATTRIBUTE_BS_RT, &query),
			 ASS_STATUS_SUCCESS);
	assert_true(query.remaining_storage > 0);
	assert_int_equal(ass_owner_set(&owner, &temporary, false), ASS_STATUS_SUCCESS);
	assert_int_equal(ass_owner_next(&owner, &guid, names[0], sizeof(names[0]), &var),
			 ASS_STATUS_SUCCESS);
	assert_memory_equal(var.name, names[1], sizeof(names[1]));

	ranges_on = CONFIG(ASS_FLASH_RANGES);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
	assert_int_equal(sealed, ranges_on);
	assert_int_equal(set(0, 0, 0), ASS_STATUS_DEVICE_ERROR);

	boot();
	assert_contents(&now);
	assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), ASS_STATUS_SUCCESS);
	assert_true(query.remaining_storage > 0);
	assert_int_equal(set(0, 0, 0), ASS_STATUS_SUCCESS);
	assert_int_equal(set(2, 5, 0x22), ASS_STATUS_SUCCESS);
}

#if CONFIG(ASS_FLASH_RANGES)
/* Start the operating system on a store with two variables. */
static void start_system(void)
{
	blank_flash(NULL);
	memset(&now, 0, sizeof(now));
	memset(&locked_names, 0, sizeof(locked_names));
	boot_with_ranges(true, false, false);
	small_store();
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	assert_int_equal(set(0, 20, 0x21), ASS_STATUS_SUCCESS);
	assert_int_equal(set(3, 9, 0x22), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
}

/* Power fails while a change is added: the next boot has all of it or none. */
static void cut_while_adding(void **unused)
{
	size_t last = SIZE_MAX;

	for (size_t cut = 1; cut <= last; cut++) {
		for (unsigned int i = 0; i < 20; i++) {
			struct contents before, after;

			start_system();
			before = after = now;
			after.variable[1].size = 700;
			after.variable[1].fill = 0x33;
			power_on(cut);
			if (set(1, 700, 0x33) == ASS_STATUS_SUCCESS)
				last = cut - 1;
			boot_with_ranges(true, false, false);
			now = read_owner();
			assert_true(same(&now, &after) || (cut <= last && same(&now, &before)));
			assert_contents(&now);
		}
	}
	assert_true(last > 3);
}

/* Power fails while the changes are replayed: the boot after that has all of them. */
static void cut_while_replaying(void **unused)
{
	static uint8_t saved[FLASH_SIZE];
	size_t last;

	start_system();
	assert_int_equal(set(0, 30, 0x41), ASS_STATUS_SUCCESS);
	assert_int_equal(set(1, 0, 0), ASS_STATUS_SUCCESS);
	/* Enough to fill several blocks of the window */
	for (unsigned int i = 0; i < 3; i++)
		assert_int_equal(set(2, 6000, 0x42 + i), ASS_STATUS_SUCCESS);
	memcpy(saved, flash, sizeof(flash));
	power_on(0);
	assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
	power_on(0);
	ass_replay(&region, windows, &replay_workspace);
	last = cycles;

	for (size_t cut = 1; cut <= last; cut++) {
		/* Three failures would use up the tries. */
		for (unsigned int again = 0; again < 20; again++) {
			memcpy(flash, saved, sizeof(flash));
			for (unsigned int i = 0; i < again % 2; i++) {
				power_on(1 + random32() % last);
				if (ass_open(&region, &workspace) == CB_SUCCESS)
					ass_replay(&region, windows, &replay_workspace);
			}
			power_on(0);
			assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
			power_on(cut);
			ass_replay(&region, windows, &replay_workspace);
			boot_with_ranges(true, false, false);
			assert_contents(&now);
			assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
			assert_true(ass_window_free(&owner.windows[ASS_BOOT_WINDOW]) &&
				    ass_window_free(&owner.windows[ASS_RUNTIME_WINDOW]));
		}
	}
}

/* Write a record that only the system's own driver would write. */
static uint32_t forge(unsigned int window, const void *vendor, const uint16_t *name,
		      size_t name_size, uint32_t attributes, const void *data, size_t size)
{
	const struct ass_var var = {
		.guid = vendor, .name = name, .name_size = name_size, .data = data,
		.data_size = size, .attributes = attributes,
	};

	return ass_window_add(&owner.windows[window], &var);
}

static bool in_store(const void *vendor, const uint16_t *name, size_t name_size, uint8_t value)
{
	struct ass_var var;

	return ass_store_find(&owner.stored, vendor, name, name_size, &var) &&
		var.data_size == 1 && *(const uint8_t *)var.data == value;
}

/* The payload's driver takes the runtime window over. SMM then only keeps its own options. */
static void window_handed_over(void **unused)
{
	static const uint16_t name[] = u"Driver";
	static uint8_t before[ASS_RUNTIME_WINDOW_SIZE];
	const uint8_t *const window = flash + ASS_RUNTIME_WINDOW_START;
	const uint8_t one = 1;
	uint32_t value = 7;

	/* Not before the operating system starts, nor once SMM has used the window */
	memset(&locked_names, 0, sizeof(locked_names));
	blank_flash(NULL);
	boot_with_ranges(true, false, false);
	assert_int_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_WRITE_PROTECTED);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_WRITE_PROTECTED);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
	assert_int_equal(set(0, 5, 0x11), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_WRITE_PROTECTED);
	assert_int_equal(set(0, 6, 0x11), ASS_STATUS_SUCCESS);

	/* Nor without ranges */
	boot_with_ranges(false, false, false);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_WRITE_PROTECTED);

	start_system();
	assert_int_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_WRITE_PROTECTED);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_WRITE_PROTECTED);
	memcpy(before, window, sizeof(before));
	assert_int_equal(ass_option(&owner, &locked_names, "Hotkey", &value, true), CB_SUCCESS);
	assert_memory_equal(before, window, sizeof(before));
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, &guid, name, sizeof(name), NV_BS_RT, &one, 1),
			 ASS_STATUS_SUCCESS);

	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_CHANGED);
	assert_true(in_store(&guid, name, sizeof(name), 1));
	value = 0;
	assert_int_equal(ass_option(&owner, &locked_names, "Hotkey", &value, false), CB_SUCCESS);
	assert_int_equal(value, 7);
}

/* The replay refuses what the running service would, whoever wrote the record. */
static void forged_changes(void **unused)
{
	static const uint16_t boot_only[] = u"BootOnly", allowed[] = u"Allowed";
	const struct ass_known_name *overwrite = &ass_known_names[ASS_MOR];
	struct ass_params_policy lock = {
		.name_size = sizeof(names[1]), .lock = ASS_POLICY_LOCK_NOW,
	};
	uint8_t request[sizeof(lock) + sizeof(names[1])];
	const uint8_t zero = 0, one = 1, two = 2;
	const struct ass_var stays = {
		.guid = (const uint8_t *)&guid, .name = boot_only,
		.name_size = sizeof(boot_only), .data = &one, .data_size = 1,
		.attributes = NV_BS,
	};

	memset(&now, 0, sizeof(now));
	memset(&locked_names, 0, sizeof(locked_names));
	memcpy(lock.guid, &guid, sizeof(guid));
	memcpy(request, &lock, sizeof(lock));
	memcpy(request + sizeof(lock), names[1], sizeof(names[1]));
	boot_with_ranges(true, false, false);
	small_store();
	assert_int_equal(ass_owner_set(&owner, &stays, false), ASS_STATUS_SUCCESS);
	assert_int_equal(ass_policy_add(&locked_names, request, sizeof(request)),
			 ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);

	for (unsigned int window = 0; window < ASS_WINDOWS; window++) {
		for (enum ass_known i = 0; i < ASS_UNKNOWN; i++) {
			const struct ass_known_name *name = &ass_known_names[i];

			if (i == ASS_MOR)
				continue;
			assert_int_equal(forge(window, &name->guid, name->name, name->name_size,
				ass_is_key(i) ? ASS_KEY_ATTRIBUTES : NV_BS_RT, &two, 1), 0);
			assert_int_equal(forge(window, &name->guid, name->name, name->name_size,
				NV_BS, &one, 1), 0);
			assert_int_equal(forge(window, &name->guid, name->name, name->name_size,
				0, NULL, 0), 0);
		}
		/* A variable that firmware locked, then the overwrite request */
		assert_int_equal(forge(window, &guid, names[1], sizeof(names[1]), NV_BS_RT, &two,
			1), 0);
		assert_int_equal(forge(window, &overwrite->guid, overwrite->name,
				       overwrite->name_size, NV_BS_RT, &one, 1), 0);
		assert_int_equal(forge(window, &overwrite->guid, overwrite->name,
				       overwrite->name_size, NV_BS_RT, &zero, 1), 0);
		assert_int_equal(forge(window, &guid, allowed, sizeof(allowed), NV_BS_RT, &two,
			1), 0);
	}
	/* A boot loader may change this one, the operating system may not. */
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, &guid, boot_only, sizeof(boot_only), NV_BS,
		&two, 1), 0);
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, &guid, boot_only, sizeof(boot_only), 0, NULL,
		0), 0);

	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_CHANGED);
	assert_contents(&now);
	assert_true(in_store(&guid, boot_only, sizeof(boot_only), 1));
	assert_true(in_store(&guid, allowed, sizeof(allowed), 2));
	assert_true(in_store(&overwrite->guid, overwrite->name, overwrite->name_size, 1));
	for (enum ass_known i = 0; i < ASS_UNKNOWN; i++)
		if (i != ASS_MOR && i != ASS_LOCKED_NAMES)
			assert_false(stored(i));

	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	assert_int_equal(forge(ASS_BOOT_WINDOW, &guid, boot_only, sizeof(boot_only), NV_BS, &two,
		1), 0);
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, &efi_coreboot_nv_data_guid, allowed,
		sizeof(allowed), NV_BS_RT, &two, 1), 0);
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_OPTIONS);
	assert_true(in_store(&guid, boot_only, sizeof(boot_only), 2));
}

/* Without the list of locked variables, the changes are dropped. */
static void unknown_locks(void **unused)
{
	struct ass_var var;

	start_system();
	assert_int_equal(set(0, 30, 0x41), ASS_STATUS_SUCCESS);
	assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
	assert_int_equal(start_owner(), ASS_STATUS_SUCCESS);
	assert_true(ass_store_find_known(&owner.stored, ASS_LOCKED_NAMES, &var));
	flash[owner.bank.index * ASS_BANK_SIZE + var.offset + offsetof(VARIABLE_HEADER, State)] =
		VAR_ADDED & VAR_DELETED;
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_NOTHING);
	now = (struct contents) { { { 10, 0x11 }, { 300, 0x22 } } };
	assert_contents(&now);
}

/* A replay that never finishes is given up, and the store stays as it was. */
static void endless_replay(void **unused)
{
	start_system();
	now = (struct contents) { { { 10, 0x11 }, { 300, 0x22 } } };
	for (unsigned int i = 0; i < 3; i++) {
		assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
		/* One cycle to count the try, then the bank fails. */
		power_on(2);
		assert_int_equal(ass_replay(&region, windows, &replay_workspace),
				 ASS_REPLAY_NOTHING);
		power_on(0);
	}
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_NOTHING);
	assert_contents(&now);
}

/* The system can use up the tries of its own window. That must not drop the others. */
static void endless_window(void **unused)
{
	struct ass_window_header *header = (void *)(flash + ASS_RUNTIME_WINDOW_START);

	start_system();
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, &guid, names[2], sizeof(names[2]), NV_BS_RT,
			       buffer, 20), 0);
	header->tries = 0;
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_CHANGED);
	assert_contents(&now);
	assert_int_equal(header->tries, 0xffffffff);
}

/* The flash fails while the machine stays on. No later change may be lost without an error. */
static void failed_window(void **unused)
{
	for (size_t failure = 1; failure < 12; failure++) {
		struct contents before;

		start_system();
		loses_power = false;
		power_on(failure);
		before = now;
		if (set(1, 200, 0x51) != ASS_STATUS_SUCCESS) {
			assert_true(same_as_owner());
			assert_int_not_equal(set(0, 3, 0x52), ASS_STATUS_SUCCESS);
			boot_with_ranges(true, false, false);
			now = read_owner();
			if (!same(&now, &before)) {
				before.variable[1].size = 200;
				before.variable[1].fill = 0x51;
			}
			assert_contents(&before);
			continue;
		}
		assert_int_equal(set(0, 3, 0x52), ASS_STATUS_SUCCESS);
		boot_with_ranges(true, false, false);
		assert_contents(&now);
	}
}

/* Each write arrives but reports an error. What is then called saved must be there. */
static void unsure_save(void **unused)
{
	for (size_t failure = 1; failure < 12; failure++) {
		struct contents before;

		start_system();
		before = now;
		loses_power = false;
		keeps_failing = true;
		power_on(failure);
		if (set(1, 200, 0x51) == ASS_STATUS_SUCCESS)
			break;
		assert_int_not_equal(set(1, 300, 0x22), ASS_STATUS_SUCCESS);
		assert_int_equal(set(2, 0, 0), ASS_STATUS_DEVICE_ERROR);
		assert_int_not_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_SUCCESS);
		boot_with_ranges(true, false, false);
		now = read_owner();
		if (!same(&now, &before)) {
			before.variable[1].size = 200;
			before.variable[1].fill = 0x51;
		}
		assert_contents(&before);
	}
}

static uint32_t option(unsigned int window, uint8_t value)
{
	static const uint16_t name[] = u"Early";

	return forge(window, &efi_coreboot_nv_data_guid, name, sizeof(name), NV_BS_RT, &value, 1);
}

/* A change that was taken back costs no write and no restart. */
static void undone_changes(void **unused)
{
	uint32_t counter;

	start_system();
	assert_int_equal(option(ASS_RUNTIME_WINDOW, 1), 0);
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_OPTIONS);
	counter = owner.bank.counter;

	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), 0);
	counter = owner.bank.counter;
	assert_int_equal(option(ASS_RUNTIME_WINDOW, 2), 0);
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, &guid, names[2], sizeof(names[2]), NV_BS_RT,
			       buffer, 20), 0);
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, &guid, names[2], sizeof(names[2]), 0, NULL,
			       0), 0);
	assert_int_equal(option(ASS_RUNTIME_WINDOW, 1), 0);
	boot_with_ranges(true, false, false);
	assert_int_equal(replay_result, ASS_REPLAY_NOTHING);
	assert_true(replay_workspace.recovered);
	assert_int_equal(owner.bank.counter, counter);
	assert_contents(&now);
}

/* Once the store has a new early option, coreboot must restart, whatever fails after that. */
static void failed_replay(void **unused)
{
	static const uint16_t name[] = u"Early";
	size_t last = SIZE_MAX;
	unsigned int unfinished = 0;

	for (size_t failure = 1; failure <= last; failure++) {
		bool replaced;

		start_system();
		assert_int_equal(option(ASS_RUNTIME_WINDOW, 1), 0);
		assert_int_equal(ass_open(&region, &workspace), CB_SUCCESS);
		loses_power = false;
		power_on(failure);
		replay_result = ass_replay(&region, windows, &replay_workspace);
		if (cycles < failure)
			last = failure;
		boot();
		replaced = in_store(&efi_coreboot_nv_data_guid, name, sizeof(name), 1);
		assert_int_equal(replay_result, replaced ? ASS_REPLAY_OPTIONS :
							  ASS_REPLAY_NOTHING);
		unfinished += replaced && !replay_workspace.recovered;
		boot_with_ranges(true, false, false);
		assert_int_equal(replay_result, replaced ? ASS_REPLAY_NOTHING :
							  ASS_REPLAY_OPTIONS);
		assert_true(replay_workspace.recovered);
		assert_true(in_store(&efi_coreboot_nv_data_guid, name, sizeof(name), 1));
		assert_contents(&now);
	}
	assert_true(unfinished > 0);
}

/* The bytes that Documentation/drivers/efi_variable_service.md describes */
static void window_format(void **unused)
{
	static const uint8_t change[] = {
		0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
		0x07, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
		0x03, 0x00, 0x00, 0x00, 0x41, 0x00, 0x00, 0x00,
		0x5a, 0x5b, 0x5c,
	};
	static const uint8_t records[] = {
		0x41, 0x53, 0x57, 0x32, 0xff, 0xff, 0xff, 0xff,
		0x00, 0x10, 0x00, 0x00, 0x23, 0x00, 0x00, 0x00,
		0xdb, 0x9c, 0xed, 0x39, 0x33, 0xbf, 0xf5, 0xf8,
		0x00, 0x00, 0x00, 0x00,
	};
	static const uint8_t vendor[16] = {
		0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
		0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
	};
	static const uint16_t name[] = u"A";
	const uint8_t data[] = { 0x5a, 0x5b, 0x5c };

	start_system();
	assert_int_equal(forge(ASS_RUNTIME_WINDOW, vendor, name, sizeof(name), NV_BS_RT, data,
			       sizeof(data)), 0);
	assert_memory_equal(flash + ASS_RUNTIME_WINDOW_START, records, sizeof(records));
	assert_memory_equal(flash + ASS_RUNTIME_WINDOW_START + SMM_BLOCK_SIZE, change,
			    sizeof(change));
}

/* Fill the window and the store: what was accepted is there after the next boot. */
static void full_window(void **unused)
{
	unsigned int accepted = 0;

	start_system();
	for (unsigned int i = 0; i < 100; i++)
		accepted += set(i % 3, 900 + i, 1 + i) == ASS_STATUS_SUCCESS;
	assert_true(accepted > 30 && accepted < 100);
	assert_true(same_as_owner());
	boot_with_ranges(true, false, false);
	assert_contents(&now);

	blank_flash(NULL);
	memset(&now, 0, sizeof(now));
	boot_with_ranges(true, false, false);
	full_store();
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
	assert_int_equal(set(0, BIG, 0x61), ASS_STATUS_SUCCESS);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), ASS_STATUS_SUCCESS);
	assert_int_equal(set(2, 40000, 0x62), ASS_STATUS_SUCCESS);
	assert_int_equal(set(1, 40000, 0x63), ASS_STATUS_OUT_OF_RESOURCES);
	boot_with_ranges(true, false, false);
	assert_contents(&now);

	/* The store has less room than the window. */
	struct ass_params_query query;
	struct ass_var extra = {
		.guid = (const uint8_t *)&guid, .name = u"Extra", .name_size = sizeof(u"Extra"),
		.data = buffer, .attributes = NV_BS_RT,
	};

	for (size_t i = 0; i < VARIABLES; i++)
		assert_int_equal(set(i, 60000, 0x64 + i), 0);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), 0);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), 0);
	assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), 0);
	assert_true(query.maximum_variable < ASS_RUNTIME_WINDOW_SIZE / 2);
	extra.data_size = query.maximum_variable - extra.name_size + 4;
	assert_int_equal(ass_owner_set(&owner, &extra, false), ASS_STATUS_OUT_OF_RESOURCES);
	extra.data_size -= 4;
	assert_int_equal(ass_owner_set(&owner, &extra, false), 0);
	boot_with_ranges(true, false, false);
	assert_contents(&now);
	assert_int_equal(ass_owner_get(&owner, &guid, extra.name, extra.name_size, &extra), 0);
}

/* A failure to count a try does not mean that the tries are used up. */
static void failed_try(void **unused)
{
	for (size_t i = 0; i < 2; i++) {
		start_system();
		loses_power = false;
		short_write = i;
		power_on(1);
		ass_replay(&region, windows, &replay_workspace);
		assert_false(replay_workspace.recovered);
		assert_int_equal(read_early().variable[0].size, 10);
		boot_with_ranges(true, false, false);
		assert_contents(&now);
	}
}

/* Fail discovery, counting the attempt, or application after a prefix has been staged. */
static void failed_read(void **unused)
{
	static const struct {
		size_t address;
		size_t occurrence;
	} reads[] = {
		{ 0, 1 }, { 0, 2 }, { 0, 3 },
		{ offsetof(struct ass_window_header, tries), 1 },
		{ sizeof(struct ass_window_header), 1 },
		{ sizeof(struct ass_window_header), 2 },
		{ sizeof(struct ass_window_header) + sizeof(struct ass_window_record), 1 },
		{ SMM_BLOCK_SIZE, 1 }, { SMM_BLOCK_SIZE, 2 },
	};

	for (size_t i = 0; i < ARRAY_SIZE(reads); i++) {
		for (size_t j = 0; j < 2 * ASS_WINDOWS; j++) {
			start_system();
			assert_int_equal(set(1, 40, 0x35), 0);
			assert_int_equal(set(2, 20, 0x27), 0);
			/* The same again, for a record in the option window */
			assert_int_equal(forge(ASS_OPTION_WINDOW, &guid, names[2],
					       sizeof(names[2]), NV_BS_RT, buffer, 20), 0);
			read_address = region_device_offset(&windows[j / 2]) + reads[i].address;
			fail_read = reads[i].occurrence;
			short_read = j % 2;
			assert_int_equal(ass_replay(&region, windows, &replay_workspace),
					 ASS_REPLAY_NOTHING);
			assert_int_equal(fail_read, 0);
			assert_int_equal(read_early().variable[0].size, 10);

			/* A new session must not apply its own policy to these changes. */
			boot();
			locked_names.count = 1;
			memcpy(locked_names.entries[0].guid, &guid, sizeof(guid));
			assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT),
					 CONFIG(SECURITY_FAIL_CLOSED) ?
					 ASS_STATUS_DEVICE_ERROR : ASS_STATUS_SUCCESS);
			assert_int_not_equal(set(0, 1, 0x55), 0);
			assert_true(store_lock);
			assert_false(owner.windows[0].ready || owner.windows[1].ready ||
				     owner.windows[2].ready);
			boot_with_ranges(true, false, false);
			assert_contents(&now);
		}
	}
}

static void maximum_policy(void **unused)
{
	static struct ass_policy_list saved;
	struct {
		struct ass_params_policy params;
		uint16_t name[ASS_POLICY_NAME_SIZE / sizeof(uint16_t)];
	} request = {
		.params = { .name_size = ASS_POLICY_NAME_SIZE, .lock = ASS_POLICY_LOCK_NOW },
	};

	blank_flash(NULL);
	boot_with_ranges(true, false, false);
	locked_names.count = 0;
	memset(request.name, 'a', sizeof(request.name) - sizeof(uint16_t));
	for (size_t i = 0; i < ASS_POLICY_COUNT; i++) {
		request.params.guid[0] = i;
		assert_int_equal(ass_policy_add(&locked_names, &request, sizeof(request)), 0);
	}
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), 0);
	assert_int_equal(set(0, 1, 0x33), 0);
	boot_with_ranges(true, false, false);
	assert_true(ass_policy_load(&saved, &owner.stored));
	/* It can be larger than a variable may be, so nobody else sees it. */
	const struct ass_known_name *list = &ass_known_names[ASS_LOCKED_NAMES];
	struct ass_var var;

	assert_int_equal(ass_owner_get(&owner, &list->guid, list->name, list->name_size, &var),
			 ASS_STATUS_NOT_FOUND);
	for (uint32_t status = ass_owner_next(&owner, NULL, u"", 2, &var); !status;
	     status = ass_owner_next(&owner, var.guid, var.name, var.name_size, &var))
		assert_int_not_equal(ass_identify(var.guid, var.name, var.name_size),
				     ASS_LOCKED_NAMES);
	assert_int_equal(saved.count, ASS_POLICY_COUNT);
	assert_memory_equal(saved.entries, locked_names.entries, sizeof(saved.entries));
	assert_true(in_store(&guid, names[0], sizeof(names[0]), 0x33));
	locked_names.count = 0;
}

static void whole_values(void **unused)
{
	struct ass_var var;
	const uint8_t byte = 0x11;
	const struct ass_var append = {
		.guid = (const uint8_t *)&guid, .name = names[0], .name_size = sizeof(names[0]),
		.data = &byte, .data_size = 1,
		.attributes = NV_BS_RT | EFI_VARIABLE_APPEND_WRITE,
	};

	start_system();
	assert_int_equal(set(0, 1, byte), 0);
	assert_int_equal(ass_owner_set(&owner, &append, false), 0);
	now.variable[0].size++;
	assert_int_equal(set(1, 0, 0), 0);
	for (size_t i = 0; i < ASS_WINDOWS; i++) {
		assert_int_equal(ass_window_add(&owner.windows[i], &append), 0);
		assert_int_equal(forge(i, &guid, names[3], sizeof(names[3]), 0, &byte, 1), 0);
		assert_int_equal(forge(i, &guid, names[3], sizeof(names[3]), NV_BS_RT,
				       NULL, 0), 0);
	}
	assert_int_equal(forge(ASS_BOOT_WINDOW, &guid, names[2], sizeof(names[2]),
			       EFI_VARIABLE_BOOTSERVICE_ACCESS, &byte, 1), 0);
	/* Lose the first cleanup read, after the replacement bank is valid. */
	read_address = ASS_BOOT_WINDOW_START;
	fail_read = 4;
	assert_int_equal(ass_replay(&region, windows, &replay_workspace), ASS_REPLAY_CHANGED);
	assert_int_equal(fail_read, 0);
	assert_false(ass_store_find(&replay_workspace.owner.temporary, &guid, names[2],
				    sizeof(names[2]), &var));
	boot();
	assert_contents(&now);
	boot_with_ranges(true, false, false);
	assert_contents(&now);
}

/* Neither a torn descriptor nor bad data may hide a committed successor. */
static void torn_descriptor(void **unused)
{
	const size_t first = ASS_BOOT_WINDOW_START + sizeof(struct ass_window_header);

	for (size_t i = 0; i < 3; i++) {
		struct ass_window_record record;

		start_system();
		const uint8_t value = 0x37;
		assert_int_equal(forge(ASS_BOOT_WINDOW, &guid, names[2], sizeof(names[2]),
				       NV_BS_RT, &value, 1), 0);
		memcpy(&record, flash + first, sizeof(record));
		if (i == 2)
			flash[ASS_BOOT_WINDOW_START + record.offset + record.size - 1] ^= 1;
		else
			flash[first + i * sizeof(record) +
			      offsetof(struct ass_window_record, size)] ^= 4;
		if (i == 1)
			now.variable[3].size = now.variable[3].fill = 0;
		else {
			now.variable[0].size = 10;
			now.variable[0].fill = 0x11;
		}
		now.variable[2].size = 1;
		now.variable[2].fill = value;
		boot_with_ranges(true, false, false);
		assert_contents(&now);
	}
}

static void check_preparation_error(uint32_t error)
{
	const uint32_t reported = CONFIG(SECURITY_FAIL_CLOSED) ? error : ASS_STATUS_SUCCESS;
	struct ass_params_query query;

	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), reported);
	assert_true(store_lock);
	assert_false(owner.windows[0].ready || owner.windows[1].ready ||
				     owner.windows[2].ready);
	assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), reported);
	assert_int_not_equal(set(0, 1, 0x55), 0);
	assert_int_equal(enter(ASS_PHASE_RUNTIME), reported);
	assert_true(sealed);
	if (error == ASS_STATUS_DEVICE_ERROR) {
		assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), error);
		return;
	}
	assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), 0);
	assert_int_equal(query.remaining_storage, 0);
	assert_int_equal(query.maximum_variable, 0);
}

static void failed_policy_write(void **unused)
{
	blank_flash(NULL);
	locked_names.count = 0;
	boot_with_ranges(true, false, false);
	loses_power = false;
	power_on(1);
	check_preparation_error(ASS_STATUS_DEVICE_ERROR);
}

/*
 * Fill the bank up to, then one aligned word past, the room that both runtime windows need.
 * Past it, ASS refuses to stop serving, and still saves and deletes.
 */
static void reserve(void **unused)
{
	const size_t header = sizeof(AUTHENTICATED_VARIABLE_HEADER);
	const size_t policy = ALIGN_UP(header + sizeof(u"LockedNames") + sizeof(uint32_t), 4);

	for (size_t i = 0; i < 4; i++) {
		const size_t runtime = i < 2 ? ASS_RUNTIME_WINDOW_SIZE : 32 * KiB;
		size_t fill = ASS_BANK_SIZE - EFI_FV_PREFIX_SIZE - policy -
			ASS_OPTION_WINDOW_SIZE - runtime + (i % 2) * 4;

		blank_flash(NULL);
		memset(&now, 0, sizeof(now));
		assert_int_equal(rdev_chain(&windows[ASS_RUNTIME_WINDOW], &flash_root,
					   ASS_RUNTIME_WINDOW_START, runtime), 0);
		locked_names.count = 0;
		boot_with_ranges(true, false, false);
		for (size_t j = 0; fill; j++) {
			const size_t record = MIN(fill, 64 * KiB);

			assert_int_equal(set(j, record - header - sizeof(names[j]), 0x36), 0);
			fill -= record;
		}
		assert_int_equal(enter(ASS_PHASE_RUNTIME), 0);
		if (i % 2) {
			assert_int_equal(enter(ASS_PHASE_CLOSED), ASS_STATUS_OUT_OF_RESOURCES);
			assert_int_equal(set(3, 100, 0x51), 0);
			assert_int_equal(set(0, 0, 0), 0);
			boot_with_ranges(true, false, false);
			assert_contents(&now);
			continue;
		}
		assert_true(stored(ASS_LOCKED_NAMES));
		struct ass_params_query query;

		assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), 0);
		assert_int_equal(query.maximum_storage, runtime);
		assert_int_equal(query.maximum_variable, runtime - SMM_BLOCK_SIZE -
				 sizeof(struct ass_params_variable));
		/* Enough small records that expansion costs more than the descriptor block. */
		for (size_t j = 0; j < 150; j++)
			assert_int_equal(set(3, 1, j), 0);
		assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), 0);
		const size_t used = 150 * ALIGN_UP(header + sizeof(names[3]) + 1, 4);
		const size_t data = runtime - used - header - sizeof(names[3]);

		assert_int_equal(query.remaining_storage, runtime - used);
		assert_int_equal(query.maximum_variable, data + sizeof(names[3]));
		assert_int_equal(set(3, data + 1, 0x52), ASS_STATUS_OUT_OF_RESOURCES);
		assert_int_equal(set(3, data, 0x52), 0);
		assert_int_equal(ass_window_free(&owner.windows[ASS_RUNTIME_WINDOW]), 0);
		boot_with_ranges(true, false, false);
		assert_contents(&now);
	}
}

/* The descriptor block can fill before the data area. */
static void last_slot(void **unused)
{
	const size_t slots = (SMM_BLOCK_SIZE - sizeof(struct ass_window_header)) /
		sizeof(struct ass_window_record);
	struct ass_params_query query;

	start_system();
	for (size_t i = 0; i < slots; i++)
		assert_int_equal(set(2, 1, i), 0);
	assert_int_equal(set(2, 1, slots), ASS_STATUS_OUT_OF_RESOURCES);
	assert_int_equal(ass_owner_query(&owner, NV_BS_RT, &query), 0);
	assert_int_equal(query.remaining_storage, 0);
	assert_int_equal(query.maximum_variable, 0);
	boot_with_ranges(true, false, false);
	assert_contents(&now);
}

/* The system can write anything to its window. The store must stay usable. */
static void hostile_window(void **unused)
{
	static uint8_t saved[FLASH_SIZE];
	uint8_t *const window = flash + ASS_RUNTIME_WINDOW_START;
	const size_t size = ASS_RUNTIME_WINDOW_SIZE;

	start_system();
	memcpy(saved, flash, sizeof(flash));
	for (unsigned int i = 0; i < 3000; i++) {
		size_t offset = SMM_BLOCK_SIZE;

		memcpy(flash, saved, sizeof(flash));
		for (unsigned int j = 0; j < 1 + i % 8; j++) {
			struct ass_params_variable params = {
				.attributes = random32() % 3 ? NV_BS_RT : random32() % 256,
				.name_size = random32() % 3 ? 10 : random32() >> random32() % 32,
			};
			struct ass_window_record record = {
				.offset = offset, .size = sizeof(params) + random32() % 200,
			};
			uint8_t *const at = window + offset;

			params.data_size = random32() % 4 ?
				record.size - sizeof(params) - params.name_size : random32();
			for (size_t k = sizeof(params); k < record.size; k++)
				at[k] = random32();
			memcpy(params.guid, &guid, sizeof(guid));
			memcpy(at, &params, sizeof(params));
			if (record.size >= sizeof(params) + sizeof(names[0]) && random32() % 4)
				memcpy(at + sizeof(params), names[random32() % VARIABLES],
				       sizeof(names[0]));
			if (!(random32() % 8))
				record.size = random32() >> random32() % 32;
			record.crc = CRC(at, MIN(record.size, size - offset), crc32_byte);
			if (!(random32() % 8))
				record.offset = random32() >> random32() % 32;
			record.header_crc = CRC(&record,
				offsetof(struct ass_window_record, header_crc), crc32_byte);
			memcpy(window + sizeof(struct ass_window_header) + j * sizeof(record),
			       &record, sizeof(record));
			if (record.size > 300)
				break;
			offset += ALIGN_UP(record.size, 4);
		}
		boot_with_ranges(true, false, false);
		assert_int_equal(enter(ASS_PHASE_READY_TO_BOOT), ASS_STATUS_SUCCESS);
		assert_true(ass_window_free(&owner.windows[ASS_RUNTIME_WINDOW]) > 0);
	}
}
#endif

int main(void)
{
	const struct CMUnitTest tests[] = {
		cmocka_unit_test(cut_while_writing),
		cmocka_unit_test(cut_while_rewriting),
		cmocka_unit_test(cut_while_formatting),
		cmocka_unit_test(failed_write),
		cmocka_unit_test_setup(no_rewrite_at_runtime, blank_flash),
		cmocka_unit_test(choose_bank),
		cmocka_unit_test_setup(unknown_contents, blank_flash),
		cmocka_unit_test_setup(damaged_records, blank_flash),
		cmocka_unit_test_setup(default_keys, blank_flash),
		cmocka_unit_test_setup(unsigned_keys, blank_flash),
		cmocka_unit_test_setup(cbfs_keys_until_changed, blank_flash),
		cmocka_unit_test_setup(policies, blank_flash),
		cmocka_unit_test_setup(hostile_mailbox, blank_flash),
		cmocka_unit_test_setup(no_ranges, blank_flash),
		cmocka_unit_test_setup(deferred_saves, blank_flash),
		cmocka_unit_test_setup(firmware_runtime_options, blank_flash),
#if CONFIG(ASS_FLASH_RANGES)
		cmocka_unit_test_setup(lock_with_phases, blank_flash),
		cmocka_unit_test(window_handed_over),
		cmocka_unit_test_setup(lock_without_ready_to_boot, blank_flash),
		cmocka_unit_test_setup(failed_locks, blank_flash),
		cmocka_unit_test(cut_while_adding),
		cmocka_unit_test(cut_while_replaying),
		cmocka_unit_test_setup(forged_changes, blank_flash),
		cmocka_unit_test(unknown_locks),
		cmocka_unit_test(endless_replay),
		cmocka_unit_test(endless_window),
		cmocka_unit_test(failed_window),
		cmocka_unit_test(unsure_save),
		cmocka_unit_test(undone_changes),
		cmocka_unit_test(failed_replay),
		cmocka_unit_test(window_format),
		cmocka_unit_test(full_window),
		cmocka_unit_test(failed_try),
		cmocka_unit_test(failed_read),
		cmocka_unit_test(failed_policy_write),
		cmocka_unit_test(reserve),
		cmocka_unit_test(torn_descriptor),
		cmocka_unit_test(maximum_policy),
		cmocka_unit_test(whole_values),
		cmocka_unit_test(last_slot),
		cmocka_unit_test(hostile_window),
#endif
	};

	return cb_run_group_tests(tests, NULL, NULL);
}
