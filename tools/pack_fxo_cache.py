#!/usr/bin/env python3
"""Pack verified native FXO replay records into one optional SD-card file."""

import argparse
import os
from pathlib import Path
import re
import struct
import tempfile


def fnv64(data):
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return value


def pack(directory, identity):
    records = []
    keys = set()
    for path in sorted(directory.iterdir()):
        if not re.fullmatch(r"recomp-fxo-v1-\d{3}(?:-[1-3])?\.bin", path.name):
            continue
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"{path}: not a regular file")
        data = path.read_bytes()
        if not 40 <= len(data) <= 1 << 20 or data[:8] != b"RKFXO001":
            raise ValueError(f"{path}: invalid record")
        flags, native, ids, src, code, diag = struct.unpack_from("<6I", data, 8)
        if (native != 1 or not code or 40 + ids + src + code + diag != len(data)
                or fnv64(data[:-8]) != struct.unpack_from("<Q", data, len(data) - 8)[0]):
            raise ValueError(f"{path}: invalid lengths, backend or checksum")
        if data[32:32 + ids] != identity.encode("utf-8"):
            raise ValueError(f"{path}: identity mismatch")
        key = (flags, data[32 + ids:32 + ids + src])
        if key in keys:
            raise ValueError(f"{path}: duplicate key")
        keys.add(key)
        records.append(struct.pack("<I", len(data)) + data)
    if not records or len(records) > 1024:
        raise ValueError("expected 1 to 1024 records")
    result = struct.pack("<8sII", b"RKFXPK01", len(records), 0) + b"".join(records)
    if len(result) > 64 << 20:
        raise ValueError("pack exceeds 64 MiB")
    return result, len(records)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--identity", default="anno-fxo-v1")
    args = parser.parse_args()
    data, count = pack(args.directory, args.identity)
    destination = args.directory / "replay.rkfxpack"
    with tempfile.NamedTemporaryFile(dir=args.directory, delete=False) as tmp:
        temporary = Path(tmp.name)
        try:
            tmp.write(data)
        except BaseException:
            temporary.unlink(missing_ok=True)
            raise
    try:
        os.replace(temporary, destination)
    finally:
        temporary.unlink(missing_ok=True)
    print(f"{destination}: {count} records, {len(data)} bytes")


if __name__ == "__main__":
    main()
