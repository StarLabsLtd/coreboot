# Authorised SMM Service

The Authorised SMM Service (ASS) serves EFI variables from coreboot's SMM
handler. A payload discovers the service through the
`LB_TAG_EFI_VARIABLE_SERVICE` coreboot table entry. The entry is written
with the table once ramstage hands the mailbox to SMM. This happens
before SMM finalization starts the service. If the service fails to
start, SMM answers every request with `EFI_DEVICE_ERROR`.
The entry publishes revision 1 of the mailbox in
`commonlib/bsd/ass_mailbox.h`.

The store lives in SMM because only SMM can write the flash while the
platform's BIOS write protection is on. A request to ASS cannot bypass the
rules for Secure Boot keys, whoever sends it. The operating system is kept from
writing the store directly only while that protection is on. ASS does not
set that policy.

coreboot runs the service, and not the payload, because coreboot already owns
what it needs: SMRAM, the flash write protection and the S3 resume path. Its own
SMM code also reads and writes options in the same store. An SMM service in the
payload, such as that of EDK2, would need coreboot to load payload code into
SMRAM and to keep it there across S3. A payload needs only a small client to
use ASS.

## Terms

| Term | Meaning |
|---|---|
| bank | Half of the `SMMSTORE` flash region. It can hold one complete variable store. |
| store | The bank in use. ASS keeps a second, volatile store in SMRAM. |
| record | One variable in the store: a header with a state byte, then the name and the data. |
| phase | How far boot has gone. See [Phases](#phases). |

## Store

`SMMSTORE` is divided into two banks of equal size, each a whole number of
4 KiB blocks. The build fails if the region does not divide like that. A
bank starts with 100 bytes of headers, and the records follow. The headers
and records have the format of an EDK2 authenticated variable store, so
the rest of coreboot reads them with the code it already had. Two fields
of the headers say which bank is in use:

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 93 | 1 | mark | 0xfe once the bank is complete, 0xff before |
| 96 | 4 | counter | one more than that of the bank it replaced |

All other header bytes are fixed. A bank is valid if it has them and the
mark. The valid bank with the newer counter is the store; the counter may
wrap.

A write appends a record and then marks the old one as deleted. When the
bank is full, ASS writes the variables that remain to the other bank:

1. Erase the other bank.
2. Write the records, then the headers without the mark.
3. Read the bank back.
4. Write the mark. From here on this bank is the store.
5. Zero the headers of the old bank.

If power fails, the next boot finds the old value of a variable or the new
one, never part of one. Nothing is rewritten once the operating system has
started. Before that, ASS makes sure that half of the bank is free, if
the store can have that much. After that, a write that does not fit returns
`EFI_OUT_OF_RESOURCES`.

### Preparation in ramstage

On every boot but S3 resume, ramstage prepares the store before the flash
is locked. SMM then loads it. Ramstage:

1. finds the bank in use and finishes a rewrite that power cut short;
2. rewrites the store if it holds an unfinished or damaged record. A
   variable in a damaged record is lost.

If neither bank is valid, ramstage looks for a store that EDK2 wrote. With
`ASS_CONVERT_EDK2_VS`, which is the default, it writes that store's
variables to the second bank. The old store stays valid until the new one
is complete. The region must be a multiple of 128 KiB, or the build fails.
A variable that does not fit in the bank is dropped and logged.

If there is no such store, or the option is off, ramstage starts an empty
store. All variables that the region held are lost, including the Secure
Boot keys and the boot order. With `SECURITY_FAIL_CLOSED`, it does so only
if the region is blank. Otherwise it leaves the region alone and the
service does not start.

Other firmware does not know the two banks and may erase the store. The
variables are then lost.

### Checks and messages

ASS always checks that it can protect itself. If a check fails, coreboot
logs the failure and the service does not start. The exception is SMM
code access checking: without it, ASS logs a message and still starts. With
`SECURITY_FAIL_CLOSED`, a failed check stops boot.

ASS logs why it did not start, when it converted or erased a store, and
when it could not be read or written. It never logs a variable's name
or data. Messages from SMM need `DEBUG_SMI`.

| Service state | Entered | Requests |
|---|---|---|
| not started | reset and S3 resume | `EFI_DEVICE_ERROR` |
| ready | SMM finalization loaded or resumed the store | served |
| failed | a check or the store failed during finalization | `EFI_DEVICE_ERROR` |

## Payload build

With `ASS`, the EDK2 recipe passes
`-D VARIABLE_SUPPORT=SPI -D ASS=TRUE`. The EDK2 revisions that coreboot
offers by default have no ASS client. The builder selects a repository
and revision that implement the ASS mailbox.

With ASS, coreboot omits `LB_TAG_SMMSTOREV2` because its block count
advertises writable storage. SMMSTORE still accepts raw reads and
refuses writes, clears and full-flash access. Payloads must use the
ASS mailbox to read and write variables.

An EDK2 payload that looks for `MemoryTypeInformation` in SMMSTORE at
X64 entry falls back to its defaults. The EDK2 recipe in coreboot uses
IA32 entry, which skips that lookup.

## Payload interface

### Finding the mailbox

`struct lb_efi_variable_service`, tag `LB_TAG_EFI_VARIABLE_SERVICE`
(0x004c):

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 4 | `tag` | 0x004c |
| 4 | 4 | `size` | 24 |
| 8 | 2 | `revision` | 1 |
| 10 | 1 | `apm_cmd` | command byte for the APM I/O port |
| 11 | 1 | `unused` | zero |
| 12 | 8 | `mailbox` | physical address of the mailbox |
| 20 | 4 | `mailbox_size` | 0x20000 |

The mailbox is 128 KiB of reserved RAM below 4 GiB. It is a CBMEM entry
of its own, so it is aligned to 4 KiB. Its address does not change across
S3. SMM takes the address from ramstage, never from the payload.

### Sending a request

All fields are little endian and the structs are packed. A name is
NUL-terminated UCS-2 and its size counts the terminator. A GUID is the
16 bytes of an `EFI_GUID`. Attributes are the UEFI `EFI_VARIABLE_*` bits.

`struct ass_mailbox`:

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 4 | `command` | in: the command; SMM writes 0 when it has handled the request |
| 4 | 4 | `size` | in: bytes of `data` sent; out: bytes returned |
| 8 | `size` | `data` | the command's struct, then its name and data |

1. Write `command`, `size` and `data` to the mailbox.
2. Load `%eax` with `apm_cmd`.
3. Write `%al` to the APM control port (0xb2).
4. Read the status from `%eax`.

`%eax` holds a 32-bit `EFI_STATUS`: 0 for success, or an error code with
bit 31 set. Any other value, such as `%eax` unchanged, means that nobody
answered. The mailbox holds an answer only after `EFI_SUCCESS` or
`EFI_BUFFER_TOO_SMALL`.

ASS reads `command` and `size` once, copies `data` into SMRAM and works
only on the copy. A `size` above 0x20000 - 8 returns
`EFI_INVALID_PARAMETER` and leaves the mailbox alone. If the service is
not ready or may not write the flash, ASS returns `EFI_DEVICE_ERROR` and
also leaves the mailbox alone. Otherwise ASS clears `command` when it
answers, so a second trigger without a new request
returns `EFI_UNSUPPORTED` and does nothing. The payload sends one
request at a time and does nothing on S3 resume.

| Status | `%eax` | Returned for |
|---|---|---|
| `EFI_SUCCESS` | 0x00000000 | |
| `EFI_INVALID_PARAMETER` | 0x80000002 | bad size, name, attributes or phase |
| `EFI_UNSUPPORTED` | 0x80000003 | unknown command or attributes; authenticated variable other than PK, KEK, db, dbx and dbt |
| `EFI_BUFFER_TOO_SMALL` | 0x80000005 | GET and GET_NEXT; the answer holds the size needed |
| `EFI_DEVICE_ERROR` | 0x80000007 | service not started, store failed, flash not allowed |
| `EFI_WRITE_PROTECTED` | 0x80000008 | locked or read-only variable; policy after ReadyToBoot |
| `EFI_OUT_OF_RESOURCES` | 0x80000009 | store or policy table full |
| `EFI_NOT_FOUND` | 0x8000000e | no such variable; end of GET_NEXT |
| `EFI_ACCESS_DENIED` | 0x8000000f | memory overwrite request lock is held |
| `EFI_ALREADY_STARTED` | 0x80000014 | the name already has a policy |
| `EFI_SECURITY_VIOLATION` | 0x8000001a | Secure Boot key that is malformed, or that the payload may not change (see [Phases](#phases)); Custom Mode or `SecureBootEnable` after ReadyToBoot |

### Commands

Offsets are within `data`. A request whose `size` does not match its
struct and sizes returns `EFI_INVALID_PARAMETER`. Unless stated, the
answer has `size` 0.

`ASS_CMD_GET_VARIABLE` (1) and `ASS_CMD_SET_VARIABLE` (3),
`struct ass_params_variable`:

| Offset | Size | Field | GET | SET |
|---:|---:|---|---|---|
| 0 | 16 | `guid` | in | in |
| 16 | 4 | `attributes` | out | in |
| 20 | 4 | `name_size` | in | in |
| 24 | 4 | `data_size` | in: bytes the caller can take; out: bytes the variable holds | in |
| 28 | `name_size` | name | in | in |
| 28 + `name_size` | `data_size` | data | out, on success | in |

GET sends 28 + `name_size` bytes. The answer has 28 + `name_size` +
`data_size` bytes on success and 28 on `EFI_BUFFER_TOO_SMALL`. SET is
UEFI SetVariable, including append and delete. Time-based authenticated
writes are for the Secure Boot keys only. The data of a variable is at most 65,536
bytes. Its name and data together are at most 131,036 bytes, so that
every variable can be read back.

`ASS_CMD_GET_NEXT_VARIABLE_NAME` (2), `struct ass_params_next`:

| Offset | Size | Field | Request | Answer |
|---:|---:|---|---|---|
| 0 | 16 | `guid` | current GUID | next GUID |
| 16 | 4 | `name_size` | bytes the caller can take | bytes of the next name |
| 20 | to end | name | current name; a lone NUL starts | next name |

The answer has 20 + `name_size` bytes on success and 20 on
`EFI_BUFFER_TOO_SMALL`. `EFI_NOT_FOUND` ends the walk.

`ASS_CMD_QUERY_VARIABLE_INFO` (4), `struct ass_params_query`, 28 bytes
each way:

| Offset | Size | Field | Direction |
|---:|---:|---|---|
| 0 | 8 | `maximum_storage` | out |
| 8 | 8 | `remaining_storage` | out |
| 16 | 8 | `maximum_variable` | out |
| 24 | 4 | `attributes` | in |

`ASS_CMD_SET_PHASE` (5), `struct ass_params_phase`:

| Offset | Size | Field | Direction |
|---:|---:|---|---|
| 0 | 4 | `phase` | in: 1 or 2 |

`ASS_CMD_ADD_POLICY` (6), `struct ass_params_policy`:

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 16 | `guid` | vendor GUID the policy covers |
| 16 | 2 | `name_size` | bytes of the name; 0 covers every name of the GUID |
| 18 | 1 | `lock` | 1, `ASS_POLICY_LOCK_NOW` |
| 19 | 1 | `unused` | zero |
| 20 | `name_size` | name | `#` stands for one hexadecimal digit |

A policy makes the variables it covers read-only at once, until the next
cold boot. A name is at most 512 bytes and ASS holds 128 policies.
ASS takes no other kind of policy. The EDK2 mailbox client accepts a
policy without a lock itself, and nothing enforces the size and attribute
limits in it.

### Phases

| Phase | Entered by | Effect |
|---|---|---|
| 0, boot | cold boot | Firmware counts as a present user. Policies can be added. |
| 1, `ASS_PHASE_READY_TO_BOOT` | SET_PHASE(1) | Policy registration ends. Custom Mode no longer allows unsigned Secure Boot changes. The default key variables (`PKDefault` and the others) become read-only. The memory overwrite request lock is sealed. The store is rewritten if little space is left. |
| 2, `ASS_PHASE_RUNTIME` | SET_PHASE(2), or S3 resume | Only variables with `EFI_VARIABLE_RUNTIME_ACCESS` are visible. Volatile variables cannot be created or changed. |

A UEFI payload sends phase 1 at ReadyToBoot and phase 2 at
ExitBootServices. Phases only move forward. A phase that has passed
returns success and changes nothing. Phase 2 sent first also does the work
of phase 1. A phase applies its restrictions even when its work fails. With
`SECURITY_FAIL_CLOSED`, SET_PHASE then returns the error. Without it,
coreboot logs the failure and SET_PHASE returns success.

ASS learns of both events only from the payload. If a phase is not sent, its
restrictions do not apply. The variable driver that EDK2 runs in SMM depends on
the same messages.

Before ReadyToBoot, the payload can write PK, KEK, db, dbx and dbt without a
signature, if there is no PK or Custom Mode is on. ASS refuses every other
write to them, so the operating system can never change a key. ASS checks only
the layout of the signature lists, and the payload must check that the
certificates are usable.

## Platforms

ASS uses only code that is common to the SoCs of a vendor, so there is no
list of SoCs. A platform needs SMRAM in TSEG and one of:

- Intel: the common SMM and fast SPI blocks.
- AMD: the common SMI handler. Without ROM Armor 3, the operating system can
  write the flash directly.
- QEMU q35, for development. Its flash has no write protection that SMM
  controls and it has no SMRR, so it shows that the service works and not
  that it protects anything.

The platform must send `APM_CNT_FINALIZE` before the payload runs, and
again on S3 resume. That request starts ASS.

ASS is not available where SMM is disabled before the operating system
starts. It fits in a TSEG of 8 MiB; see [Cost](#cost).

With ROM Armor, the PSP accepts flash writes only from SMM. ASS does not check that the data
fabric is locked. Select `SOC_AMD_COMMON_BLOCK_PSP_DF_LOCK` where the PSP
supports it.

`configs/config.starlabs_lite_adl.ass` builds ASS for one board.

ASS has run on QEMU q35, on the Star Labs Byte (Intel Twin Lake) and on an AMD
Phoenix laptop, the Star Labs StarFighter, whose board code is not in this tree.

## Cost

ASS reserves 960 KiB of SMRAM (`SMM_ASS_SMRAM_SIZE`) and keeps it across S3.
With an `SMMSTORE` of 512 KiB it holds:

| Size | Use |
|---:|---|
| 256 KiB | a copy of the bank in use, which serves every read |
| 256 KiB | room to rewrite a bank |
| 128 KiB | volatile variables |
| 128 KiB | a copy of the request |
| 64 KiB | the value that is being written |
| 71 KiB | policies and state |
| 57 KiB | free |

The build fails if a larger `SMMSTORE` does not fit. The SMM stack of each CPU
is 8 KiB instead of 2 KiB.

Every read raises an SMI. On the Star Labs Byte (Intel Twin Lake, 8 CPUs), a read
from Linux takes 84 us; the longest measured was 127 us. Listing all 70
variables takes 6 ms.

## Threat model

The attacker runs code in ring 0 once the operating system has started. They
can write any RAM outside SMRAM, program devices to do so, and raise the APM
SMI with any contents in the mailbox, also while another CPU is in SMM. They
must not be able to:

- run code in SMM, or read or write SMRAM;
- change PK, KEK, db, dbx or dbt;
- change a variable that a policy locks, or lift a restriction of a phase;
- leave a store that the next boot cannot read.

ASS treats every request as hostile. It reads the two header fields once and
works on a copy in SMRAM. It never follows a pointer from a request.

These are out of scope:

- an attacker who controls coreboot or the payload. They decide what is
  trusted before ReadyToBoot;
- an attacker with a programmer on the flash chip. ASS does not detect that an
  old copy of the store was put back;
- denial of service, such as filling the store;
- the platform's own protection. ASS relies on the BIOS write protection, the
  SMRAM lock and SMRR, which other code sets up.
