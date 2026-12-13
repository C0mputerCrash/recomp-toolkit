# Switch AOT guest ABI probe

After the platform smoke test, build the existing x86 translator's output
with devkitA64 and run it on the target CPU:

    python tools/build.py --target switch-abi-probe --build-root <ignored-build-dir>

Host requirements are the same as the existing translator cases (Clang i386
assembler, Python dependencies including capstone, pefile, numpy and Unicorn,
and the host Rust translator) plus the already installed Switch SDK. No game
or generated game archive is used. A fresh synthetic PE, code map, translator
report, generated C, ELF/map, NRO and build.json stay in a unique ignored
output directory. Host translator cargo output stays under switch-abi-probe.
The build does not use a JIT or regenerate real game code.

The probe reuses the actual translator, dispatch implementation, existing
header selftests and differential harness escape mechanism. It runs one
bounded synthetic function in ordinary and specialized routing modes,
validating direct/indirect calls, callee-saved registers, stdcall return,
unaligned memory, packed SSE, x87, flags and sentinel. A test failure or
unexpected runtime escape is not success. The fixed expected values must also pass the original x86 Unicorn oracle
before translation and packaging (original-oracle.json); this is not the
full randomized Unicorn differential suite,
nor does equality prove that a private route was taken.

Run the NRO in application mode. It allocates a 256 MiB test arena via the Switch OS reserve API
(not a full game arena); it doesn't use the desktop harness's 4 GiB mapping.
Return sdmc:/switch/recomp-probe/abi-latest.txt, build.json and any failure
diagnostic. Press PLUS to exit. If memory allocation or cross-compilation
fails, preserve that result rather than reducing checks. This is still a
test-only host, not a Horizon runtime, Win32 shim, game or GPU port.

Repeat with --guest-opt-level 3 only after the default -O2 passes.

## Selected 1280 MiB flat arena

Set RECOMP_SWITCH_ABI_ARENA_MIB=1280 at build time and use an isolated
build root. The synthetic game config and every translation unit receive
guest_size=0x50000000, heap_base=0x11000000, heap_end=0x50000000 and
host_arena_base=0. The remaining guest heap interval is 1008 MiB.
Desktop game settings are unchanged. The old 2048 MiB option is rejected
because devkitA64 newlib has a single-allocation limit below 2 GiB.

The probe uses platform/os_switch.cpp's actual os_vm_reserve and
os_vm_release. The implementation uses bounded malloc with alignment
padding and explicit zeroing; fixed-address requests are unsupported and
must fail without replacing an existing allocation. Small allocations
test zeroing, alignment, invalid/overflow size rejection, fixed-address
rejection and release/reallocation. This file currently implements only
the VM and platform-name subset of os.h; it is not the full runtime OS
layer.

The 1280 MiB variant holds a separate 512 MiB malloc witness during the
arena test. It checks zero and independent read/write at two words per
page, then runs the existing guest ABI fixture at heap base + 4096,
the last guest page and two bytes before that page (cross-page unaligned
dword store), in ordinary and specialized routing. The original x86
Unicorn oracle runs at all three locations before translation.

Return sdmc:/switch/recomp-probe/abi-flat1280-latest.txt,
original-oracle.json, translate-report.json and build.json. The 256 MiB
report remains abi-latest.txt; earlier 2 GiB logs are not overwritten.
Test in application mode, in isolation. No fallback to a smaller arena,
no physical-memory syscalls, no clock changes. The witness only samples
its endpoints; it is not actual GPU/host code memory. A successful
isolated ABI run is not a full game or simultaneous graphics budget proof.
