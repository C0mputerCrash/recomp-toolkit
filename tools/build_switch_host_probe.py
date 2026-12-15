"""Build the combined VM/OS/SDL/GL host probe without guest assets."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

from build_switch_probe import ROOT, gl_commands, _cmake_path, _msys2_bin, _switch_gl_cmake

SOURCES = ("platform/switch_gl_probe/CMakeLists.txt",
           "platform/switch_host_probe/main.cpp",
           "platform/switch_host_probe/page_markers.h",
           "platform/os.h", "platform/os_switch.cpp", "platform/os_switch_io.c",
           "platform/os_switch_paths.c", "platform/os_switch_thread.c",
           "platform/os_switch_host.c", "platform/env.cpp", "platform/profile_markers.cpp")


def host_commands(sdk, work, cmake, jobs):
    configure, build = gl_commands(sdk, work, cmake, jobs)
    if build[-2:] != ["--target", "switch_gl_probe_nro"]:
        raise ValueError("unexpected graphics probe target")
    return [configure, [*build[:-1], "switch_host_probe_nro"]]


def build_host_probe(output, cmake, jobs):
    sdk_value = os.environ.get("DEVKITPRO")
    if not sdk_value:
        raise ValueError("set DEVKITPRO to the native devkitPro installation directory")
    sdk = Path(sdk_value).resolve()
    cmake = _switch_gl_cmake(sdk, cmake)
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="build-", dir=output))
    steps = host_commands(sdk, work, cmake, jobs)
    msys_bin = _msys2_bin(cmake)
    if msys_bin:
        bash = msys_bin / "bash.exe"
        if not bash.is_file():
            raise ValueError(f"devkitPro MSYS2 bash is missing: {bash}")
        env = dict(os.environ, DEVKITPRO=_cmake_path(cmake, sdk),
                   DEVKITA64=_cmake_path(cmake, sdk / "devkitA64"))
    else:
        bash = None
        env = dict(os.environ, DEVKITPRO=sdk.as_posix())
    for command in steps:
        if bash:
            invocation = [str(bash), "-lc", 'exec cmake "$@"', "cmake", *command[1:]]
            subprocess.run(invocation, env=env, check=True)
        else:
            subprocess.run(command, cwd=work, env=env, check=True)

    nro = work / "recomp-switch-host-probe.nro"
    if not nro.is_file():
        raise ValueError("CMake did not produce the combined host probe NRO")
    with nro.open("rb") as stream:
        stream.seek(0x10)
        if stream.read(4) != b"NRO0":
            raise ValueError("output does not have an NRO header")
    manifest = {
        "commands": steps, "cmake_cache": "CMakeCache.txt",
        "source_sha256": {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest()
                          for name in SOURCES},
        "arena_bytes": 1280 * 1024 * 1024,
        "witness_bytes": 512 * 1024 * 1024,
        "nominal_rgba8_texture_bytes": 4 * 2048 * 2048 * 4,
        "nro_sha256": hashlib.sha256(nro.read_bytes()).hexdigest(),
        "nro_bytes": nro.stat().st_size,
    }
    (work / "build.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Switch combined host probe NRO: {nro}")
    return nro
