#!/usr/bin/env python3
"""Read-only inventory of RKFXO001 files and comparison with replay log keys."""

import argparse
import collections
import pathlib
import re
import struct
import sys

MAX_FILE = 1 << 20
FILENAME = re.compile(r"recomp-fxo-v1-(\d{3})(?:-([1-3]))?\.bin")
LOOKUP = re.compile(
    r"\[d3dx-native-fxo-replay\] (?:hit|miss) source=([0-9a-f]{16}) "
    r"flags=([0-9a-f]{8}) bytes=\d+(?: source_bytes=(\d+))?", re.I
)


def fnv(data):
    h = 14695981039346656037
    for byte in data:
        h = ((h ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def inspect(path):
    name = FILENAME.fullmatch(path.name)
    if not name or path.is_symlink() or not path.is_file():
        raise ValueError("invalid slot filename or file type")
    if not 40 <= path.stat().st_size <= MAX_FILE:
        raise ValueError("invalid file size")
    with path.open("rb") as f:
        data = f.read(MAX_FILE + 1)
    if not 40 <= len(data) <= MAX_FILE or data[:8] != b"RKFXO001":
        raise ValueError("invalid size or magic")
    if fnv(data[:-8]) != struct.unpack_from("<Q", data, len(data) - 8)[0]:
        raise ValueError("checksum mismatch")
    flags, native, ilen, slen, blen, dlen = struct.unpack_from("<6I", data, 8)
    if (native not in (0, 1) or not 1 <= ilen <= 256 or not blen
            or ilen + slen + blen + dlen != len(data) - 40):
        raise ValueError("invalid header lengths/backend")
    identity = data[32:32 + ilen]
    source = data[32 + ilen:32 + ilen + slen]
    bucket = fnv(identity + source + struct.pack("<IB", flags, native)) % 128
    return identity, flags, native, fnv(source), slen, blen, int(name[1]), bucket


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache", type=pathlib.Path)
    parser.add_argument("--identity", required=True, help="expected producer identity")
    parser.add_argument("--log", type=pathlib.Path, help="optional replay log")
    args = parser.parse_args()
    if not args.cache.is_dir():
        parser.error("cache directory does not exist")
    expected = args.identity.encode("utf-8")
    files = sorted(args.cache.glob("*.bin"))
    entries = collections.defaultdict(list)
    problems = 0
    for path in files:
        try:
            identity, flags, native, source, slen, blen, slot, bucket = inspect(path)
            reasons = []
            if identity != expected:
                reasons.append("identity mismatch")
            if native != 1:
                reasons.append("not native FXO")
            if slot != bucket:
                reasons.append(f"wrong bucket (expected {bucket:03d})")
            entries[source].append((flags, slen, not reasons, path.name))
            print(f"{path.name}: source={source:016x} flags={flags:08x} "
                  f"source_bytes={slen} bytecode_bytes={blen} identity={identity!r} "
                  f"{'; '.join(reasons) or 'OK'}")
            problems += bool(reasons)
        except (OSError, ValueError, struct.error) as exc:
            print(f"{path.name}: INVALID: {exc}")
            problems += 1
    print(f"Files: {len(files)}, invalid/incompatible: {problems}")
    unmatched = 0
    if args.log:
        lookups = collections.Counter()
        with args.log.open(encoding="utf-8", errors="replace") as log:
            for line in log:
                if match := LOOKUP.search(line):
                    source, flags, size = match.groups()
                    lookups[int(source, 16), int(flags, 16),
                            int(size) if size else None] += 1
        for (source, flags, size), count in lookups.items():
            candidates = entries.get(source, [])
            if any(f == flags and (size is None or n == size) and ok
                   for f, n, ok, _ in candidates):
                continue
            unmatched += count
            detail = ", ".join(f"{name} flags={f:08x} size={n}"
                               for f, n, _, name in candidates)
            print(f"UNMATCHED source={source:016x} flags={flags:08x} "
                  f"source_bytes={size} count={count}: {detail or 'source absent'}")
        print(f"Replay lookups: {sum(lookups.values())}, distinct: {len(lookups)}, "
              f"unmatched: {unmatched}")
        if not lookups:
            print("No replay lookup records found", file=sys.stderr)
            problems += 1
        print("Fingerprint matches are diagnostic only; runtime still verifies full source bytes.")
    return int(not files or problems > 0 or unmatched > 0)


if __name__ == "__main__":
    sys.exit(main())
