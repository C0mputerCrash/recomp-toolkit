"""Build the standalone Horizon hardware probe, without guest code or CMake."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARCH = ["-march=armv8-a+crc+crypto", "-mtune=cortex-a57", "-mtp=soft", "-fPIE"]


def tool(directory, name):
    suffix = ".exe" if os.name == "nt" else ""
    candidate = directory / (name + suffix)
    if not candidate.is_file():
        raise ValueError(f"missing devkitPro tool: {candidate}")
    return str(candidate)


def probe_heap_mib(value):
    if value not in ("0", "128"):
        raise ValueError("RECOMP_SWITCH_PROBE_HEAP_MIB must be 0 or 128")
    return int(value)


def commands(sdk, devkit, work, heap_mib=0):
    if heap_mib not in (0, 128):
        raise ValueError("unsupported diagnostic heap size")
    nx = sdk / "libnx"
    cc = tool(devkit / "bin", "aarch64-none-elf-gcc")
    pack = tool(sdk / "tools/bin", "elf2nro")
    nacp = tool(sdk / "tools/bin", "nacptool")
    for path in (nx / "switch.specs", nx / "include/switch.h", nx / "lib/libnx.a"):
        if not path.is_file():
            raise ValueError(f"missing libnx file: {path}")
    elf, nro, meta = (work / f"recomp-switch-probe.{suffix}" for suffix in ("elf", "nro", "nacp"))
    return [
        [cc, *ARCH, "-D__SWITCH__", f"-DRECOMP_PROBE_HEAP_MIB={heap_mib}",
         "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra",
         "-ffunction-sections", "-fdata-sections", f"-I{nx / 'include'}",
         f"-specs={nx / 'switch.specs'}", f"-Wl,-Map,{work / 'recomp-switch-probe.map'}",
         str(ROOT / "platform/switch_probe/main.c"), str(ROOT / "platform/switch_arena.c"),
         f"-L{nx / 'lib'}", "-lnx",
         "-o", str(elf)],
        [nacp, "--create", "Recomp platform probe", "recomp-toolkit", "0.1.0", str(meta)],
        [pack, str(elf), str(nro), f"--nacp={meta}"],
    ]


def build_probe(output):
    sdk_value = os.environ.get("DEVKITPRO")
    if not sdk_value:
        raise ValueError("set DEVKITPRO to the native devkitPro installation directory")
    sdk = Path(sdk_value).resolve()
    devkit = Path(os.environ.get("DEVKITA64", str(sdk / "devkitA64"))).resolve()
    output.mkdir(parents=True, exist_ok=True)
    # A new directory per attempt avoids reporting a stale NRO after failure.
    work = Path(tempfile.mkdtemp(prefix="build-", dir=output))
    heap_mib = probe_heap_mib(os.environ.get("RECOMP_SWITCH_PROBE_HEAP_MIB", "0"))
    steps = commands(sdk, devkit, work, heap_mib)
    version = subprocess.check_output([steps[0][0], "--version"], text=True).splitlines()[0]
    for command in steps:
        subprocess.run(command, cwd=work, check=True)
    nro = work / "recomp-switch-probe.nro"
    if not nro.is_file() or not nro.stat().st_size:
        raise ValueError("elf2nro did not produce an NRO")
    with nro.open("rb") as stream:
        stream.seek(0x10)
        if stream.read(4) != b"NRO0":
            raise ValueError("output does not have an NRO header")
    manifest = {
        "compiler": version, "commands": steps, "requested_heap_mib": heap_mib,
        "source_sha256": hashlib.sha256((ROOT / "platform/switch_probe/main.c").read_bytes()).hexdigest(),
        "arena_source_sha256": {name: hashlib.sha256((ROOT / "platform" / name).read_bytes()).hexdigest()
                                 for name in ("switch_arena.c", "switch_arena.h")},
        "nro_sha256": hashlib.sha256(nro.read_bytes()).hexdigest(),
        "nro_bytes": nro.stat().st_size,
    }
    (work / "build.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Switch probe NRO: {nro}")
    return nro


def _msys2_bin(cmake):
    if os.name != "nt":
        return None
    cmake_path = Path(cmake).resolve()
    if "msys2" not in (part.lower() for part in cmake_path.parts):
        return None
    return cmake_path.parent


def _switch_gl_cmake(sdk, cmake):
    if os.name == "nt":
        candidate = sdk / "msys2/usr/bin/cmake.exe"
        if candidate.is_file():
            return str(candidate)
    return cmake


def _cmake_path(cmake, path):
    msys_bin = _msys2_bin(cmake)
    if msys_bin is None:
        return Path(path).as_posix()
    cygpath = msys_bin / "cygpath.exe"
    if not cygpath.is_file():
        raise ValueError(f"MSYS2 CMake requires cygpath: {cygpath}")
    converted = subprocess.check_output([str(cygpath), "-u", str(path)], text=True).strip()
    if not converted.startswith("/"):
        raise ValueError(f"cygpath did not return an MSYS path for {path}: {converted}")
    return converted


def gl_commands(sdk, work, cmake, jobs):
    toolchain = sdk / "cmake/Switch.cmake"
    if not toolchain.is_file():
        raise ValueError(f"missing devkitPro toolchain: {toolchain}")
    if not (sdk / "portlibs/switch/lib/libSDL2.a").is_file():
        raise ValueError("switch-sdl2 is missing; install switch-sdl2 and switch-mesa")
    msys_bin = _msys2_bin(cmake)
    if os.name == "nt" and Path(cmake).is_absolute() and msys_bin is None:
        raise ValueError("Switch CMake must be launched from the devkitPro MSYS2 environment")
    cmake_command = "cmake" if msys_bin else cmake
    source = _cmake_path(cmake, ROOT / "platform/switch_gl_probe")
    build = _cmake_path(cmake, work)
    toolchain_path = _cmake_path(cmake, toolchain)
    sdk_path = _cmake_path(cmake, sdk)
    return [
        [cmake_command, "-S", source, "-B", build,
         "-G", "Ninja", f"-DCMAKE_TOOLCHAIN_FILE={toolchain_path}",
         f"-DDEVKITPRO={sdk_path}", "-DCMAKE_BUILD_TYPE=Release"],
        [cmake_command, "--build", build, "--parallel", str(jobs), "--target", "switch_gl_probe_nro"],
    ]


def build_gl_probe(output, cmake, jobs):
    sdk_value = os.environ.get("DEVKITPRO")
    if not sdk_value:
        raise ValueError("set DEVKITPRO to the devkitPro installation directory")
    sdk = Path(sdk_value).resolve()
    cmake = _switch_gl_cmake(sdk, cmake)
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="build-", dir=output))
    steps = gl_commands(sdk, work, cmake, jobs)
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
    nro = work / "recomp-switch-gl-probe.nro"
    if not nro.is_file():
        raise ValueError("CMake did not produce the graphics probe NRO")
    with nro.open("rb") as stream:
        stream.seek(0x10)
        if stream.read(4) != b"NRO0":
            raise ValueError("output does not have an NRO header")
    source = ROOT / "platform/switch_gl_probe"
    manifest = {
        "commands": steps,
        "cmake_cache": "CMakeCache.txt",
        "source_sha256": {name: hashlib.sha256((source / name).read_bytes()).hexdigest()
                          for name in ("main.cpp", "CMakeLists.txt", "resource_fixture.h")},
        "render_target_sha256": {
            name: hashlib.sha256((ROOT / "graphics/d3d9-gl" / name).read_bytes()).hexdigest()
            for name in ("render_target.h", "render_target.cpp")
        },
        "texture_upload_sha256": hashlib.sha256(
            (ROOT / "graphics/d3d9-gl/texture_upload.h").read_bytes()).hexdigest(),
        "texture_resource_sha256": hashlib.sha256(
            (ROOT / "graphics/d3d9-gl/texture_resource.h").read_bytes()).hexdigest(),
        "texture_store_sha256": hashlib.sha256(
            (ROOT / "graphics/d3d9-gl/texture_store.h").read_bytes()).hexdigest(),
        "shader_uniform_sha256": {
            name: hashlib.sha256((ROOT / "graphics/d3d9-gl" / name).read_bytes()).hexdigest()
            for name in ("shader_uniforms.h", "shader_uniform_buffers.h")
        },
        "dxt_decoder_sha256": {
            name: hashlib.sha256((ROOT / "graphics/d3d9-gl" / name).read_bytes()).hexdigest()
            for name in ("dxt_decode.h", "tests/dxt_decode_test.h")
        },
        "render_state_sha256": hashlib.sha256(
            (ROOT / "graphics/d3d9-gl/render_state.h").read_bytes()).hexdigest(),
        "resource_plan_sha256": {
            name: hashlib.sha256((ROOT / "graphics/d3d9-gl" / name).read_bytes()).hexdigest()
            for name in ("sampler_state.h", "vertex_draw_plan.h", "mip_chain.h", "draw_submission.h",
                         "shader_vertex_plan.h")
        },
        "program_cache_sha256": {
            name: hashlib.sha256((ROOT / "graphics/d3d9-gl" / name).read_bytes()).hexdigest()
            for name in ("gl_program_cache.h", "gl_program_cache.cpp")
        },
        "nro_sha256": hashlib.sha256(nro.read_bytes()).hexdigest(),
        "nro_bytes": nro.stat().st_size,
    }
    (work / "build.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Switch graphics probe NRO: {nro}")
    return nro
