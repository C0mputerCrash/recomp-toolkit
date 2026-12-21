"""Pack verified Deko3D shader entries into one SD-readable file."""

import argparse
from pathlib import Path
import re
import struct
import tempfile

from build_deko_shader_cache import read_entry

HEADER = Path(__file__).resolve().parents[1] / "graphics/d3d9-deko/shader_cache.h"
MAX_SIZE = 32 * 1024 * 1024


def source_hash(source):
    match = re.search(r'compiler_id\[\] = "([^"]+)"', HEADER.read_text(encoding="utf-8"))
    if not match:
        raise ValueError("Missing compiler identity")
    value = 14695981039346656037
    for byte in match.group(1).encode("ascii") + source:
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return value


def build_pack(directory):
    entries = []
    for path in sorted(directory.glob("*.d9k")):
        data = read_entry(path)
        _, _, source_size, code_size, _, _ = struct.unpack_from("<6I", data)
        if source_size > 1024 * 1024 or not 24 <= code_size <= 1024 * 1024:
            raise ValueError(f"Invalid entry size: {path}")
        source = data[24:24 + source_size]
        key = source_hash(source)
        if path.name != f"{key:016x}.d9k":
            raise ValueError(f"Source identity mismatch: {path}")
        code = data[24 + source_size:]
        magic, header_size, control, length, offset, version = struct.unpack_from("<6I", code)
        if (magic, header_size, offset, version) != (0x48534b44, 24, 24, 1) or (
            control < 256 or control % 256 or not length or control + length > len(code)
        ):
            raise ValueError(f"Invalid DKSH: {path}")
        entries.append((key, data))
    entries.sort()
    if not entries or len(entries) > 65536 or len({key for key, _ in entries}) != len(entries):
        raise ValueError("Empty cache or duplicate keys")
    offset = 16 + 16 * len(entries)
    if offset + sum(len(data) for _, data in entries) > MAX_SIZE:
        raise ValueError("Pack exceeds 32 MiB")
    index = bytearray(struct.pack("<4I", 0x4b503944, 1, len(entries), 0))
    for key, data in entries:
        index.extend(struct.pack("<QII", key, offset, len(data)))
        offset += len(data)
    return bytes(index) + b"".join(data for _, data in entries)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    pack = build_pack(args.cache)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=args.output.parent, delete=False) as output:
        temporary = Path(output.name)
        output.write(pack)
    try:
        temporary.replace(args.output)
    finally:
        temporary.unlink(missing_ok=True)
    print(f"{args.output}: {len(pack)} bytes")


if __name__ == "__main__":
    main()
