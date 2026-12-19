"""Compile exported D3D9 shaders through the runtime UAM API on the host."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import struct
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--compiler", type=Path, required=True)
    parser.add_argument("--corpus", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--resident", action="store_true", help="Compile in one persistent UAM process")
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

    if args.resident:
        compiled = args.output / "resident"
        run = subprocess.run([compiler, "--batch", str(args.output.resolve()), str(compiled.resolve())],
                             capture_output=True, text=True, errors="replace", timeout=600)
        (args.output / "resident-timings.tsv").write_text(run.stdout, encoding="utf-8")
        (args.output / "resident-errors.log").write_text(run.stderr, encoding="utf-8")
        timings = {}
        for line in run.stdout.splitlines():
            fields = line.split("\t")
            if len(fields) == 3:
                timings[fields[0]] = (fields[1], fields[2] == "1")
        results = []
        for source in shaders:
            output = compiled / source.with_suffix(".dksh").name
            data = output.read_bytes() if output.exists() else b""
            valid = len(data) >= 24 and struct.unpack_from("<2I", data) == (0x48534b44, 24)
            ms, ok = timings.get(source.name, (None, False))
            results.append({"shader": source.name, "milliseconds": ms, "bytes": len(data),
                            "valid_header": valid, "exit": 0 if ok and valid else 1})
        (args.output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
        failed = sum(r["exit"] != 0 for r in results)
        print(f"Compiled {len(results) - failed}/{len(results)} shaders in resident mode")
        return int(not results or failed != 0 or run.returncode != 0)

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
