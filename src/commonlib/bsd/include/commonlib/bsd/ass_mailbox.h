/* SPDX-License-Identifier: BSD-3-Clause */

#ifndef _COMMONLIB_BSD_ASS_MAILBOX_H_
#define _COMMONLIB_BSD_ASS_MAILBOX_H_

#include <commonlib/bsd/compiler.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The ASS mailbox, revision 1: Documentation/drivers/efi_variable_service.md.
 *
 * All fields are little endian. Sizes are in bytes. A name is NUL-terminated
 * UCS-2 and its size counts the terminator. A GUID is the 16 bytes of an
 * EFI_GUID. Attributes are the UEFI EFI_VARIABLE_* bits.
 */
#define ASS_MAILBOX_SIZE	0x20000

/* Values of ass_mailbox.command. */
enum ass_command {
	ASS_CMD_GET_VARIABLE = 1,
	ASS_CMD_GET_NEXT_VARIABLE_NAME = 2,
	ASS_CMD_SET_VARIABLE = 3,
	ASS_CMD_QUERY_VARIABLE_INFO = 4,
	ASS_CMD_SET_PHASE = 5,
	ASS_CMD_ADD_POLICY = 6,
	/* 0x10 to 0x1f: capsule updates */
	ASS_CMD_CAPSULE_INFO = 0x10,
	ASS_CMD_CAPSULE_BEGIN = 0x11,
	ASS_CMD_CAPSULE_PROGRAM = 0x12,
	ASS_CMD_CAPSULE_CLOSE = 0x13,
	ASS_CMD_CAPSULE_LAST = 0x1f,
};

/* The mailbox starts with this header. The command's parameters follow. */
struct ass_mailbox {
	uint32_t command;	/* In: the command to run. Out: 0 */
	uint32_t size;		/* In: bytes of data[] sent. Out: bytes returned */
	uint8_t data[];
} __packed;

_Static_assert(sizeof(struct ass_mailbox) == 8, "Unexpected ASS mailbox header size");

/* GET_VARIABLE and SET_VARIABLE. The name follows, then the data. */
struct ass_params_variable {
	uint8_t guid[16];	/* In: vendor GUID */
	uint32_t attributes;	/* SET: in. GET: out */
	uint32_t name_size;	/* In: bytes of the name */
	uint32_t data_size;	/* SET: in, bytes of data sent. GET: in, bytes the
				   caller can take; out, bytes the variable holds */
} __packed;

_Static_assert(sizeof(struct ass_params_variable) == 28,
	       "Unexpected ASS variable parameters size");

/* The most name and data a variable can have and still be read back. */
#define ASS_MAX_VARIABLE (ASS_MAILBOX_SIZE - sizeof(struct ass_mailbox) - \
	sizeof(struct ass_params_variable))

/* GET_NEXT_VARIABLE_NAME. The current name follows; the next one replaces it. */
struct ass_params_next {
	uint8_t guid[16];	/* In: current vendor GUID. Out: the next one */
	uint32_t name_size;	/* In: bytes the caller can take. Out: bytes of
				   the next name */
} __packed;

_Static_assert(sizeof(struct ass_params_next) == 20,
	       "Unexpected ASS enumeration parameters size");

/* QUERY_VARIABLE_INFO. */
struct ass_params_query {
	uint64_t maximum_storage;	/* Out: bytes this kind of variable may use */
	uint64_t remaining_storage;	/* Out: bytes still free for it */
	uint64_t maximum_variable;	/* Out: largest single variable, in bytes */
	uint32_t attributes;		/* In: the kind of variable asked about */
} __packed;

_Static_assert(sizeof(struct ass_params_query) == 28,
	       "Unexpected ASS query parameters size");

enum ass_phase {
	ASS_PHASE_BOOT,			/* Only firmware has run */
	ASS_PHASE_READY_TO_BOOT,	/* The boot target is about to run */
	ASS_PHASE_RUNTIME,		/* The operating system owns the machine */
};

/* SET_PHASE. */
struct ass_params_phase {
	uint32_t phase;		/* In: enum ass_phase to move forward to */
} __packed;

_Static_assert(sizeof(struct ass_params_phase) == 4,
	       "Unexpected ASS phase parameters size");

enum ass_policy_lock {
	ASS_POLICY_LOCK_NOW = 1,	/* Read-only from now on */
};

/* ADD_POLICY. The name follows. */
struct ass_params_policy {
	uint8_t guid[16];	/* In: vendor GUID the policy covers */
	uint16_t name_size;	/* In: bytes of the name; 0 covers every name */
	uint8_t lock;		/* In: enum ass_policy_lock */
	uint8_t unused;		/* Set to zero */
} __packed;

_Static_assert(sizeof(struct ass_params_policy) == 20,
	       "Unexpected ASS policy parameters size");

/* CAPSULE_INFO. */
struct ass_params_capsule_info {
	uint32_t flash_size;	/* Out: size of the flash in bytes */
	uint32_t block_size;	/* Out: bytes that one CAPSULE_PROGRAM covers */
} __packed;

/* CAPSULE_BEGIN. The capsule's signature follows. ASS does not read it. */
struct ass_params_capsule_begin {
	uint64_t address;		/* In: physical address of the signed data */
	uint32_t size;			/* In: bytes of signed data */
	uint32_t header_size;		/* In: bytes of the image header */
	uint32_t signature_size;	/* In: bytes of signature sent */
	uint32_t transaction;		/* Out: token for PROGRAM and CLOSE */
} __packed;

/* CAPSULE_PROGRAM. */
struct ass_params_capsule_program {
	uint32_t transaction;	/* In: token from CAPSULE_BEGIN */
	uint32_t block;		/* In: the block to program; blocks go in order */
} __packed;

/* CAPSULE_CLOSE. */
struct ass_params_capsule_close {
	uint32_t transaction;	/* In: token from CAPSULE_BEGIN */
} __packed;

_Static_assert(sizeof(struct ass_params_capsule_info) == 8 &&
	       sizeof(struct ass_params_capsule_begin) == 24 &&
	       sizeof(struct ass_params_capsule_program) == 8 &&
	       sizeof(struct ass_params_capsule_close) == 4,
	       "Unexpected ASS capsule parameters size");

#endif
