# Star Labs StarFighter Mk II (AMD)

The StarFighter Mk II AMD (F2-A) uses an AMD Phoenix SoC, a 32 MiB SPI
flash chip and a Merlin embedded controller. coreboot uses openSIL for
silicon initialization. The board has a discrete SPI TPM, two NVMe slots,
WLAN and two USB4 ports.

## Building

Select Star Labs, StarFighter Mk II (AMD). The board builds with the
Star Labs openSIL fork, which is pinned downstream. The upstream openSIL
`phoenix_poc` revision lacks inputs that the Phoenix glue needs. Set
the options below. The paths are examples, relative to the coreboot
tree.

| Input | Option | Path |
| --- | --- | --- |
| AMD PSP and supporting firmware | `FIRMWARE_LOCATION` in `fw.cfg` | `../amd_binaries/PHX/PSP/` |
| Board APCB files | `ADD_APCB_SOURCES`, `APCB_SOURCES_PATH` | `../amd_binaries/PHX/APCB/` |
| Merlin EC image for F2-A | `EC_STARLABS_ITE_BIN_PATH` | `../amd_binaries/PHX/EC/merlin-release.bin` |
| AMD IA32 PEI graphics driver | `DRIVERS_AMD_PEI_GOP_FILE` | `../amd_binaries/PHX/GOP/AmdIa32GenericGop.efi` |
| Board ATOMBIOS image | `VGA_BIOS_FILE` | `../amd_binaries/PHX/GOP/amd_vbios.rom` |

The PSP file list is in `src/mainboard/starlabs/phoenix/fw.cfg`. The
APCB directory must contain `APCB_FP7.bin`,
`APCB_FP7_DefaultRecovery.bin` and `APCB_FP7_Updatable.bin`. Use inputs
from the same supported F2-A firmware set. The graphics driver executes
with firmware privileges.

coreboot initializes graphics at the display's preferred mode before
starting the payload. It passes the framebuffer to the payload and publishes
the updated ATOM image for the operating system.

## Updates

By default, an update capsule covers the `COREBOOT` flash region.
`DRIVERS_EFI_CAPSULE_REGIONS` selects other regions. Configure signing
certificates for the target firmware's trust chain before creating a
release capsule. Retain a verified full flash backup for recovery.
