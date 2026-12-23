# Star Labs verified boot

Verified boot is enabled by default on the boards with a discrete TPM: HZ,
B5, B6, B62, B7-N, B7-U, B8, F1 and F2. Release configuration, including
firmware GUIDs, is maintained outside this repository because it contains
board blobs and signing inputs.

The release configuration selects the board's `vboot.fmd`, TPM-backed anti-rollback,
primary-flash VBNV, measured boot, controller protection, the post-lockdown
VBNV completion callbacks and the routine capsule region set:

```
EC RW_NVRAM FW_MAIN_A RW_FWID_A VBLOCK_A
```

Before a release build, provide the board's FSP, descriptor, ME and EC
blobs, the release `CONFIG_LOCALVERSION`, the matching keyblock version
and the signing inputs below. EDK2 releases also require an approved
40-character `CONFIG_EDK2_TAG_OR_REV`, a clean tracked checkout and
pinned submodules. The build stages the configured bootsplash at
`MdeModulePkg/Logo/Logo.bmp` and restores the original when it exits.
The release policy rejects mocked secdata, disabled rollback protection
and GBB flags that force developer boot.

The single-slot layout has one signed RW slot and an immutable recovery
image. Intel Fast SPI locks the controller range for `WP_RO`. B8 also
requires external programming and verification of the Fudan chip's
status register 2.

B5, B7-N, B8 and HZ use a 4 MiB, top-aligned `WP_RO`; B6, B62, B7-U, F1
and F2 use 8 MiB. Only B7-U, B8, F2 and HZ declare flash status-register
protection; the other boards rely on the controller alone. Qualify each
board's migration before publishing a conversion.

## bios_lock

`WP_RO` and SMM BIOS write protection follow the runtime `bios_lock` option.
With `bios_lock` off, coreboot leaves the boot media unlocked so the owner can
install other firmware, and verifies RW firmware against rollback version 0 so
older signed releases also boot. After a successful boot, the TPM firmware
version follows the running image. DAVE builds remove the option and keep both
protections on.

Routine single-slot capsules require an erased `RW_NVRAM`, clearing the
previous image's successful-boot result. The updated image records its
own result in ramstage after locking `WP_RO` and before EISS and the
BIOS write lock. Coreboot checks protection after lockdown and again
after SMM finalization. A failed check stops boot before the payload;
with `bios_lock` off the lock is skipped, not failed.

## Capsule reset requirement

The reset used to hand a capsule back to coreboot must reset the SPI vendor
capability lock. These release configurations use the Star Labs EDK2 payload,
whose warm-reset path consumes the FADT reset register. coreboot publishes the
CF9 system reset (`0x06`) there when `HAVE_CF9_RESET` is enabled, as it is for
all three systems.

Do not substitute a payload or capsule flow that performs only a CPU reset. The
reset must clear VCL so coreboot can program and lock the controller protected
range before launching the payload.

## Signing keys

The F2 release configuration must provide its matching release
`CONFIG_LOCALVERSION` and keyblock version, and the following provisioned
signing inputs. The current keyblock input is version 6665 for
release 26.09; the firmware preamble version can increase without changing the
keyblock's data-key version.

- `root_key.vbpubk`
- `recovery_key.vbpubk`
- `firmware_data_key.vbprivk`
- `firmware.keyblock`
- `kernel_subkey.vbpubk`

The build rejects the in-tree vboot development keys by default. For a
development image, explicitly set `STARLABS_VBOOT_ALLOW_TEST_KEYS=1`; never use
that override for a release image.

Set `STARLABS_VBOOT_KEY_DIR` to the directory holding these files before a
release build.

## Existing installations

A layout conversion is a separate, explicit capsule-build operation. Set
`CAPSULE_LAYOUT_TRANSITION=1` and `CAPSULE_GUID` to the installed normal
firmware's identity. The capsule signature binds that installed identity; the
new payload retains its distinct vboot identity. The builder verifies the
complete new image, its FMAP and its resident FMP driver. This operation replaces
the BIOS layout and requires the installed firmware's authenticated full-BIOS
update route. It is not an ordinary vboot update and does not provision permanent
chip write protection. Existing firmware compatibility and recovery must be
validated before conversion.

Read and validate the existing TPM firmware rollback index before selecting the
conversion version. Every signed RW slot in the target layout must meet that
floor. A valid capsule signature does not override vboot rollback checks. Do not
clear the TPM or disable rollback checks to make an older candidate boot; an
owner who wants older firmware turns `bios_lock` off instead. If the
firmware index is absent, the upstream factory-initialization path clears the
TPM before provisioning it. Customer conversion therefore needs an explicit
TPM-provisioning policy that accounts for existing TPM-backed credentials.

## F2 two-slot profile

The F2 verified-boot EDK2 profile uses one RW slot. The edIIe integration
enables `VBOOT_SLOTS_RW_AB` with Native ASS as the capsule owner. Its layout
has two equal RW slots and a 4 MiB recovery region. It requires a separate
capsule producer.

Firmware A/B capsules include both RW slot tuples:

```
FW_MAIN_A RW_FWID_A VBLOCK_A FW_MAIN_B RW_FWID_B VBLOCK_B
```

ASS authenticates the capsule and writes the inactive slot. It arms three
trial attempts only after programming and verifying the requested ranges.
An authenticated EC-only update leaves the trial state unchanged.

The A/B layout stores VBNV in two erase-aligned banks. It verifies each
new record before writing its commit word and keeps the latest committed
record when rolling over.

Near the end of `ExitBootServices`, edIIe asks ASS to acknowledge the
running slot. ASS checks it against VBNV, preserves any pending trial
for the other slot and skips acknowledgement on recovery and S3 resume.
A failed acknowledgement stops the handoff. This records firmware
handoff to the loader.

With `VBOOT_PRESERVE_FALLBACK_ROLLBACK_FLOOR`, the next successful boot
can advance the TPM firmware-version floor to the lower authenticated
version of the two slots. The alternate slot's root signature, preamble
and full body must verify. A missing or incomplete alternate leaves the
floor in place, and the floor never decreases. This policy runs in RO
and requires the layout conversion.

The vboot payload enables Secure Boot by default during initial key
enrollment and preserves the configured setting on existing installs.
SMM BIOS write protection is required.

## Measured boot

Strict measured boot requires TPM2 SHA-256 in EDK2, a valid firmware
event log and successful PCR7 policy measurements. The build reserves
ACPI NVS for the main event log and its truncation marker. Boot stops
if a required log cannot be imported or published in full. The strict
profile records platform-policy events in PCR 3.
