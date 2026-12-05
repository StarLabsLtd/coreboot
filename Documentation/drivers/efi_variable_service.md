# Authorised SMM Service

The Authorised SMM Service (ASS) serves EFI variables from coreboot's SMM
handler. A payload discovers the service through the
`LB_TAG_EFI_VARIABLE_SERVICE` coreboot table entry after SMM finalization.
It publishes revision 1 of the mailbox defined in
`src/include/efi_variable_service.h`. EFI messages use the IA32 MM layout
for both IA32 and X64 payloads.

The native backend uses the existing authenticated EFI store format. It
recovers interrupted fault-tolerant writes (FTW) and converts legacy 64 KiB
blocks to 4 KiB blocks on cold boot. A store whose primary and spare have
no recognizable header, and whose fault-tolerant write area is erased, is
reinitialized. Any other store that cannot be recovered is left untouched
and the service is not published, because the spare may hold the only
complete copy. The service survives S3 resume.

With `DRIVERS_EFI_UPDATE_CAPSULES`, ASS programs capsules but does not
check their signatures, so the code that hands a capsule to ASS must
authenticate it first. ASS refuses capsule programming once ReadyToBoot
has been delivered and abandons an open capsule at that point. It hashes
every source block when it accepts a capsule and checks each block again
when it reads it, so the payload cannot change the capsule afterwards.
The write ranges come from the running flash map, and coreboot applies
the platform flash protections. The capsule must lie in RAM between 1 MiB
and the top of CBMEM, outside the mailbox and SMRAM. With capsules enabled,
ASS requires `DRIVERS_EFI_CAPSULE_ON_DISK_SUPPORT` and does not scan RAM
for capsule pointers.

ASS always checks that it can protect itself. If a check fails, coreboot
logs the failure and does not publish the service. If only the capsule
service cannot be set up, coreboot withdraws the capsule records and still
publishes the variable service. With `SECURITY_FAIL_CLOSED`, a failed check
stops boot. ASS does not change the BIOS Lock policy of the platform.

## Payload build

With `ASS`, `payloads/external/edk2/Makefile` builds the EDK2 payload with
`-D VARIABLE_SUPPORT=SPI -D ASS=TRUE` instead of the SMMSTORE client, which
ASS refuses. With `DRIVERS_EFI_UPDATE_CAPSULES` it also sets
`PcdCapsuleInRamSupport` to `FALSE`, so EDK2 reports an unsupported in-RAM
capsule instead of storing a pointer that coreboot ignores.

## Test

Run the capsule dispatch regression with
`make -f tests/drivers/native-capsule/Makefile test`. On a synthetic image
and flash map, with a programmer that counts writes instead of making them,
the test checks the write ranges chosen for a capsule, the fallback to the
BIOS region when the flash map has no entry, that a capsule changed after
ASS accepted it is refused before any flash write, and that no capsule
request except the information request is accepted after ReadyToBoot.
