#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

"""Build the Secure Boot key files that ASS serves from CBFS.

Each output file holds a variable's data as UEFI stores it: EFI_SIGNATURE_LISTs.
Certificates become one list each, in the order given. A dbx input may be a signed
update, whose header is dropped, or a plain list. Lists after the first dbx input
only add the entries it lacks, as an authenticated append would.
"""

import argparse
import os
import struct
import uuid

X509 = uuid.UUID("a5c059a1-94e4-4aa7-87b5-ab155c2bf072")
PKCS7 = uuid.UUID("4aafd29d-68df-49ee-8aa9-347d375665a7")
# The owner Microsoft gives its own certificates and revocations. Any other is a vendor's.
MICROSOFT = uuid.UUID("77fa9abd-0359-4d32-bd60-28f4e78f784b")
VENDOR = uuid.UUID(int=0)
LIST_HEADER = struct.Struct("<16sIII")


def certificates(paths):
    """A directory stands for the .der files in it, sorted by name."""
    for path in paths:
        if os.path.isdir(path):
            yield from sorted(os.path.join(path, name) for name in os.listdir(path)
                              if name.endswith(".der"))
        else:
            yield path


def cert_list(path):
    with open(path, "rb") as f:
        cert = f.read()
    owner = MICROSOFT if b"Microsoft Corporation" in cert else VENDOR
    size = 16 + len(cert)
    return LIST_HEADER.pack(X509.bytes_le, LIST_HEADER.size + size, 0, size) + \
        owner.bytes_le + cert


def signature_lists(data):
    """Yield (type, header, size, entries) for each list."""
    # A signed update starts with a timestamp and a WIN_CERTIFICATE_UEFI_GUID.
    if len(data) >= 40 and uuid.UUID(bytes_le=data[24:40]) == PKCS7:
        data = data[16 + struct.unpack_from("<I", data, 16)[0]:]
    offset = 0
    while offset < len(data):
        kind, list_size, header_size, size = LIST_HEADER.unpack_from(data, offset)
        start = offset + LIST_HEADER.size + header_size
        end = offset + list_size
        if not size or start > end or (end - start) % size or end > len(data):
            raise ValueError("bad signature list")
        yield kind, data[offset + LIST_HEADER.size:start], size, \
            [data[i:i + size] for i in range(start, end, size)]
        offset = end


def merge(paths):
    out, seen = b"", set()
    for path in paths:
        with open(path, "rb") as f:
            data = f.read()
        for kind, header, size, entries in signature_lists(data):
            new = [e for e in entries if (kind, e) not in seen]
            seen.update((kind, e) for e in new)
            if new:
                out += LIST_HEADER.pack(kind, LIST_HEADER.size + len(header) +
                                        size * len(new), len(header), size)
                out += header + b"".join(new)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out", help="directory for PK, KEK, db and dbx")
    parser.add_argument("--pk", required=True)
    for name in ("kek", "db", "dbx"):
        parser.add_argument(f"--{name}", nargs="*", default=[])
    args = parser.parse_args()

    files = {
        "PK": cert_list(args.pk),
        "KEK": b"".join(cert_list(p) for p in certificates(args.kek)),
        "db": b"".join(cert_list(p) for p in certificates(args.db)),
        "dbx": merge(args.dbx),
    }
    os.makedirs(args.out, exist_ok=True)
    for name, data in files.items():
        with open(os.path.join(args.out, name), "wb") as f:
            f.write(data)


if __name__ == "__main__":
    main()
