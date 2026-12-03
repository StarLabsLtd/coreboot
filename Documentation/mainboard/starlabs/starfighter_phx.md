# Star Labs StarFighter Mk II (AMD)

The StarFighter Mk II AMD (F2-A) uses an AMD Phoenix SoC, a 32 MiB SPI
flash chip and a Merlin embedded controller. coreboot uses openSIL for
silicon initialization. The board has a discrete SPI TPM, two NVMe slots,
WLAN and two USB4 ports.

## Building

Select Star Labs, StarFighter Mk II (AMD). The pinned Phoenix openSIL
submodule lacks some of the required interfaces. Use a revision with
`SIL_CONTEXT.ApobSize`, the NBIO inputs for the GNB IOAPIC address, HD
audio and USB4 PCIe tunnels, and the Tacoma legacy UART clock fix.

Set the options below. Supply the board files separately.

| Input | Option | File or directory |
| --- | --- | --- |
| AMD PSP and supporting firmware | `FIRMWARE_LOCATION` in `fw.cfg` | `3rdparty/amd_blobs/phoenix/psp/` |
| Board APCB files | `ADD_APCB_SOURCES`, `APCB_SOURCES_PATH` | Directory containing the three APCB files |
| Merlin EC image for F2-A | `EC_STARLABS_ITE_BIN_PATH` | `merlin-release.bin` |
| AMD IA32 PEI graphics driver | `DRIVERS_AMD_PEI_GOP_FILE` | `AmdIa32GenericGop.efi` |
| Board ATOMBIOS image | `VGA_BIOS_FILE` | `amd_vbios.rom` |

Initialize the `3rdparty/amd_blobs` submodule explicitly. The PSP file
list is in `src/mainboard/starlabs/phoenix/fw.cfg`. The
APCB directory must contain `APCB_FP7.bin`,
`APCB_FP7_DefaultRecovery.bin` and `APCB_FP7_Updatable.bin`. Use inputs
from the same supported F2-A firmware set. The graphics driver executes
with firmware privileges.

The AMD PEI GOP chooses the display mode. On success, coreboot passes
the framebuffer to the payload and publishes the updated ATOM image in
the ACPI VFCT. Boot can continue without a framebuffer.

## Updates

The default capsule manifest lists only `COREBOOT`. Include `AMDFW` when
changing the APCB. Include `EC` only with a matching EC image.

Check the manifest and flash layout before updating. If the manifest is
absent or a listed region is new, moves or changes size, the updater can
target the whole 32 MiB flash, including the EC. It skips `SMMSTORE`
blocks. A malformed manifest or a change to the `SMMSTORE` layout stops
the update.

Configure signing certificates for the target firmware's trust chain
before creating a release capsule. Retain a verified full flash backup
for recovery.
