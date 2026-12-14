# Authorised SMM Service

The Authorised SMM Service (ASS) serves EFI variables from coreboot's SMM
handler. A payload discovers the service through the
`LB_TAG_EFI_VARIABLE_SERVICE` coreboot table entry. The entry is written
with the table once ramstage hands the mailbox to SMM. This happens
before SMM finalization starts the service. If the service fails to
start, SMM answers every request with `EFI_DEVICE_ERROR`.
The entry publishes revision 1 of the mailbox in
`commonlib/bsd/ass_mailbox.h`.

The store lives in SMM because only SMM can write the flash once the
platform's flash protections are set. A payload or operating system that
asks to change a variable cannot bypass the signature checks or write the
store directly.

## Terms

| Term | Meaning |
|---|---|
| store | The EDK2 authenticated variable store in the first half of the `SMMSTORE` flash region. ASS keeps a second, volatile store in SMRAM. |
| block | One erase unit of the region: 4 KiB. A legacy store, written by EDK2 through SMMSTORE, is in 64 KiB blocks. |
| record | One variable in the store: a header with a state byte, then the name and the data. |
| workspace | The last block of the first half. It holds EDK2's fault-tolerant write (FTW) queue, which says how far a rewrite of the store got. |
| spare | The second half of the region. A rewrite goes to the spare first and is then copied over the store. |
| phase | How far boot has gone. See [Phases](#phases). |

## Store

ASS keeps its store in 4 KiB blocks. The build fails if
`SMMSTORE_BLOCK_SIZE` is anything else. On the first cold boot with a
legacy store, ASS logs a warning, does one of the following and reboots:

- With `ASS_CONVERT_EDK2_VS`, which is the default, it converts the
  store to 4 KiB blocks and keeps the variables. It initializes the new
  workspace before retiring the migration journal, then imports missing
  metadata after the reboot. A region smaller than 256 KiB, or not a
  multiple of 128 KiB, cannot be converted. Its store stays in 64 KiB
  blocks.
- Without `ASS_CONVERT_EDK2_VS`, it erases the store and starts an empty
  one. Every variable is lost, including the Secure Boot keys and the
  boot order. `SECURITY_FAIL_CLOSED` does not change this.

On cold boot, ASS finishes an interrupted rewrite from the workspace.
Direct firmware option writes require a clean workspace. A region whose
store and spare have no recognizable header, and whose workspace is
erased, is reinitialized. Any other store that
cannot be recovered is left untouched and the service does not start,
because the spare may hold the only complete copy. The service survives
S3 resume. Time-authenticated variables must be non-volatile; ASS
refuses a volatile one.

ASS reads a damaged store as EDK2 does. A record header that was never
given a state, with another record straight after it, counts as a header
with no name and no data. A record with an unknown state, or with a
malformed name, attribute or padding, is stepped over and the variable in
it is lost. ASS rewrites the store without such records when it opens
it. With `SECURITY_FAIL_CLOSED`, ASS refuses a store that holds a damaged
record instead. In every build, an interrupted write at the end of the
store is erased.

With `DRIVERS_EFI_UPDATE_CAPSULES`, the payload authenticates the capsule
before sending BEGIN and checks its version policy before sending PROGRAM.
ASS refuses capsule programming once ReadyToBoot
has been delivered and abandons an open capsule at that point. It hashes
every source block when it accepts a capsule and checks each block again
when it reads it, so the payload cannot change the capsule afterwards.
ASS checks the installed and incoming flash maps and requires both maps
to agree with the live SMMSTORE geometry. An absent region list, or a
listed incoming region that is missing, moved or resized in the
installed layout, selects the installed BIOS window. A usable incoming
descriptor must agree with that window. ASS skips SMMSTORE blocks and
applies the platform flash protections. The capsule must lie in RAM between 1 MiB
and the top of CBMEM, outside the mailbox and SMRAM. With capsules enabled,
ASS selects `DRIVERS_EFI_CAPSULE_ON_DISK_SUPPORT`. The disk delivery bit
in `OsIndications` selects flash-update boot mode. ASS skips the scan
for capsule pointers in RAM.

ASS always checks that it can protect itself. If a check fails, coreboot
logs the failure and the service does not start. The exception is a CPU
without SMM code access checking, where ASS logs a warning and still
starts. If only the capsule service cannot be set up, ASS refuses capsule
requests and still serves variables. With `SECURITY_FAIL_CLOSED`, a failed
check stops boot. ASS does not change the BIOS Lock policy of the
platform.

ASS logs why it did not start, why it refused a store, and when it
erased, rewrote or converted one. It also logs a refused signature, but
never a variable's name or data. Messages from SMM need `DEBUG_SMI`.

| Service state | Entered | Requests |
|---|---|---|
| not initialized | reset and S3 resume | `EFI_DEVICE_ERROR` |
| ready | SMM finalization opened or resumed the store | served |
| failed | a check or the store failed during finalization | `EFI_DEVICE_ERROR` |

## Payload build

With `ASS`, the EDK2 recipe passes
`-D VARIABLE_SUPPORT=SPI -D ASS=TRUE`. The builder selects a repository
and revision that implement the ASS mailbox and, for capsule updates,
the capsule commands below and payload-side capsule authentication.
The `LB_TAG_SMMSTOREV2` entry remains available for raw reads. ASS
refuses its writes, clears and full-flash access.
With `DRIVERS_EFI_UPDATE_CAPSULES` the EDK2 recipe also sets
`PcdCapsuleInRamSupport` to `FALSE`, so EDK2 reports an unsupported in-RAM
capsule instead of storing a pointer that coreboot ignores.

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

The mailbox is 128 KiB of reserved RAM below 4 GiB. Its address does
not change across S3. SMM takes the address from ramstage, never from
the payload.

### Sending a request

All fields are little endian and the structs are packed. A name is
NUL-terminated UCS-2 and its size counts the terminator. A GUID is the
16 bytes of an `EFI_GUID`. Attributes are the UEFI `EFI_VARIABLE_*` bits.

`struct ass_mailbox`:

| Offset | Size | Field | Meaning |
|---:|---:|---|---|
| 0 | 4 | `command` | in: the command; SMM writes 0 when it answers |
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
`EFI_INVALID_PARAMETER` and leaves the mailbox alone. Because ASS clears
`command` when it answers, a second trigger without a new request
returns `EFI_UNSUPPORTED` and does nothing. The payload sends one
request at a time and does nothing on S3 resume.

| Status | `%eax` | Returned for |
|---|---|---|
| `EFI_SUCCESS` | 0x00000000 | |
| `EFI_INVALID_PARAMETER` | 0x80000002 | bad size, name, attributes or phase |
| `EFI_UNSUPPORTED` | 0x80000003 | unknown command or attributes |
| `EFI_BUFFER_TOO_SMALL` | 0x80000005 | GET and GET_NEXT; the answer holds the size needed |
| `EFI_DEVICE_ERROR` | 0x80000007 | service not started, store failed, flash not allowed |
| `EFI_WRITE_PROTECTED` | 0x80000008 | locked or read-only variable; verifier not built; policy after ReadyToBoot |
| `EFI_OUT_OF_RESOURCES` | 0x80000009 | store or policy table full |
| `EFI_NOT_FOUND` | 0x8000000e | no such variable; end of GET_NEXT |
| `EFI_ACCESS_DENIED` | 0x8000000f | memory overwrite request lock is held; capsule command after ReadyToBoot, with the wrong token or while another capsule is open |
| `EFI_ALREADY_STARTED` | 0x80000014 | the name already has a policy |
| `EFI_INCOMPATIBLE_VERSION` | 0x80000019 | capsule does not fit the installed flash layout |
| `EFI_SECURITY_VIOLATION` | 0x8000001a | signature or presence check failed; capsule changed after BEGIN |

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
UEFI SetVariable, including append, delete and time-based authenticated
writes. A variable's name and data together are at most 131,036 bytes,
so that every variable can be read back.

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
cold boot. A request is at most 512 bytes and ASS holds 128 policies.

With `DRIVERS_EFI_UPDATE_CAPSULES`, ASS also serves the capsule commands.
Without it, or if the capsule service could not be set up, they return
`EFI_UNSUPPORTED`.

`ASS_CMD_CAPSULE_INFO` (0x10), `struct ass_params_capsule_info`, 8 bytes
each way. It still answers after ReadyToBoot:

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
| 16 | 4 | `signature_size` | in: bytes of signature that follow, not 0 |
| 20 | 4 | `transaction` | out: token for PROGRAM and CLOSE |
| 24 | `signature_size` | signature | in: ASS does not read it |

The answer has 24 bytes.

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
| 1, `ASS_PHASE_READY_TO_BOOT` | SET_PHASE(1) | Policy registration ends. Unsigned Secure Boot changes stop. The default key variables (`PKDefault` and the others) become read-only. The memory overwrite request lock is sealed. An open capsule is abandoned and capsule programming ends. `VarErrorFlag` is maintained. The store is reclaimed if little space is left. coreboot's own SMM code stops reading options from the store. |
| 2, `ASS_PHASE_RUNTIME` | SET_PHASE(2), or S3 resume | Only variables with `EFI_VARIABLE_RUNTIME_ACCESS` are visible. Volatile variables cannot be created or changed. |

A UEFI payload sends phase 1 at ReadyToBoot and phase 2 at
ExitBootServices. Phases only move forward. A phase that has passed
returns success and changes nothing. Phase 2 sent first also does the
work of phase 1. A phase applies its restrictions even when its work
fails. With `SECURITY_FAIL_CLOSED`, SET_PHASE then returns the error.
Without it, coreboot logs the failure and SET_PHASE returns success.

On cold boot, SMM finalization requests a reboot before the payload runs
if it converts or erases a legacy store or reinitializes the region.
When it copies a committed spare over the store, it requests a reboot
only after the workspace is clean and the recovered store opens, so that
early firmware reads options from the recovered store. Without
`SECURITY_FAIL_CLOSED`, coreboot reports any other finalization error and
honors the reboot. With it, the error stops boot.

`ASS_UEFI_VERIFIER` builds the signature verifier. Without it, ASS refuses
every time-authenticated write. `ASS_CHECK_SB_OBJECTS` also accepts signed
updates to PK, KEK, db, dbx and dbt. Without it, ASS refuses writes to
them. As in EDK2, Setup Mode, or Custom Mode with a present user, accepts
these updates without a signature. A signature may carry certificate
revocation lists. As in EDK2, ASS does not use them.

ASS supports only Intel SoCs with the common SMM and fast SPI blocks. It
keeps its state in 4 MiB of TSEG, and the build fails if TSEG leaves no
room for it.

ASS uses the `3rdparty/mbedtls` submodule, which the build checks out when
ASS is selected. `configs/config.starlabs_lite_adl.ass` builds ASS for one
board.

## Capsule trust model

ASS does not verify capsule signatures. The payload authenticates the
capsule before it sends BEGIN and checks the version before it sends
PROGRAM. ASS cannot tell whether the payload did either. It never reads
the signature, and it does not read the version fields of the image
header, so it does not stop a downgrade.

On BEGIN, ASS checks only that the write plan fits the flash layout:

- The capsule lies in RAM between 1 MiB and the top of CBMEM, outside
  the mailbox and SMRAM.
- The image header has the expected signature and size and carries the
  image GUID from `DRIVERS_EFI_MAIN_FW_GUID`. The GUID is public, so
  this guards against a capsule for another board, not against forgery.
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
  holds the incoming data. If not, BEGIN fails before any write.

ASS records a SHA-256 hash of every 64 KiB block of the capsule in SMRAM
on BEGIN and checks the block against it on every later read. The hashes
are taken when ASS accepts the capsule, not when the payload verified
it. They show that ASS programs the data it planned from. They do not
tie that data to the signature the payload checked.

PROGRAM takes one block per request, in order. ASS skips SMMSTORE
blocks, only compares blocks under a protected range, and erases, writes
and reads back the others with the SPI write window open in SMM. A block
that fails ends the transaction. ASS does not restore the blocks it
has already programmed.

Code that can write the mailbox and raise the APM SMI before ReadyToBoot
is delivered can make ASS program any image that passes these checks,
signed or not. That is the payload, and anything the payload runs before
then. The checks keep such an image out of the variable store and out of
flash under a protected range, and limit it to regions that match in
both flash maps or to the BIOS region. They do not make the image
authentic. If the payload is compromised or skips its checks, ASS adds
no second check.

Once the payload has sent ReadyToBoot or ExitBootServices, ASS refuses
BEGIN, PROGRAM and CLOSE and abandons an open capsule. An attacker with
ring-0 code at runtime therefore cannot:

- program flash through the capsule requests. Only INFO still answers,
  with the flash and block sizes;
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
