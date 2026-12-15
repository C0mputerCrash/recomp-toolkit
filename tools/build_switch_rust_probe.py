"""Build the Switch Rust toolchain probe: no_std + alloc Rust linked into a libnx NRO."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from build_switch_probe import ARCH, ROOT, tool

CRATE = ROOT / "platform/switch_rust_probe"
TARGET = "aarch64-nintendo-switch-freestanding"
SOURCES = ("platform/switch_rust_probe/main.c", "platform/switch_rust_probe/src/lib.rs",
           "platform/switch_rust_probe/Cargo.toml", "platform/switch_rust_probe/Cargo.lock")


def cargo_command(cargo, target_dir):
    return [cargo, "+nightly", "build", "--locked", "--release", "--target", TARGET,
            "-Zbuild-std=core,alloc", "--manifest-path", str(CRATE / "Cargo.toml"),
            "--target-dir", str(target_dir)]


def link_commands(sdk, devkit, work, staticlib):
    nx = sdk / "libnx"
    cc = tool(devkit / "bin", "aarch64-none-elf-gcc")
    pack = tool(sdk / "tools/bin", "elf2nro")
    nacp = tool(sdk / "tools/bin", "nacptool")
    for path in (nx / "switch.specs", nx / "include/switch.h", nx / "lib/libnx.a"):
        if not path.is_file():
            raise ValueError(f"missing libnx file: {path}")
    elf, nro, meta = (work / f"recomp-switch-rust-probe.{suffix}"
                      for suffix in ("elf", "nro", "nacp"))
    return [
        [cc, *ARCH, "-D__SWITCH__", "-std=gnu11", "-O2", "-g", "-Wall", "-Wextra",
         "-ffunction-sections", "-fdata-sections", f"-I{nx / 'include'}",
         f"-specs={nx / 'switch.specs'}", "-Wl,--gc-sections",
         f"-Wl,-Map,{work / 'recomp-switch-rust-probe.map'}",
         str(ROOT / "platform/switch_rust_probe/main.c"), str(staticlib),
         f"-L{nx / 'lib'}", "-lnx", "-o", str(elf)],
        [nacp, "--create", "Recomp Rust toolchain probe", "recomp-toolkit", "0.1.0", str(meta)],
        [pack, str(elf), str(nro), f"--nacp={meta}"],
    ]


def build_rust_probe(output):
    sdk_value = os.environ.get("DEVKITPRO")
    if not sdk_value:
        raise ValueError("set DEVKITPRO to the native devkitPro installation directory")
    cargo = shutil.which("cargo")
    if not cargo:
        raise ValueError("cargo was not found; install rustup with a nightly toolchain and rust-src")
    sdk = Path(sdk_value).resolve()
    devkit = Path(os.environ.get("DEVKITA64", str(sdk / "devkitA64"))).resolve()
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="build-", dir=output))
    target_dir = work / "cargo"
    rust = cargo_command(cargo, target_dir)
    subprocess.run(rust, cwd=CRATE, check=True)
    staticlib = target_dir / TARGET / "release" / "libswitch_rust_probe.a"
    if not staticlib.is_file():
        raise ValueError(f"cargo did not produce {staticlib}")
    steps = link_commands(sdk, devkit, work, staticlib)
    compiler = subprocess.check_output([steps[0][0], "--version"], text=True).splitlines()[0]
    rustc = subprocess.check_output(["rustc", "+nightly", "--version"], text=True).strip()
    for command in steps:
        subprocess.run(command, cwd=work, check=True)
    nro = work / "recomp-switch-rust-probe.nro"
    with nro.open("rb") as stream:
        stream.seek(0x10)
        if stream.read(4) != b"NRO0":
            raise ValueError("output does not have an NRO header")
    manifest = {
        "compiler": compiler, "rustc": rustc, "rust_target": TARGET,
        "commands": [rust, *steps],
        "source_sha256": {name: hashlib.sha256((ROOT / name).read_bytes()).hexdigest()
                          for name in SOURCES},
        "staticlib_sha256": hashlib.sha256(staticlib.read_bytes()).hexdigest(),
        "nro_sha256": hashlib.sha256(nro.read_bytes()).hexdigest(),
        "nro_bytes": nro.stat().st_size,
    }
    (work / "build.json").write_text(json.dumps(manifest, indent=2, default=str) + "\n",
                                     encoding="utf-8")
    print(f"Switch Rust toolchain probe NRO: {nro}")
    return nro
