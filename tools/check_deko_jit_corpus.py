"""Compile exported D3D9 shaders through the runtime UAM API on the host."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import struct
import subprocess


def cache_entries(directory):
    entries = {}
    for path in directory.glob("*.d9k"):
        data = path.read_bytes()
        if len(data) < 24:
            continue
        magic, version, source_size, size, low, high = struct.unpack_from("<6I", data)
        if magic != 0x314b3944 or version != 1 or len(data) != 24 + source_size + size:
            continue
        source, binary = data[24:24 + source_size], data[24 + source_size:]
        checksum = 14695981039346656037
        for byte in binary:
            checksum = ((checksum ^ byte) * 1099511628211) & 0xffffffffffffffff
        if checksum == low | (high << 32):
            entries[source] = binary
    return entries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--resident", action="store_true", help="Compile in one persistent UAM process")
    parser.add_argument("--cache", action="store_true", help="Also produce and verify precompiled cache files")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.output.exists() and any(args.output.iterdir()):
        parser.error("--output must be a new or empty directory")
    args.output.mkdir(parents=True, exist_ok=True)
    sources = Path(__file__).resolve().parents[1] / "graphics/d3d9-deko/shaders"
    report = subprocess.run([str(args.report.resolve()), str(args.corpus.resolve()), str(sources),
                             str(args.output.resolve())], capture_output=True, text=True,
                            errors="replace")
    (args.output / "mapping.txt").write_text(report.stdout, encoding="utf-8")
    if report.returncode:
        print(report.stderr or report.stdout)
        return 1
    shaders = sorted([*args.output.glob("*.vert"), *args.output.glob("*.frag")])
    compiler = str(args.compiler.resolve())

    if args.resident or args.cache:
        compiled = args.output / "resident"
        mode = "--cache-batch" if args.cache else "--batch"
        run = subprocess.run([compiler, mode, str(args.output.resolve()), str(compiled.resolve())],
                             capture_output=True, text=True, errors="replace", timeout=600)
        (args.output / "resident-timings.tsv").write_text(run.stdout, encoding="utf-8")
        (args.output / "resident-errors.log").write_text(run.stderr, encoding="utf-8")
        timings = {}
        for line in run.stdout.splitlines():
            fields = line.split("\t")
            if len(fields) == 3:
                timings[fields[0]] = (fields[1], fields[2] == "1")
        results = []
        cache = cache_entries(compiled / "cache") if args.cache else {}
        for source in shaders:
            output = compiled / source.with_suffix(".dksh").name
            data = output.read_bytes() if output.exists() else b""
            valid = len(data) >= 24 and struct.unpack_from("<2I", data) == (0x48534b44, 24)
            ms, ok = timings.get(source.name, (None, False))
            cache_valid = not args.cache or cache.get(source.read_bytes()) == data
            results.append({"shader": source.name, "milliseconds": ms, "bytes": len(data),
                            "valid_header": valid, "cache_valid": cache_valid,
                            "exit": 0 if ok and valid and cache_valid else 1})
        (args.output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
        failed = sum(r["exit"] != 0 for r in results)
        verified = True
        if args.cache:
            verify = subprocess.run([compiler, "--verify-cache", str(args.output.resolve()),
                                     str((compiled / "cache").resolve())], capture_output=True,
                                    text=True, errors="replace", timeout=120)
            (args.output / "cache-verification.txt").write_text(verify.stdout + verify.stderr,
                                                                encoding="utf-8")
            verified = verify.returncode == 0
        print(f"Compiled {len(results) - failed}/{len(results)} shaders in resident mode")
        return int(not results or failed != 0 or run.returncode != 0 or not verified)

    def compile_shader(source):
        output = source.with_suffix(".dksh")
        try:
            run = subprocess.run([compiler, source.suffix[1:], str(source.resolve()),
                                  str(output.resolve())], capture_output=True, text=True,
                                 errors="replace", timeout=120)
            data = output.read_bytes() if output.exists() else b""
            valid = len(data) >= 24 and struct.unpack_from("<2I", data) == (0x48534b44, 24)
            return {"shader": source.name, "exit": run.returncode, "bytes": len(data),
                    "valid_header": valid, "log": (run.stdout + run.stderr)[:4000]
                    if run.returncode or not valid else ""}
        except (OSError, subprocess.TimeoutExpired) as error:
            return {"shader": source.name, "exit": -1, "valid_header": False, "log": str(error)}

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = list(pool.map(compile_shader, shaders))
    (args.output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    failed = sum(r["exit"] != 0 or not r["valid_header"] for r in results)
    print(f"Compiled {len(results) - failed}/{len(results)} shaders")
    return int(not results or failed != 0)


if __name__ == "__main__":
    raise SystemExit(main())
