# Authorised SMM Service

ASS serves EFI variables from coreboot's SMM handler. A payload discovers the
service through the `LB_TAG_EFI_VARIABLE_SERVICE` coreboot table entry after
SMM finalization. It publishes revision 1 of the mailbox defined in
`src/include/efi_variable_service.h`. EFI messages use fixed-width fields
on both IA32 and X64 SMM. The edIIe revision 1 client uses this interface.

The native backend uses the existing authenticated EFI store format, including
stores created by Star Labs EDK2 26.10. It can recover pending writes and
finish migration from legacy 64 KiB blocks to 4 KiB blocks on cold boot.
Reinitialization is reserved for stores that the recovery path determines
cannot be recovered. Intel can retain the variable service over S3. The
Phoenix openSIL configuration currently supports cold boot.

With capsule updates enabled, coreboot verifies a detached ML-DSA-65 CMS
signature against the configured public certificate before allowing any
capsule block to be erased or written. Coreboot selects the write ranges and
applies the platform flash protections. RSA signatures remain supported for
authenticated variables.

Run the capsule dispatch regression with
`make -f tests/drivers/native-capsule/Makefile test`. The test uses a temporary
certificate from an OpenSSL build with ML-DSA support.
