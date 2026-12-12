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


def commands(sdk, devkit, work):
    nx = sdk / "libnx"
    cc = tool(devkit / "bin", "aarch64-none-elf-gcc")
    pack = tool(sdk / "tools/bin", "elf2nro")
    nacp = tool(sdk / "tools/bin", "nacptool")
    for path in (nx / "switch.specs", nx / "include/switch.h", nx / "lib/libnx.a"):
        if not path.is_file():
            raise ValueError(f"missing libnx file: {path}")
    elf, nro, meta = (work / f"recomp-switch-probe.{suffix}" for suffix in ("elf", "nro", "nacp"))
    return [
        [cc, *ARCH, "-D__SWITCH__", "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra",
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
    steps = commands(sdk, devkit, work)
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
        "compiler": version, "commands": steps,
        "source_sha256": hashlib.sha256((ROOT / "platform/switch_probe/main.c").read_bytes()).hexdigest(),
        "arena_source_sha256": {name: hashlib.sha256((ROOT / "platform" / name).read_bytes()).hexdigest()
                                 for name in ("switch_arena.c", "switch_arena.h")},
        "nro_sha256": hashlib.sha256(nro.read_bytes()).hexdigest(),
        "nro_bytes": nro.stat().st_size,
    }
    (work / "build.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Switch probe NRO: {nro}")
    return nro
