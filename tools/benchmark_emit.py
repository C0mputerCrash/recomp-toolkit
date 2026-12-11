"""Compare two translator executables without compiling generated C."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]


def hashes(root):
    result = {}
    for path in sorted(path for path in root.rglob("*") if path.is_file()):
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
        result[path.relative_to(root).as_posix()] = digest.hexdigest()
    if not result:
        raise RuntimeError(f"No generated files in {root}")
    return result


def run(exe, args, root, env, extra=()):
    root.mkdir()
    out = root / "gen"
    command = [str(exe.resolve()), "--input", str(args.input.resolve()),
               "--out", str(out), "--jobs", str(args.jobs)]
    if args.module:
        command += ["--module", args.module]
    command.extend(extra)
    with (root / "translator.log").open("wb") as log:
        started = time.perf_counter()
        subprocess.run(command, env=env, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True)
        elapsed = time.perf_counter() - started
    return elapsed, hashes(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, required=True)
    parser.add_argument("--candidate", type=Path, required=True)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--jobs", type=int, required=True)
    parser.add_argument("--module")
    parser.add_argument("--candidate-env", action="append", default=[])
    parser.add_argument("--proof-cache", action="store_true",
                        help="Measure candidate cold and warm proof-cache runs")
    args = parser.parse_args()
    args.work_dir = args.work_dir.resolve()
    args.work_dir.mkdir(parents=True, exist_ok=False)
    env = os.environ.copy()
    for key in ("RK_REUSE_EMIT_PLANS", "RK_PROFILE_EMIT_FUNCTIONS", "RK_EMIT_MIN_LEN"):
        env.pop(key, None)
    env["RK_PROFILE_EMIT"] = "1"
    candidate_env = env.copy()
    for item in args.candidate_env:
        key, value = item.split("=", 1)
        candidate_env[key] = value
    base_time, base = run(args.baseline, args, args.work_dir / "baseline", env)
    candidate_time, candidate = run(args.candidate, args, args.work_dir / "candidate", candidate_env)
    changed = sorted(key for key in base.keys() | candidate.keys()
                     if base.get(key) != candidate.get(key))
    result = {"baseline_seconds": base_time, "candidate_seconds": candidate_time,
              "speedup": base_time / candidate_time, "jobs": args.jobs,
              "baseline_files": len(base), "candidate_files": len(candidate),
              "changed_files": changed}
    if args.proof_cache:
        cache_args = ["--emit-proof-cache", str(args.work_dir / "proof-cache")]
        cold_time, cold = run(args.candidate, args, args.work_dir / "cold", candidate_env, cache_args)
        warm_time, warm = run(args.candidate, args, args.work_dir / "warm", candidate_env, cache_args)
        result.update(cold_seconds=cold_time, warm_seconds=warm_time,
                      cold_warm_speedup=cold_time / warm_time)
        for name, output in (("cold", cold), ("warm", warm)):
            result[name + "_changed_files"] = sorted(
                key for key in candidate.keys() | output.keys()
                if candidate.get(key) != output.get(key))
    text = json.dumps(result, indent=2)
    (args.work_dir / "comparison.json").write_text(text + "\n", encoding="utf-8")
    print(text)
    return int(bool(changed or result.get("cold_changed_files") or result.get("warm_changed_files")))


if __name__ == "__main__":
    raise SystemExit(main())
