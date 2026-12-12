#!/usr/bin/env python3
"""Verify release/debug optimization flags without building game code.

Run with the same Python environment as tools/build.py:
    python tools/test-performance-options.py
Uses CMake and Ninja; no game, generated C or renderer dependencies.
"""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    cmake = shutil.which("cmake")
    ninja = shutil.which("ninja")
    if not cmake or not ninja:
        raise SystemExit("CMake and Ninja must be on PATH")
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        src = root / "src"
        src.mkdir()
        (src / "CMakeLists.txt").write_text(
            'cmake_minimum_required(VERSION 3.24)\n'
            'project(opt_test LANGUAGES C CXX)\n'
            f'include("{(ROOT / "cmake/Warnings.cmake").as_posix()}")\n'
            'set(CMAKE_C_FLAGS_RELEASE "-g")\n'
            'set(CMAKE_C_FLAGS_DEBUG "-g -O0")\n'
            'foreach(t guest headless common)\n'
            '  add_library(${t} OBJECT ${t}.c)\n'
            'endforeach()\n'
            'recomp_optimize(guest ${RECOMP_GUEST_OPT_LEVEL})\n'
            'recomp_guest_pgo(guest)\n'
            'recomp_optimize(headless ${RECOMP_HEADLESS_OPT_LEVEL})\n'
            'recomp_optimize(common ${RECOMP_HOST_COMMON_OPT_LEVEL})\n',
            encoding="utf-8",
        )
        for name in ("guest", "headless", "common"):
            (src / f"{name}.c").write_text("int test(void) { return 1; }\n", encoding="utf-8")

        def configure(name, config, args, expected):
            build = root / name
            command = [cmake, "-S", str(src), "-B", str(build), "-G", "Ninja",
                       f"-DCMAKE_MAKE_PROGRAM={ninja}", "-DCMAKE_C_COMPILER=clang",
                       "-DCMAKE_CXX_COMPILER=clang++",
                       f"-DCMAKE_BUILD_TYPE={config}", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
            result = subprocess.run(command + args, capture_output=True, text=True)
            if expected is None:
                assert result.returncode != 0 and (
                    "must be" in result.stdout + result.stderr
                    or "requires" in result.stdout + result.stderr
                    or "only valid" in result.stdout + result.stderr
                ), result.stdout + result.stderr
                return
            if result.returncode:
                raise RuntimeError(result.stdout + result.stderr)
            entries = json.loads((build / "compile_commands.json").read_text())
            for entry in entries:
                target = Path(entry["file"]).stem
                flags = entry["command"].split()
                opts = [f for f in flags if f in ("-O0", "-O1", "-O2", "-O3")]
                assert opts == [expected[target]], (target, flags, expected)

        configure("default", "Release", [], {"guest": "-O2", "headless": "-O1", "common": "-O1"})
        flags = ["-DRECOMP_GUEST_OPT_LEVEL=3", "-DRECOMP_HEADLESS_OPT_LEVEL=2",
                 "-DRECOMP_HOST_COMMON_OPT_LEVEL=3"]
        configure("tuned", "Release", flags, {"guest": "-O3", "headless": "-O2", "common": "-O3"})
        configure("debug", "Debug", flags, {"guest": "-O0", "headless": "-O0", "common": "-O0"})
        configure("invalid", "Release", ["-DRECOMP_GUEST_OPT_LEVEL=9"], None)
        configure("invalid-host", "Release", ["-DRECOMP_HEADLESS_OPT_LEVEL=0"], None)
        configure("invalid-pgo", "Release", ["-DRECOMP_GUEST_PGO_MODE=BAD"], None)
        configure("pgo-profile-without-use", "Release", ["-DRECOMP_GUEST_PGO_PROFILE=unused"], None)
        configure("pgo-missing-profile", "Release", ["-DRECOMP_GUEST_PGO_MODE=USE"], None)
        configure("pgo-debug", "Debug", ["-DRECOMP_GUEST_PGO_MODE=GENERATE"], None)
    print("Performance optimization option checks passed")


if __name__ == "__main__":
    main()
