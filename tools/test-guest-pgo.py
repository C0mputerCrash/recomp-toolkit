#!/usr/bin/env python3
"""Exercise the actual guest PGO CMake helper without game files."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    cmake, ninja, clang, clangxx, profdata = [
        shutil.which(tool) for tool in ("cmake", "ninja", "clang", "clang++", "llvm-profdata")
    ]
    if not all((cmake, ninja, clang, clangxx, profdata)):
        raise SystemExit("CMake, Ninja, Clang and matching llvm-profdata must be on PATH")
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        src = root / "src"
        src.mkdir()
        (src / "CMakeLists.txt").write_text(
            'cmake_minimum_required(VERSION 3.24)\n'
            'project(pgo_fixture LANGUAGES C CXX)\n'
            f'include("{(ROOT / "cmake/Warnings.cmake").as_posix()}")\n'
            'add_library(guest STATIC guest.c)\n'
            'recomp_guest_pgo(guest)\n'
            'recomp_optimize(guest 2)\n'
            'add_executable(probe host.cpp)\n'
            'target_link_libraries(probe PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,guest>")\n',
            encoding="utf-8",
        )
        (src / "guest.c").write_text(
            "int guest_work(int n) { int s = 0; for (int i = 0; i < n; ++i) s += i; return s; }\n",
            encoding="utf-8",
        )
        (src / "host.cpp").write_text(
            '#include <cstdlib>\n'
            'extern "C" int guest_work(int);\n'
            '#ifdef RECOMP_GUEST_PGO_GENERATE\n'
            'extern "C" int __llvm_profile_dump(void);\n'
            '#endif\n'
            'int main() {\n'
            '  if (guest_work(10) != 45) return 2;\n'
            '#ifdef RECOMP_GUEST_PGO_GENERATE\n'
            '  if (__llvm_profile_dump() != 0) return 3;\n'
            '#endif\n'
            '  std::_Exit(4);\n'
            '}\n',
            encoding="utf-8",
        )
        build = root / "build"
        raw = root / "training.profraw"
        merged = root / "training.profdata"
        env = dict(os.environ, LLVM_PROFILE_FILE=str(raw))
        exe = build / ("probe.exe" if os.name == "nt" else "probe")

        def configure(mode, profile=""):
            subprocess.run(
                [cmake, "-S", str(src), "-B", str(build), "-G", "Ninja",
                 f"-DCMAKE_MAKE_PROGRAM={ninja}", f"-DCMAKE_C_COMPILER={clang}",
                 f"-DCMAKE_CXX_COMPILER={clangxx}", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                 f"-DRECOMP_GUEST_PGO_MODE={mode}", f"-DRECOMP_GUEST_PGO_PROFILE={profile}"],
                check=True,
            )
            entries = json.loads((build / "compile_commands.json").read_text())
            commands = {Path(e["file"]).name: e["command"] for e in entries}
            assert "-fprofile-" not in commands["host.cpp"], commands
            assert ("RECOMP_GUEST_PGO_GENERATE" in commands["host.cpp"]) == (mode == "GENERATE")
            assert ("-fprofile-instr-generate" in commands["guest.c"]) == (mode == "GENERATE")
            assert ("-fprofile-instr-use=" in commands["guest.c"]) == (mode == "USE")
            subprocess.run([cmake, "--build", str(build), "--target", "probe"], check=True)

        configure("GENERATE")
        assert subprocess.run([str(exe)], env=env).returncode == 4
        assert raw.is_file() and raw.stat().st_size > 0
        subprocess.run([profdata, "merge", "-o", str(merged), str(raw)], check=True)
        report = subprocess.check_output(
            [profdata, "show", "--all-functions", "--counts", str(merged)], text=True
        )
        assert "guest_work" in report and "Function count: 1" in report, report
        configure("USE", str(merged))
        raw.unlink()
        assert subprocess.run([str(exe)], env=env).returncode == 4
        assert not raw.exists(), "USE unexpectedly emitted an instrumentation profile"
        configure("OFF")
        assert subprocess.run([str(exe)], env=env).returncode == 4
        assert not raw.exists(), "OFF unexpectedly emitted an instrumentation profile"
    print("PASS: guest profile generation, forced-exit dump, merged profile use and restore")


if __name__ == "__main__":
    main()
