"""Compile Switch shader dumps into a verified deko-cache using the host UAM."""

import argparse
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile


def read_entry(path):
    data = path.read_bytes()
    if len(data) < 24:
        raise ValueError(f"Invalid cache entry: {path}")
    magic, version, source_size, size, low, high = struct.unpack_from("<6I", data)
    if (magic, version) != (0x314b3944, 1) or len(data) != 24 + source_size + size:
        raise ValueError(f"Invalid cache entry: {path}")
    checksum = 14695981039346656037
    for byte in data[24 + source_size:]:
        checksum = ((checksum ^ byte) * 1099511628211) & 0xffffffffffffffff
    if checksum != low | (high << 32):
        raise ValueError(f"Invalid cache checksum: {path}")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--dump", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--base-cache", type=Path)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("--output must be a new directory")
    if args.base_cache and not args.base_cache.is_dir():
        parser.error("--base-cache must be an existing directory")
    if not any(args.dump.glob("*.vert")) and not any(args.dump.glob("*.frag")):
        parser.error("--dump contains no shaders")
    compiler = str(args.compiler.resolve())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="deko-cache-", dir=args.output.parent) as temp:
        work = Path(temp)
        run = subprocess.run([compiler, "--cache-batch", str(args.dump.resolve()), str(work)],
                             capture_output=True, text=True, errors="replace")
        if run.returncode:
            print(run.stderr, end="")
            return 1
        cache = work / "cache"
        if args.base_cache:
            for entry in args.base_cache.glob("*.d9k"):
                data = read_entry(entry)
                dest = cache / entry.name
                if dest.exists() and read_entry(dest) != data:
                    raise ValueError(f"Conflicting cache entry: {entry.name}")
                if not dest.exists():
                    shutil.copy2(entry, dest)
        verify = subprocess.run([compiler, "--verify-cache", str(args.dump.resolve()), str(cache)],
                                capture_output=True, text=True, errors="replace")
        if verify.returncode:
            print(verify.stdout + verify.stderr, end="")
            return 1
        entries = list(cache.glob("*.d9k"))
        for entry in entries:
            read_entry(entry)
        args.output.mkdir()
        shutil.copytree(cache, args.output / "deko-cache")
        manifest = {"entries": len(entries), "bytes": sum(p.stat().st_size for p in entries),
                    "verification": verify.stdout.strip()}
        (args.output / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
        print(json.dumps(manifest))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
