#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

"""Structural conversion checks; signature authorization is tested by the MM owner."""

import struct
import subprocess
import tempfile
import unittest
import uuid
from pathlib import Path

import validate_capsule as validator


OLD_GUID = uuid.UUID('75b29ff6-e882-41c7-903f-5af89e004113')
NEW_GUID = uuid.UUID('eef5c7c3-124f-406a-87fe-4b58589fd331')


def volume(guids):
    data = bytearray(56)
    struct.pack_into('<Q4sIH', data, 32, 56 + 24 * len(guids), b'_FVH', 0, 56)
    for guid in guids:
        data += guid.bytes_le + b'\0\0\x07\0\x18\0\0\0'
    return bytes(data)


def capsule(firmware, target=OLD_GUID, embedded=b'', guid=OLD_GUID):
    image = struct.pack('<4sIII', b'MSS1', 32, 0, 0) + target.bytes_le + firmware
    image = struct.pack('<I16sB3xIIQQ', 3, guid.bytes_le, 1, len(image), 0, 0, 0) + image
    count = int(bool(embedded))
    offset = 8 + 8 * (count + 1)
    items = (struct.pack('<Q', offset) if count else b'')
    items += struct.pack('<Q', offset + len(embedded))
    body = struct.pack('<IHH', 1, count, 1) + items + embedded + image
    return struct.pack('<16sIII', validator.FMP_CAPSULE_GUID.bytes_le, 28, 0, 28 + len(body)) + body


class ConversionTest(unittest.TestCase):
    def setUp(self):
        self.layout = struct.pack('<8sBBQI32sH', b'__FMAP__', 1, 1, 0, 1024, b'FLASH', 1)
        self.layout += struct.pack('<II32sH', 0, 98, b'FMAP', 0)
        self.firmware = self.layout + b'\xff' * (1024 - len(self.layout))
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        output = Path(self.directory.name) / 'OUTPUT'
        output.mkdir()
        (output / 'FmpDxe.inf').write_text('[Defines]\nFILE_GUID = ' + str(NEW_GUID) + '\n')
        (output / 'FmpDxe.efi').write_bytes(b'embedded driver')

    def validate(self, guids=(NEW_GUID,), embedded=b'', **overrides):
        args = dict(capsule=capsule(self.firmware, embedded=embedded),
                    firmware_volume=volume(guids), expected_guid=OLD_GUID,
                    expected_embedded_count=int(bool(embedded)),
                    fmp_module_dir=self.directory.name,
                    expected_firmware=self.firmware, expected_layout=self.layout,
                    firmware_guid=NEW_GUID)
        args.update(overrides)
        validator.validate(**args)

    def test_conversion(self):
        self.validate()

    def test_conversion_requires_the_installed_fmp_driver(self):
        with self.assertRaisesRegex(validator.ValidationError, 'requires? the installed FMP'):
            self.validate(embedded=b'embedded driver')

    def test_ordinary_capsule_can_embed_the_built_fmp_driver(self):
        self.validate(
            embedded=b'embedded driver', expected_guid=NEW_GUID, firmware_guid=None,
            capsule=capsule(self.firmware, target=NEW_GUID, embedded=b'embedded driver',
                            guid=NEW_GUID),
        )

    def test_conversion_requires_the_new_resident_driver(self):
        for guids in ((), (OLD_GUID,), (NEW_GUID, NEW_GUID)):
            with self.subTest(guids=guids), self.assertRaises(validator.ValidationError):
                self.validate(guids)

    def test_installed_identity_still_binds_capsule(self):
        with self.assertRaisesRegex(validator.ValidationError, 'authenticated capsule target'):
            self.validate(capsule=capsule(self.firmware, target=NEW_GUID))
        with self.assertRaisesRegex(validator.ValidationError, 'capsule image GUID'):
            self.validate(expected_guid=NEW_GUID)

    def test_complete_image_and_layout_are_required(self):
        for changes in (dict(expected_firmware=None), dict(expected_layout=None),
                        dict(expected_firmware=self.firmware[:-1]),
                        dict(expected_layout=self.layout[:56])):
            with self.subTest(changes=changes.keys()), self.assertRaises(validator.ValidationError):
                self.validate(**changes)

ROOT = Path(__file__).resolve().parents[2]


