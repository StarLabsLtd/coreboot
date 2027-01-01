# Authorised Store Service

The Authorised Store Service (ASS) serves EFI variables from coreboot's SMM
handler. On Intel boards with [locked flash ranges](#locked-flash-ranges) the
operating system can do without that handler. A payload discovers the service through the
`LB_TAG_EFI_VARIABLE_SERVICE` coreboot table entry. The entry is written
with the table once ramstage hands the mailbox to SMM. This happens
before SMM finalization starts the service. If the service fails to
start, SMM answers every request with `EFI_DEVICE_ERROR`.
The entry publishes revision 1 of the mailbox in
`commonlib/bsd/ass_mailbox.h`.

Without locked ranges, the store lives in SMM because only SMM can write the
flash while the platform's BIOS write protection is on. A request to ASS cannot bypass the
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
code access checking: without it, ASS logs a message and still starts. If
only the capsule service cannot be set up, ASS refuses capsule requests
and still serves variables. With `SECURITY_FAIL_CLOSED`, a failed check
stops boot.

ASS logs why it did not start, when it converted or erased a store, and
when it could not be read or written. It never logs a variable's name
or data. Messages from SMM need `DEBUG_SMI`.

| Service state | Entered | Requests |
|---|---|---|
| not started | reset and S3 resume | `EFI_DEVICE_ERROR` |
| ready | SMM finalization loaded or resumed the store | served |
| failed | a check or the store failed during finalization | `EFI_DEVICE_ERROR` |

## Locked flash ranges

With `ASS_FLASH_RANGES`, the protected range registers of the Intel SPI
controller guard the flash instead of SMM. They stop every write, also one from
SMM, until the next reset. The ranges are not used while the `bios_lock` option
is off, or on a boot that installs a capsule from disk.

| Range | Covers | Locked |
|---|---|---|
| PR0, PR1 | all flash below and above the store and `CONSOLE` | before the payload |
| PR2 | `SMMSTORE` | ReadyToBoot |
| PR4 | the boot window | ExitBootServices |

ExitBootServices also locks the SPI controller, with the unused PR3 and the
flash chip's status register. S3 resume locks the ranges again if the cold boot
used them, whatever `bios_lock` says by then.

**The payload must send phase 1 before it runs a boot target and phase 2 at
ExitBootServices. If it doesn't, the store and the boot window stay writable.**

coreboot does not change the flash chip's own write protection. If that covers
the store or the windows, ASS cannot write them.

### Windows

After ReadyToBoot the store cannot change until the next boot. Changes to
nonvolatile variables wait in `CONSOLE`, which must be 128 KiB, follow
`SMMSTORE` and start on a 64 KiB boundary:

| Window | Size | Written by | Until |
|---|---:|---|---|
| boot | 64 KiB | SMM | ExitBootServices |
| runtime | 48 KiB | SMM, or the payload's runtime driver after phase 3 | reset |
| option | 16 KiB | SMM after phase 3, for options that hotkeys change | reset |

A window that is full refuses changes until the next boot. The first 4 KiB of
each hold a header and up to 204 records, and the rest holds the changes. All
fields are little endian. The header:

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 4 | `magic` | 0x32575341, "ASW2" |
| 4 | 4 | `tries` | 0xffffffff; each replay that starts clears the next bit |

A record, the first at offset 8:

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 4 | `offset` | of the change in the window, a multiple of 4 |
| 4 | 4 | `size` | of the change in bytes |
| 8 | 4 | `crc` | CRC-32 of the change |
| 12 | 4 | `header_crc` | CRC-32 of the three fields above |
| 16 | 4 | `commit` | 0xffffffff until all else is written, then 0 |

A change is `struct ass_params_variable`, the name and the data, as SET takes
them. It holds the whole new value, never an append. A deletion has no
attributes and no data. The changes lie in the order of their records. The
CRC-32 is that of `crc32_byte()`: polynomial 0x04c11db7, most significant bit
first, starting from 0, with no final inversion. It finds torn writes and is
no protection against an attacker.

Every record also keeps 32 bytes of the store free, as a change can take more
room there than in the window. The first 4 KiB cover 128 records. The change of
record `n`, counting from 1, with its size rounded up to 4, must therefore end
at or before `window size - max(0, 32 * n - 4096)`.

### Replay

On the next cold boot, before any flash is locked, ramstage applies the boot,
runtime and option windows in that order. The operating system can write
anything into the last two, so each change passes the same checks as a request
at runtime. The names that a policy locked are kept in the store for this. A
change that fails a check is dropped, although the operating system was told
that it had succeeded.

The result is written as one new store, and the windows are cleared after it.
If power fails, the next boot replays them again. After three tries the
changes in that window are dropped, so that they can't keep a board from
starting. Changes that leave every variable as it was write nothing.

The board restarts once if the boot or runtime window changed an option that
coreboot may have read by then. Options from the option window need no restart.

### Runtime without SMM

A payload finds the runtime window in `struct lb_efi_variable_window`, tag
`LB_TAG_EFI_VARIABLE_WINDOW` (0x004d):

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 4 | `tag` | 0x004d |
| 4 | 4 | `size` | 24 |
| 8 | 8 | `spi_bar` | physical address of the SPI controller's registers |
| 16 | 4 | `offset` | where the window starts in the flash |
| 20 | 4 | `window_size` | bytes in the window |

At ExitBootServices the payload's runtime driver copies the variables, sends
phase 2 and then phase 3. If phase 3 succeeds, the driver answers the operating
system from its copy and writes changes to the window with the controller's
hardware sequencer. ASS then refuses every request, and SMM writes only the
option window. A payload that doesn't send phase 3 keeps using the mailbox.

An SMI can interrupt the driver at any point, and SMM then uses the same
controller for the option window. SMM waits for a running cycle and restores
the address and data registers, but not the status bits of a finished cycle.
The driver must therefore:

- start each cycle with a single register write, after the address and data;
- read back what it wrote, and not rely on the status bits alone;
- repeat a cycle whose result is missing or wrong;
- write `commit` last, after the rest was read back.

If a write still fails, the driver closes the window. Until the next boot it
must not report a change as saved, even one that matches its copy, because the
flash may hold either value.

An option that a hotkey changes shows its new value to the operating system
only after the next boot.

## Payload build

With `ASS`, the EDK2 recipe passes
`-D VARIABLE_SUPPORT=SPI -D ASS=TRUE`. The EDK2 revisions that coreboot
offers by default have no ASS client. The builder selects a repository
and revision that implement the ASS mailbox and, for capsule updates,
the capsule commands below and payload-side capsule authentication.

With ASS, coreboot omits `LB_TAG_SMMSTOREV2` because its block count
advertises writable storage. SMMSTORE still accepts raw reads and
refuses writes, clears and full-flash access. Payloads must use the
ASS mailbox to read and write variables.

An EDK2 payload that looks for `MemoryTypeInformation` in SMMSTORE at
X64 entry falls back to its defaults. The EDK2 recipe in coreboot uses
IA32 entry, which skips that lookup.

With `DRIVERS_EFI_UPDATE_CAPSULES` the EDK2 recipe also sets
`PcdCapsuleInRamSupport` to `FALSE`, so EDK2 reports an unsupported in-RAM
capsule instead of storing a pointer that coreboot ignores. A capsule
arrives on disk: the disk delivery bit in `OsIndications` selects
flash-update boot mode. It cannot carry embedded drivers, because the payload
tells ASS ReadyToBoot before it loads one, and ASS then refuses the capsule.
See [Capsule trust model](#capsule-trust-model).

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
| `EFI_INVALID_PARAMETER` | 0x80000002 | bad size, name, attributes or phase; bad capsule or header size |
| `EFI_UNSUPPORTED` | 0x80000003 | unknown command or attributes; authenticated variable other than PK, KEK, db, dbx and dbt |
| `EFI_BUFFER_TOO_SMALL` | 0x80000005 | GET and GET_NEXT; the answer holds the size needed |
| `EFI_DEVICE_ERROR` | 0x80000007 | service not started, store failed, flash not allowed; capsule block that differs under a protected range or could not be written |
| `EFI_WRITE_PROTECTED` | 0x80000008 | locked or read-only variable; policy after ReadyToBoot; capsule that targets only SMMSTORE |
| `EFI_OUT_OF_RESOURCES` | 0x80000009 | store or policy table full |
| `EFI_NOT_FOUND` | 0x8000000e | no such variable; end of GET_NEXT |
| `EFI_ACCESS_DENIED` | 0x8000000f | memory overwrite request lock is held; capsule command after ReadyToBoot, with the wrong token, out of order or while another capsule is open; capsule address outside the permitted RAM |
| `EFI_ALREADY_STARTED` | 0x80000014 | the name already has a policy |
| `EFI_INCOMPATIBLE_VERSION` | 0x80000019 | incoming flash map has no SMMSTORE or places it elsewhere; incoming flash descriptor has another BIOS region |
| `EFI_SECURITY_VIOLATION` | 0x8000001a | Secure Boot key that is malformed, or that the payload may not change (see [Phases](#phases)); Custom Mode or `SecureBootEnable` after ReadyToBoot; capsule has another image GUID or is too small for its image header and region list; installed BIOS region outside the flash |
| `EFI_COMPROMISED_DATA` | 0x80000021 | malformed capsule header or region list; flash map missing or malformed; installed flash map places SMMSTORE elsewhere |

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
| 0 | 4 | `phase` | in: 1, 2 or 3 |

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

With `DRIVERS_EFI_UPDATE_CAPSULES`, ASS also serves the capsule commands.
Without it, after S3 resume, or if the capsule service could not be set
up, they return `EFI_UNSUPPORTED`.

`ASS_CMD_CAPSULE_INFO` (0x10), `struct ass_params_capsule_info`, 8 bytes
each way. It still answers after ReadyToBoot, until S3 resume:

| Offset | Size | Field | Direction |
|---:|---:|---|---|
| 0 | 4 | `flash_size` | out: size of the flash in bytes |
| 4 | 4 | `block_size` | out: bytes that one PROGRAM covers |

`ASS_CMD_CAPSULE_BEGIN` (0x11), `struct ass_params_capsule_begin`:

| Offset | Size | Field | Direction |
|---:|---:|---|---|
| 0 | 8 | `address` | in: physical address of the signed data |
| 8 | 4 | `size` | in: bytes of signed data |
| 12 | 4 | `header_size` | in: bytes of the image header, 32 |
| 16 | 4 | `transaction` | out: token for PROGRAM and CLOSE |

BEGIN sends 20 bytes and the answer has 20 bytes.

`ASS_CMD_CAPSULE_PROGRAM` (0x12), `struct ass_params_capsule_program`:

| Offset | Size | Field | Direction |
|---:|---:|---|---|
| 0 | 4 | `transaction` | in: token from BEGIN |
| 4 | 4 | `block` | in: the block to program; blocks go in order |

`ASS_CMD_CAPSULE_CLOSE` (0x13), `struct ass_params_capsule_close`:

| Offset | Size | Field | Direction |
|---:|---:|---|---|
| 0 | 4 | `transaction` | in: token from BEGIN |

### Phases

| Phase | Entered by | Effect |
|---|---|---|
| 0, boot | cold boot | Firmware counts as a present user. Policies can be added. |
| 1, `ASS_PHASE_READY_TO_BOOT` | SET_PHASE(1) | Policy registration ends. Custom Mode no longer allows unsigned Secure Boot changes. The default key variables (`PKDefault` and the others) become read-only. The memory overwrite request lock is sealed. Capsule programming ends. The store is rewritten if little space is left. |
| 2, `ASS_PHASE_RUNTIME` | SET_PHASE(2), or S3 resume | Only variables with `EFI_VARIABLE_RUNTIME_ACCESS` are visible. Volatile variables cannot be created or changed. |
| 3, `ASS_PHASE_CLOSED` | SET_PHASE(3) after phase 2, only with locked ranges | ASS refuses every request. The payload's driver owns the runtime window. |

A UEFI payload sends phase 1 at ReadyToBoot and phase 2 at
ExitBootServices. Phases only move forward. A phase that has passed
returns success and changes nothing. Phase 2 sent first also does the work
of phase 1. A phase applies its restrictions even when its work fails. With
`SECURITY_FAIL_CLOSED`, SET_PHASE then returns the error. Without it,
coreboot logs the failure and SET_PHASE returns success.

ASS learns of both events only from the payload. If a phase is not sent, its
restrictions do not apply. The variable driver that EDK2 runs in SMM depends on
the same messages.

With locked ranges, a phase always returns the error if the store could not be
locked, and coreboot resets the board if it cannot lock the flash at phase 2.
If the store locks but the windows are not ready, later changes to nonvolatile
variables fail until the next boot.

Before ReadyToBoot, the payload can write PK, KEK, db, dbx and dbt without a
signature, if there is no PK or Custom Mode is on. ASS refuses every other
write to them, so the operating system can never change a key. ASS checks only
the layout of the signature lists, and the payload must check that the
certificates are usable.

### Keys in CBFS

With `ASS_SECURE_BOOT_KEYS`, the build puts PK, KEK, db and dbx into CBFS as
`secureboot/PK` and the others, and ASS serves them as the keys. A firmware
update then brings new keys and revocations to every system that uses them.
`VendorKeys` reads 1 while they are in use. `ASS_SECURE_BOOT_PK`,
`ASS_SECURE_BOOT_KEK`, `ASS_SECURE_BOOT_DB` and `ASS_SECURE_BOOT_DBX` name the
files to build them from. By default these are Microsoft's, from the submodule
in `3rdparty/secureboot_objects`. The default dbx is Microsoft's last update
signed with the 2011 KEK, plus the entries that its 2023 update adds. The four
results must fit in 64 KiB, or the build fails.

When the payload changes one of these keys, ASS first stores all of them, and
the stored keys are used from then on. The NV|BS variable `CustomKeys`, in the
Custom Mode namespace, records the choice: 1 for stored keys, 0 for those
from CBFS. The payload sets it to 0 before ReadyToBoot to return to the keys in
CBFS, and ASS then deletes the stored ones. On the first boot of this firmware
a store has no `CustomKeys`. It keeps its keys if its PK, KEK or db holds an
entry that the same variable in CBFS lacks. An entry of its KEK may be in db in
CBFS instead. Otherwise it goes to the keys in CBFS, which also brings back
entries that the user had removed, replaces its dbx and deletes its dbt: the
store doesn't show which changes came from the user. Firmware built without the
keys deletes `CustomKeys`, so that its payload can enrol its own.

The payload decides whether Secure Boot starts on. If there is no
`SecureBootEnable` while the keys in CBFS are in use, Secure Boot is on, so a
payload that wants it off writes 0 early on that boot.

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

Capsules can't be combined with `VBOOT_SLOTS_RW_AB` or PSP A/B recovery.

ASS is not available where SMM is disabled before the operating system
starts. It fits in a TSEG of 8 MiB; see [Cost](#cost).

With ROM Armor, the PSP accepts flash writes only from SMM. It restricts
them to the variable store unless the board booted in flash-update mode, so
a capsule sent on any other boot fails at its first block and changes
nothing. If only the first 16 MiB of a larger flash are mapped, BEGIN
refuses a capsule that reaches beyond them. ASS does not check that the data
fabric is locked. Select `SOC_AMD_COMMON_BLOCK_PSP_DF_LOCK` where the PSP
supports it.

Capsules are programmed in blocks of 64 KiB, so place the regions that a capsule
replaces on 64 KiB boundaries. ASS refuses a capsule that would change a block
under a protected range.

`configs/config.starlabs_lite_adl.ass` builds ASS for one board.

ASS has run on QEMU q35, on the Star Labs Byte (Intel Twin Lake) and on an AMD
Phoenix laptop, the Star Labs StarFighter, whose board code is not in this tree.

## Cost

ASS reserves 960 KiB of SMRAM (`SMM_ASS_SMRAM_SIZE`) and keeps it across S3,
or 1 MiB with the keys in CBFS, which adds a 64 KiB copy of them. With an
`SMMSTORE` of 512 KiB it holds:

| Size | Use |
|---:|---|
| 256 KiB | a copy of the bank in use, which serves every read |
| 256 KiB | room to rewrite a bank, and for two blocks of a capsule |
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
- program flash through the capsule requests;
- leave a store that the next boot cannot read.

ASS treats every request as hostile. It reads the two header fields once and
works on a copy in SMRAM. It never follows a pointer from a request, except
the address of a capsule, which it accepts only before ReadyToBoot and only in
RAM outside SMRAM and the mailbox.

A capsule is programmed before ReadyToBoot, when only the payload runs, and
payloads such as EDK2 already check its signature. See
[Capsule trust model](#capsule-trust-model).

These are out of scope:

- an attacker who controls coreboot or the payload. They decide what is
  trusted before ReadyToBoot;
- an attacker with a programmer on the flash chip. ASS does not detect that an
  old copy of the store was put back;
- denial of service, such as filling the store;
- the platform's own protection. ASS relies on the BIOS write protection, the
  SMRAM lock and SMRR, which other code sets up.

## Capsule trust model

ASS does not verify capsule signatures. The payload authenticates the
capsule before it sends BEGIN and checks the version before it sends
PROGRAM. ASS cannot tell whether the payload did either. BEGIN does not
carry the signature, and ASS does not read the version fields of the
image header, so it does not stop a downgrade.

On BEGIN, ASS checks only that the write plan fits the flash layout:

- The capsule lies in RAM between 1 MiB and the top of CBMEM, outside
  the mailbox and SMRAM.
- The image header has the expected signature and size and carries the
  image GUID from `DRIVERS_EFI_MAIN_FW_GUID`. The GUID is public, so
  this stops a capsule for another board, not a forged one.
- The data is larger than `ROM_SIZE` by at most 64 KiB, which holds the
  image header and the region list.
- The installed flash map and the incoming one both place SMMSTORE where
  this build has it.
- The plan holds the regions named in the capsule's region list, if each
  has the same offset and size in both flash maps. Otherwise the plan is
  the installed BIOS region, and an incoming flash descriptor with a
  usable BIOS region must agree with it.
- A plan that lies wholly inside SMMSTORE is refused.
- Every planned 64 KiB block that a flash protected range covers already
  holds the incoming data, and ASS can read the last byte of every
  planned block. If not, BEGIN fails before any write.

ASS keeps the plan in SMRAM and copies each block there before it writes
it. The capsule itself stays in RAM that the payload can change, so ASS
does not tie the data it programs to the data the payload verified.

PROGRAM takes one block per request, in order. ASS skips SMMSTORE
blocks, only compares blocks under a protected range, and erases, writes
and reads back the others with the SPI write window open in SMM. After a
failed block, ASS refuses BEGIN and PROGRAM until the payload sends
CLOSE. ASS does not restore the blocks it has already programmed, after a
failed block or a power cut, so the board may not start.

Code that can write the mailbox and raise the APM SMI before ReadyToBoot
is delivered can make ASS program any image that passes these checks,
signed or not. That is the payload, and anything the payload runs before
then. The checks keep such an image out of the variable store and out of
flash under a protected range, and limit it to regions that match in
both flash maps or to the BIOS region. They do not make the image
authentic. If the payload is compromised or skips its checks, ASS adds
no second check.

Once the payload has sent ReadyToBoot or ExitBootServices, ASS refuses
BEGIN, PROGRAM and CLOSE. An attacker with ring-0 code at runtime
therefore cannot:

- program flash through the capsule requests. Only INFO still answers,
  with the flash and block sizes, until S3 resume;
- change the variable store through a capsule, before or after
  ReadyToBoot.

The same attacker can:

- write a capsule to the EFI system partition and set the disk delivery
  bit in `OsIndications`, as an operating system does to request an
  update. The next boot is a flash-update boot and the payload processes
  the capsule. Only the payload's signature check decides whether ASS is
  asked to program it;
- offer an older capsule with a valid signature. Only the payload's
  version check stops that downgrade.

The runtime refusal depends on the payload delivering ReadyToBoot or
ExitBootServices before it starts code it does not trust. ASS learns of
these events only from the payload. If neither is delivered, the capsule
requests stay available.
