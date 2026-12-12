"""Translate a tiny synthetic x86 PE and link its actual generated C into a Switch NRO."""

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile

from build_switch_probe import ARCH, ROOT, tool


def load_fixture_runner():
    spec = importlib.util.spec_from_file_location("switch_fixture_runner",
                                                  ROOT / "tests/translator/run.py")
    runner = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(runner)
    return runner


def compile_commands(sdk, devkit, work, gen, generated, opt):
    nx = sdk / "libnx"
    cc = tool(devkit / "bin", "aarch64-none-elf-gcc")
    cxx = tool(devkit / "bin", "aarch64-none-elf-g++")
    pack = tool(sdk / "tools/bin", "elf2nro")
    nacp = tool(sdk / "tools/bin", "nacptool")
    for path in (nx / "switch.specs", nx / "include/switch.h", nx / "lib/libnx.a"):
        if not path.is_file():
            raise ValueError(f"missing libnx file: {path}")
    host = [ROOT / name for name in (
        "tools/recomp/tests/harness.c", "tools/recomp/diff/host.c",
        "tools/recomp/diff/host.cpp", "runtime/dispatch.cpp",
        "runtime/guest_strings.cpp", "platform/switch_abi_probe/main.c")]
    common = [*ARCH, "-D__SWITCH__", "-DHARNESS_HAS_ESCAPE=1", "-ffp-contract=off",
              "-ffunction-sections", "-fdata-sections", f"-O{opt}",
              "-I", str(gen), "-I", str(work), "-I", str(ROOT), "-I", str(ROOT / "runtime"),
              "-I", str(nx / "include")]
    steps, objects = [], []
    for index, source in enumerate([*generated, *host]):
        obj = work / f"abi-{index:03}.o"
        cpp = source.suffix == ".cpp"
        steps.append([cxx if cpp else cc, *common,
                      *(["-std=gnu++17", "-fno-exceptions"] if cpp else ["-std=gnu11"]),
                      "-c", str(source), "-o", str(obj)])
        objects.append(str(obj))
    elf = work / "recomp-switch-abi-probe.elf"
    nro = work / "recomp-switch-abi-probe.nro"
    meta = work / "recomp-switch-abi-probe.nacp"
    steps += [
        [cxx, *ARCH, f"-specs={nx / 'switch.specs'}", "-Wl,--gc-sections",
         f"-Wl,-Map,{work / 'recomp-switch-abi-probe.map'}",
         *objects, f"-L{nx / 'lib'}", "-lnx", "-lm", "-o", str(elf)],
        [nacp, "--create", "Recomp AOT ABI probe", "recomp-toolkit", "0.1.0", str(meta)],
        [pack, str(elf), str(nro), f"--nacp={meta}"],
    ]
    return steps, nro


def build_abi_probe(output, opt):
    sdk_value = os.environ.get("DEVKITPRO")
    if not sdk_value:
        raise ValueError("set DEVKITPRO to the devkitPro installation directory")
    sdk = Path(sdk_value).resolve()
    devkit = Path(os.environ.get("DEVKITA64", str(sdk / "devkitA64"))).resolve()
    output.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="build-", dir=output))
    runner = load_fixture_runner()
    cases = runner.fixture([ROOT / "platform/switch_abi_probe/fixture.s"], work)
    if len(cases) != 1 or cases[0]["entries"] != [0x00401000] or len(cases[0]["spans"]) != 2:
        raise ValueError("unexpected fixture entry or helper")
    entry = cases[0]["entries"][0]
    helper = next(addr for addr, _, _ in cases[0]["spans"] if addr != entry)
    layout = work / "fixture_layout.h"
    layout.write_text(f"#define FIXTURE_ENTRY 0x{entry:08x}u\n#define FIXTURE_HELPER 0x{helper:08x}u\n")
    exe = work / "fixture.exe"
    runner.pe_image(cases, exe)
    runner.write_map(cases, exe, work / "map")
    game = runner.game_dir(work, exe, work / "map", runner.DEFAULT_TRANSLATE)
    cfg = runner.game_config.load(game, output)
    cfg["translate_engine"] = "rust"
    source = work / "translate-input.json"
    source.write_text(json.dumps(runner.build_py.translation_input(cfg), indent=1) + "\n")
    gen = work / "gen"
    report = work / "translate-report.json"
    binary = runner.build_py.rust_translator(output)
    subprocess.run([str(binary), "--input", str(source), "--out", str(gen),
                    "--report", str(report)], cwd=ROOT, check=True)
    problems = runner.assert_translation(report, cases)
    if problems:
        raise ValueError("translation failed validation: " + "; ".join(problems))
    generated = sorted(gen.glob("chunk_*.c")) + [gen / "table.c", gen / "call_facts.c"]
    if len(generated) < 3 or not all(path.is_file() for path in generated):
        raise ValueError("incomplete generated fixture")
    generated.append(runner.build_py.host_entry_stubs(gen, work / "host_entries.c"))
    steps, nro = compile_commands(sdk, devkit, work, gen, generated, opt)
    compiler = subprocess.check_output([steps[0][0], "--version"], text=True).splitlines()[0]
    for command in steps:
        subprocess.run(command, cwd=work, check=True)
    with nro.open("rb") as stream:
        stream.seek(0x10)
        if stream.read(4) != b"NRO0":
            raise ValueError("output does not have an NRO header")
    manifest = {
        "compiler": compiler, "guest_opt_level": opt, "commands": steps,
        "translator_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "fixture_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "fixture_layout_sha256": hashlib.sha256(layout.read_bytes()).hexdigest(),
        "generated_sha256": {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                             for path in generated},
        "nro_sha256": hashlib.sha256(nro.read_bytes()).hexdigest(),
        "nro_bytes": nro.stat().st_size,
    }
    (work / "build.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Switch AOT ABI probe NRO: {nro}")
    return nro
