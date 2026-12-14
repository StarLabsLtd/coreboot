# Authorised SMM Service

The Authorised SMM Service (ASS) serves EFI variables from coreboot's SMM
handler. A payload discovers the service through the
`LB_TAG_EFI_VARIABLE_SERVICE` coreboot table entry. The entry is written
with the table, before SMM finalization starts the service, so a service
that fails to start answers every request with an error.
It publishes revision 1 of the mailbox defined in
`src/include/efi_variable_service.h`. EFI messages use the IA32 MM layout
for both IA32 and X64 payloads.

The store lives in SMM because only SMM can write the flash once the
platform's flash protections are set. A payload or operating system that
asks to change a variable cannot bypass the signature checks or write the
store directly.

The store uses the existing authenticated EFI store format. ASS
recovers interrupted fault-tolerant writes (FTW) and converts legacy 64 KiB
blocks to 4 KiB blocks on cold boot. A store whose primary and spare have
no recognizable header, and whose fault-tolerant write area is erased, is
reinitialized. Any other store that cannot be recovered is left untouched
and the service does not start, because the spare may hold the only
complete copy. The service survives S3 resume. Time-authenticated
variables must be non-volatile; ASS refuses a volatile one.

With `DRIVERS_EFI_UPDATE_CAPSULES`, ASS programs capsules but does not
check their signatures, so the code that hands a capsule to ASS must
authenticate it first. ASS refuses capsule programming once ReadyToBoot
has been delivered and abandons an open capsule at that point. It hashes
every source block when it accepts a capsule and checks each block again
when it reads it, so the payload cannot change the capsule afterwards.
The write ranges come from the running flash map, and coreboot applies
the platform flash protections. The capsule must lie in RAM between 1 MiB
and the top of CBMEM, outside the mailbox and SMRAM. With capsules enabled,
ASS selects `DRIVERS_EFI_CAPSULE_ON_DISK_SUPPORT` and does not scan RAM
for capsule pointers.

ASS always checks that it can protect itself. If a check fails, coreboot
logs the failure and the service does not start. The exception is a CPU
without SMM code access checking, where ASS logs a warning and still
starts. If only the capsule service cannot be set up, ASS refuses capsule
requests and still serves variables. With `SECURITY_FAIL_CLOSED`, a failed
check stops boot. ASS does not change the BIOS Lock policy of the
platform.

## Payload build

With `ASS`, `payloads/external/edk2/Makefile` builds the EDK2 payload with
`-D VARIABLE_SUPPORT=SPI -D ASS=TRUE` instead of the SMMSTORE client, which
ASS refuses. With `DRIVERS_EFI_UPDATE_CAPSULES` it also sets
`PcdCapsuleInRamSupport` to `FALSE`, so EDK2 reports an unsupported in-RAM
capsule instead of storing a pointer that coreboot ignores.

## Payload interface

The `LB_TAG_EFI_VARIABLE_SERVICE` entry gives the APM command and the
address and size of the mailbox. The mailbox is a 4 KiB header from
`struct efi_variable_service_buffer` followed by up to 128 KiB of message.
To send a request, the payload writes an IA32 `EFI_MM_COMMUNICATE_HEADER`
message after the header, sets `message_size` and a new `transaction`,
sets `state` to `EFI_VARIABLE_SERVICE_BUFFER_REQUEST` and writes the APM
command. ASS copies the message into SMRAM before it reads it. It serves
only a buffer in the request state, then writes the answer, `status` and
`response_size` and sets `state` to `EFI_VARIABLE_SERVICE_BUFFER_RESPONSE`.
ASS ignores a buffer in any other state. `status` and the status fields in
the messages carry a 32-bit IA32 `EFI_STATUS`, with the error bit in
bit 31.

ASS accepts these messages:

- `gEfiSmmVariableProtocolGuid` with the EDK2 functions GetVariable,
  GetNextVariableName, SetVariable, QueryVariableInfo, ReadyToBoot,
  ExitBootService, LockVariable, VarCheckVariablePropertyGet and
  GetPayloadSize. VarCheck properties can be read but not set.
- `gVarCheckPolicyLibMmiHandlerGuid` with Disable, IsEnabled, Register and
  Lock. Dump and query commands are not supported.
- One-byte notifications, whose only byte is zero, for service ready,
  EndOfDxe, ReadyToLock, ReadyToBoot and ExitBootServices. The last
  four must arrive in this order, but ExitBootServices may follow ReadyToLock
  directly. A notification that comes again is ignored.
- `3e1d76c8-eafd-4619-b50b-e77bd1839d9d` for capsules, when
  `DRIVERS_EFI_UPDATE_CAPSULES` is enabled.

The message layouts are in `src/drivers/efi_variable_service/wire.h` and
`ass_capsule.h`. The service-ready notification uses the ASS GUID
`f4fc98d5-f719-4e49-88f4-77cdcdb9fb55`; the other notifications use the
EDK2 event GUIDs. A notification out of order returns
`EFI_ACCESS_DENIED`, but still applies the locks of the phase it
announces.

When SMM finalization converts a 64 KiB store to 4 KiB blocks, or
reinitializes an unrecoverable store, coreboot reboots before the payload
runs.

`ASS_UEFI_VERIFIER` builds the signature verifier. Without it, ASS refuses
every time-authenticated write. `ASS_CHECK_SB_OBJECTS` also accepts signed
updates to PK, KEK, db, dbx and dbt. Without it, ASS refuses writes to
them. As in EDK2, Setup Mode, or Custom Mode with a present user, accepts
these updates without a signature.

ASS supports only Intel SoCs with the common SMM and fast SPI blocks. It
keeps its state in 4 MiB of TSEG, and the build fails if TSEG leaves no
room for it.
