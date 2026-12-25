"""Build a packed Deko3D cache with offline simple-output or merged variants."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from build_deko_shader_cache import read_entry
from pack_deko_shader_cache import build_pack


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--base-cache", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--merged-constants", metavar="REGISTERS",
                        help="build vertex variants for merged draws instead; the value is that of "
                             "RECOMP_DEKO3D_MERGE_CONSTANTS")
    args = parser.parse_args()
    if not args.base_cache.is_dir() or args.output.exists():
        parser.error("The base cache must exist and the output must be new")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="deko-simple-", dir=args.output.parent) as temp:
        work = Path(temp)
        variants = work / "variants"
        option = (f"--specialize-cache-merged={args.merged_constants}" if args.merged_constants
                  else "--specialize-cache-simple")
        subprocess.run([str(args.compiler.resolve()), option,
                        str(args.base_cache.resolve()), str(variants)], check=True)
        merged = work / "merged"
        merged.mkdir()
        counts = []
        for directory in (args.base_cache, variants):
            count = 0
            for entry in directory.glob("*.d9k"):
                data = read_entry(entry)
                dest = merged / entry.name
                if dest.exists():
                    if read_entry(dest) != data:
                        raise ValueError(f"Conflicting cache entry: {entry.name}")
                else:
                    shutil.copy2(entry, dest)
                    count += 1
            counts.append(count)
        pack = build_pack(merged)
        with args.output.open("xb") as output:
            output.write(pack)
        manifest = {"base_entries": counts[0], "variant_entries": counts[1],
                    "bytes": len(pack), "sha256": hashlib.sha256(pack).hexdigest()}
        print(json.dumps(manifest))


if __name__ == "__main__":
    main()