class BuildPolicyTest(unittest.TestCase):
    def test_payload_cannot_disable_the_required_profile(self):
        command = [
            'make', '--no-print-directory', 'print',
            'CONFIG_STARLABS_VBOOT_RELEASE_POLICY=y', 'CONFIG_VBOOT=y',
            'CONFIG_ASS=y', 'CONFIG_DRIVERS_EFI_UPDATE_CAPSULES=y',
            'CONFIG_EDK2_SECURE_BOOT_SUPPORT=y',
            'CONFIG_DRIVERS_EFI_MAIN_FW_GUID=' + str(NEW_GUID),
            'CONFIG_DRIVERS_EFI_CAPSULE_REGIONS=EC RW_NVRAM FW_MAIN_A RW_FWID_A VBLOCK_A',
            'CONFIG_LOCALVERSION=26.12',
            'CONFIG_DRIVERS_EFI_MAIN_FW_VERSION=0x00000000',
            'CONFIG_DRIVERS_EFI_MAIN_FW_LSV=0x00000000',
        ]
        directory = ROOT / 'payloads/external/edk2'
        control = subprocess.run(command, cwd=directory, capture_output=True, text=True)
        self.assertEqual(control.returncode, 0, control.stdout + control.stderr)
        self.assertIn('SECURE_BOOT_ENABLE=TRUE', control.stdout)
        overrides = [
            'CONFIG_EDK2_SECURE_BOOT_SUPPORT=n',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=-D SECURE_BOOT_ENABLE=FALSE',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=-DSECURE_BOOT_ENABLE=FALSE',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=-D CAPSULE_SUPPORT=FALSE',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=-D CAPSULE_MAIN_FW_GUID=' + str(OLD_GUID),
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=-D FMP_DEVICE_PKCS7_PCD_INC=other.inc',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=--pcd '
            'gFmpDevicePkgTokenSpaceGuid.PcdFmpDevicePkcs7CertBufferXdr={0}',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=--define="SECURE_BOOT_ENABLE=FALSE"',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=--pcd '
            'gEfiSecurityPkgTokenSpaceGuid.PcdRemovableMediaImageVerificationPolicy=0x00',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=--pcd '
            'gEfiSecurityPkgTokenSpaceGuid.PcdFixedMediaImageVerificationPolicy=0x00',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=--pcd='
            'gEfiSecurityPkgTokenSpaceGuid.PcdOptionRomImageVerificationPolicy=0x00',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=--pcd '
            'gUefiPayloadPkgTokenSpaceGuid.PcdDefaultSecureBootEnable=FALSE',
            'CONFIG_EDK2_CUSTOM_BUILD_PARAMS=--pcd='
            'gEfiMdeModulePkgTokenSpaceGuid.PcdTpm2MeasurementRequired=FALSE',
        ]
        for override in overrides:
            with self.subTest(override=override):
                result = subprocess.run(command + [override], cwd=directory,
                                        capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn('Star Labs VBOOT', result.stderr)

    def test_capsule_guid_and_embedding_at_build_time(self):
        command = [
            'make', '--no-print-directory', '-n', 'coreboot_capsule',
            'CONFIG_STARLABS_VBOOT_RELEASE_POLICY=y', 'CONFIG_VBOOT=y',
            'CONFIG_ASS=y', 'CONFIG_DRIVERS_EFI_UPDATE_CAPSULES=y',
            'CONFIG_EDK2_SECURE_BOOT_SUPPORT=y',
            'CONFIG_DRIVERS_EFI_MAIN_FW_GUID=' + str(NEW_GUID),
            'CONFIG_STARLABS_FW_GUID_NO_VBOOT=' + str(OLD_GUID),
            'CONFIG_EC_STARLABS_ADD_ITE_BIN=y',
            'CONFIG_DRIVERS_EFI_CAPSULE_REGIONS=EC  RW_NVRAM FW_MAIN_A RW_FWID_A VBLOCK_A',
            'CONFIG_LOCALVERSION=26.12',
            'CONFIG_DRIVERS_EFI_MAIN_FW_VERSION=0x00000000',
            'CONFIG_DRIVERS_EFI_MAIN_FW_LSV=0x00000000',
        ]
        directory = ROOT / 'payloads/external/edk2'
        for mode, guid, embed, expected_error in (
            ('1', OLD_GUID, 'n', ''),
            ('1', str(OLD_GUID).upper(), 'n', ''),
            ('0', NEW_GUID, 'y', ''),
            ('0', '', 'n', ''),
            ('0', '   ', 'n', ''),
            ('0', OLD_GUID, 'n', 'GUID must match the configured firmware GUID'),
            ('1', '', 'n', 'must target the selected board\'s installed non-vboot GUID'),
            ('1', '00112233-4455-6677-8899-aabbccddeeff', 'n', 'shared legacy GUID'),
            ('1', '41627bd8-70a0-490d-b834-5de90ccfb56d', 'n',
             'must target the selected board\'s installed non-vboot GUID'),
            ('1', OLD_GUID, 'y', 'require the installed FMP driver'),
        ):
            with self.subTest(mode=mode, guid=guid, embed=embed):
                result = subprocess.run(command + [
                    'CAPSULE_LAYOUT_TRANSITION=' + mode, 'CAPSULE_GUID=' + str(guid),
                    'CONFIG_DRIVERS_EFI_CAPSULE_EMBED_FMP_DXE=' + embed,
                ], cwd=directory, capture_output=True, text=True)
                if expected_error:
                    self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                    self.assertIn(expected_error, result.stderr)
                else:
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn(f'--guid "{str(guid).strip() or NEW_GUID}"', result.stdout)

        for mode, guid in [('0', NEW_GUID), ('1', OLD_GUID)]:
            with self.subTest(mode=mode, ec_image=False):
                result = subprocess.run(command + [
                    'CAPSULE_LAYOUT_TRANSITION=' + mode, 'CAPSULE_GUID=' + str(guid),
                    'CONFIG_EC_STARLABS_ADD_ITE_BIN=n',
                ], cwd=directory, capture_output=True, text=True)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertIn('requires an EC image', result.stderr)

    def test_ordinary_and_b7_capsule_targets_must_match_the_firmware(self):
        directory = ROOT / 'payloads/external/edk2'
        for settings in [
            ['CONFIG_STARLABS_VBOOT_RELEASE_POLICY=y', 'CONFIG_VBOOT=n'],
            ['CONFIG_BOARD_STARLABS_STARBOOK_MTL=y', 'CONFIG_VBOOT=n'],
            ['CONFIG_BOARD_STARLABS_STARBOOK_MTL=y', 'CONFIG_VBOOT=y'],
        ]:
            for target, error in [
                ('', ''),
                (str(OLD_GUID), 'GUID must match the configured firmware GUID'),
                ('00112233-4455-6677-8899-AABBCCDDEEFF', 'shared legacy GUID'),
            ]:
                with self.subTest(settings=settings, target=target):
                    result = subprocess.run([
                        'make', '--no-print-directory', '-n', 'coreboot_capsule',
                        'CONFIG_DRIVERS_EFI_MAIN_FW_GUID=' + str(NEW_GUID),
                        'CAPSULE_GUID=' + target, *settings,
                    ], cwd=directory, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 2 if error else 0,
                                     result.stdout + result.stderr)
                    if error:
                        self.assertIn(error, result.stderr)

    def test_capsule_request_changes_cannot_reuse_an_old_capsule(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            output = path / 'build'
            output.mkdir()
            rom = output / 'coreboot.rom'
            rom.write_bytes(b'fixture ROM')
            config = path / 'config'
            config.write_text('')
            recorder = path / 'record.py'
            recorder.write_text('''#!/usr/bin/env python3
import sys
from pathlib import Path
args = dict(item.split('=', 1) for item in sys.argv[1:] if '=' in item)
out = Path(args['COREBOOT_CAPSULE_OUT'])
with out.with_suffix('.calls').open('a') as calls:
    calls.write('called\\n')
out.write_text(args.get('CAPSULE_LAYOUT_TRANSITION', '0') + ':' +
               args.get('CAPSULE_GUID', args['FIRMWARE_GUID']))
''')
            recorder.chmod(0o755)
            makefile = path / 'Makefile'
            makefile.write_text(f'''top := {ROOT}
obj := {output}
DOTCONFIG := {config}
NOCOMPILE := 1
KERNELVERSION := fixture
strip_quotes = $(subst ",,$(1))
CONFIG_PAYLOAD_EDK2 := y
CONFIG_DRIVERS_EFI_UPDATE_CAPSULES := y
CONFIG_DRIVERS_EFI_GENERATE_CAPSULE := y
CONFIG_STARLABS_VBOOT_RELEASE_POLICY := y
CONFIG_VBOOT := y
CONFIG_DRIVERS_EFI_MAIN_FW_GUID := {NEW_GUID}
include {ROOT}/Makefile.mk
include {ROOT}/payloads/external/Makefile.mk
''')
            for mode, guid, settings in [
                ('0', NEW_GUID, []),
                ('1', OLD_GUID, []),
                ('0', NEW_GUID, []),
                ('0', OLD_GUID, ['CONFIG_VBOOT=n']),
                ('0', NEW_GUID, ['CONFIG_STARLABS_VBOOT_RELEASE_POLICY=n',
                                'CONFIG_BOARD_STARLABS_STARBOOK_MTL=y']),
            ]:
                with self.subTest(mode=mode, guid=guid, settings=settings):
                    # Firmware compilation and signing are fixture boundaries;
                    # the production parent rule and argument expansion run unchanged.
                    result = subprocess.run([
                        'make', '--no-print-directory', '-f', str(makefile),
                        '-o', str(rom), '-o', 'coreboot', '-o', 'build_complete',
                        '-o', 'files_added', 'capsule', 'MAKE=' + str(recorder),
                        'CAPSULE_LAYOUT_TRANSITION=' + mode, 'CAPSULE_GUID=' + str(guid), *settings,
                    ], cwd=ROOT, capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertEqual((output / 'coreboot.cap').read_text(),
                                     mode + ':' + str(guid))
            self.assertEqual((output / 'coreboot.calls').read_text().splitlines(),
                             ['called'] * 5)


if __name__ == '__main__':
    unittest.main()
