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

Run the NRO in application mode. It allocates a 256 MiB test arena via calloc
(not a full game arena); it doesn't use the desktop harness's 4 GiB mapping.
Return sdmc:/switch/recomp-probe/abi-latest.txt, build.json and any failure
diagnostic. Press PLUS to exit. If memory allocation or cross-compilation
fails, preserve that result rather than reducing checks. This is still a
test-only host, not a Horizon runtime, Win32 shim, game or GPU port.

Repeat with --guest-opt-level 3 only after the default -O2 passes.

## Opt-in 2 GiB flat-arena experiment

The default 256 MiB fixture remains available. To test the full flat address
space layout of a larger guest without physical mapping, set the build-time
environment variable RECOMP_SWITCH_ABI_ARENA_MIB=2048, then build the same
switch-abi-probe target into a separate ignored directory. Unset the variable
afterward. The synthetic game config and every C/C++ translation unit receive
the same 2 GiB guest size, heap base 0x11000000, heap end 0x80000000 and dynamic
arena base. The original-x86 oracle runs at heap base + 4096, the last guest
page and two bytes before that page (the unaligned dword store crosses the
page boundary); it maps only the small required ranges in Unicorn. The NRO
runs both ordinary and specialized cases at all three offsets.

In application mode the opt-in binary first tries a separate 512 MiB malloc
witness, then a 2 GiB page-aligned calloc-backed arena. Both allocations must
coexist; no retry with a smaller witness. The witness is held until the end
and only its first and last bytes are touched. The probe checks zero and
independent read/write at two words per page of the arena, including its
last word, then executes actual generated guest code and releases both
allocations. Kernel process memory is logged before, during and after; it is
not allocator free space. This samples every page, not every byte; the witness is not a
GPU allocation or a proof of adequate memory for the game. A failure is an
important result. No system heap resizing, clock change or syscall override.

The v3 large variant writes abi-flat2g-v3-latest.txt, preserving the earlier
abi-flat2g-latest.txt report, and separate from the ordinary
abi-latest.txt. Return it, original-oracle.json, translate-report.json and
build.json. This tests an alternative to sparse mapping, not a decision to
replace the runtime memory contract or a complete game build. A successful
large allocation alone cannot establish renderer, asset, audio or host-code
memory budgets. Test in isolation; do not combine this large-memory
experiment with other heavy homebrew processes.

## v3 allocation-failure diagnosis

If the padded 2 GiB calloc request fails after the 512 MiB witness was
allocated, v3 records its exact request size and errno and runs a bounded
diagnostic matrix. The original FAIL is retained, no guest fixture runs in a
smaller or split arena, and no heap or mapping policy is changed.

With the witness held, sequentially try malloc of 1536 MiB, 2 GiB minus
64 KiB, exactly 2 GiB, and 2 GiB plus 4095 bytes (the original calloc request).
Then try two simultaneous 1 GiB malloc blocks; their distinct markers are
written in both blocks before readback. After releasing the witness, try the
original padded size with malloc and calloc separately. Each allocation is
freed before the next case, and the maximum requested payload in use at one
time is the same as the original 2 GiB arena plus padding and witness. The
diagnostic samples the first and last word of each complete 4 KiB interval
(relative to the allocation, not necessarily a physical page boundary). A
two-interval selftest checks marker corruption detection and canaries.
The original witness still only samples its endpoints.

Allocation refusals are diagnostic observations, not additional ABI failures.
A successful allocation with bad readback is a test failure. A successful
split or smaller allocation does not establish a contiguous 2 GiB guest
arena. Compare request sizes, allocation order and allocator choice; these
sequential results do not isolate heap fragmentation from an internal
allocator size limit. If a case aborts the process, preserve the last
flushed attempt line and do not infer later results. No physical mapping
syscalls, direct sbrk growth or loader changes are attempted.
