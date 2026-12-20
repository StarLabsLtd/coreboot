/* SPDX-License-Identifier: GPL-2.0-only */

#include <commonlib/bsd/ass_mailbox.h>
#include <commonlib/endian.h>
#include <drivers/efi/efivars.h>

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

/* Two of these fit in a bank with other variables, but not three. */
static void full_store(void)
{
	small_store();
	assert_int_equal(set(2, BIG, 0x55), 0);
	assert_int_equal(set(2, BIG, 0x56), 0);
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
	};

	return cb_run_group_tests(tests, NULL, NULL);
}
