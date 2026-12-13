"""Translate a tiny synthetic x86 PE and link its actual generated C into a Switch NRO."""

import hashlib
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from build_switch_probe import ARCH, ROOT, tool


def load_fixture_runner():
    spec = importlib.util.spec_from_file_location("switch_fixture_runner",
                                                  ROOT / "tests/translator/run.py")
    runner = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(runner)
    return runner


def validate_original(runner, exe, entry, helper, out=0x01001000):
    d = runner.diff
    emu = d.Emu(d.Image(exe))
    u = emu.u
    esp = d.ESP_INIT
    start = out & ~0xfff
    end = (out + 80 + 0xfff) & ~0xfff
    u.mem_map(start, end - start, d.UC_PROT_READ | d.UC_PROT_WRITE)
    data = bytearray([0xa5] * 80)
    struct.pack_into("<I", data, 8, helper)
    struct.pack_into("<8I", data, 16, 0x3fc00000, 0x40000000, 0xc0800000, 0,
                     0x40200000, 0x40800000, 0x3f800000, 0xbf800000)
    u.mem_write(out, bytes(data))
    u.mem_write(esp, struct.pack("<II", d.MAGIC_RET, out))
    regs = [0, 0, 0, 0x24681357, esp, 0x13572468, 0xfedcba98, 0x87654321]
    for reg, value in zip(d.REGS, regs):
        u.reg_write(reg, value)
    u.mem_write(d.FPU_CW_SLOT, struct.pack("<H", 0x037f))
    u.emu_start(d.FPU_RESET, d.FPU_RESET + 8)
    u.reg_write(d.UC_X86_REG_EFLAGS, 2)
    u.emu_start(entry, d.MAGIC_RET, count=1000)
    actual = [u.reg_read(reg) for reg in d.REGS]
    memory = bytes(u.mem_read(out, 80))
    flags = u.reg_read(d.UC_X86_REG_EFLAGS)
    returned = u.reg_read(d.UC_X86_REG_EIP) == d.MAGIC_RET
    saved_fpu = d.fnsave(u)
    checks = {
        "returned": returned,
        "eax": actual[0] == 19,
        "esp": actual[4] == esp + 8,
        "callee_saved": all(actual[i] == regs[i] for i in (3, 5, 6, 7)),
        "unaligned_store": memory[:6] == b"\xa5" + struct.pack("<I", 19) + b"\xa5",
        "sse": struct.unpack_from("<4I", memory, 48) ==
               (0x40800000, 0x40c00000, 0xc0400000, 0xbf800000),
        "x87": struct.unpack_from("<I", memory, 64)[0] == 0x40800000 and
               struct.unpack_from("<H", saved_fpu, 8)[0] == 0xffff and
               struct.unpack_from("<H", saved_fpu, 4)[0] & 0x3800 == 0,
        "zf": bool(flags & 0x40),
        "sentinel": bytes(u.mem_read(esp, 4)) == struct.pack("<I", d.MAGIC_RET),
    }
    if not all(checks.values()):
        raise ValueError(f"original x86 fixture did not match expected results: {checks}")
    return checks


def abi_layout(value):
    if value == "256":
        return 0x10000000, 0x01000000, 0x0e000000
    if value == "1280":
        return 0x50000000, 0x11000000, 0x50000000
    raise ValueError("RECOMP_SWITCH_ABI_ARENA_MIB must be 256 or 1280")


def abi_locations(layout):
    size, heap_base, _ = layout
    locations = [heap_base + 0x1000]
    if size != 0x10000000:
        locations.extend((size - 4096, size - 4096 - 2))
    return locations


def compile_commands(sdk, devkit, work, gen, generated, opt, layout=(0x10000000, 0x01000000, 0x0e000000)):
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
        "runtime/guest_strings.cpp", "platform/os_switch.cpp", "platform/switch_abi_probe/main.c")]
    size, heap_base, heap_end = layout
    common = [*ARCH, "-D__SWITCH__", "-DHARNESS_HAS_ESCAPE=1", "-ffp-contract=off",
              f"-DGUEST_SIZE=0x{size:08x}u", f"-DGUEST_HEAP_BASE=0x{heap_base:08x}u",
              f"-DGUEST_HEAP_END=0x{heap_end:08x}u", "-DRECOMP_ARENA_ADDRESS=0",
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
    arena_layout = abi_layout(os.environ.get("RECOMP_SWITCH_ABI_ARENA_MIB", "256"))
    size, heap_base, heap_end = arena_layout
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
    locations = abi_locations(arena_layout)
    results = {f"{out:08x}": validate_original(runner, exe, entry, helper, out)
               for out in locations}
    # Preserve the original single-location oracle format for the default build.
    oracle = results if len(locations) > 1 else next(iter(results.values()))
    (work / "original-oracle.json").write_text(json.dumps(oracle, indent=2) + "\n")
    runner.write_map(cases, exe, work / "map")
    game = runner.game_dir(work, exe, work / "map", runner.DEFAULT_TRANSLATE)
    config = game / "game.toml"
    original = config.read_text()
    if original.count("[game]\n") != 1:
        raise ValueError("unexpected synthetic game configuration")
    config.write_text(original.replace("[game]\n", "[game]\n"
                                      f"guest_size = {size}\nheap_base = {heap_base}\n"
                                      f"heap_end = {heap_end}\nhost_arena_base = 0\n", 1))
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
    steps, nro = compile_commands(sdk, devkit, work, gen, generated, opt, arena_layout)
    compiler = subprocess.check_output([steps[0][0], "--version"], text=True).splitlines()[0]
    for command in steps:
        subprocess.run(command, cwd=work, check=True)
    with nro.open("rb") as stream:
        stream.seek(0x10)
        if stream.read(4) != b"NRO0":
            raise ValueError("output does not have an NRO header")
    manifest = {
        "compiler": compiler, "guest_opt_level": opt, "commands": steps,
        "guest_size": size, "guest_heap_base": heap_base, "guest_heap_end": heap_end,
        "translator_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "fixture_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
        "fixture_layout_sha256": hashlib.sha256(layout.read_bytes()).hexdigest(),
        "oracle_locations": locations, "original_oracle": oracle,
        "generated_sha256": {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                             for path in generated},
        "nro_sha256": hashlib.sha256(nro.read_bytes()).hexdigest(),
        "nro_bytes": nro.stat().st_size,
    }
    (work / "build.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Switch AOT ABI probe NRO: {nro}")
    return nro
