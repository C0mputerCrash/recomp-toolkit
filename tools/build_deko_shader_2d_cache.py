"""Build a new Deko3D cache with offline-compiled 2D pixel shader variants."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from build_deko_shader_cache import read_entry


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--base-cache", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    if not args.base_cache.is_dir() or args.output.exists():
        parser.error("The base cache must exist and the output must be new")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="deko-2d-", dir=args.output.parent) as temp:
        work = Path(temp)
        variants = work / "variants"
        subprocess.run([str(args.compiler.resolve()), "--specialize-cache-2d",
                        str(args.base_cache.resolve()), str(variants)], check=True)
        merged = work / "merged"
        cache = merged / "deko-cache"
        cache.mkdir(parents=True)
        counts = []
        for directory in (args.base_cache, variants):
            count = 0
            for entry in directory.glob("*.d9k"):
                data = read_entry(entry)
                dest = cache / entry.name
                if dest.exists():
                    if read_entry(dest) != data:
                        raise ValueError(f"Conflicting cache entry: {entry.name}")
                else:
                    shutil.copy2(entry, dest)
                count += 1
            counts.append(count)
        manifest = {"base_entries": counts[0], "variant_entries": counts[1],
                    "total_entries": len(list(cache.glob("*.d9k")))}
        (merged / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
        merged.rename(args.output)
    print(json.dumps(manifest))


if __name__ == "__main__":
    main()
