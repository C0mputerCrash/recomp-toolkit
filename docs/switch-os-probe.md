# Switch OS contract probe

The standalone target exercises real subsets of platform/os.h rather than
calling libnx/newlib directly from the test. It links
platform/os_switch_thread.c and platform/os_switch_io.c, independently of
the guest ABI or GL probe. Build through the standard entrypoint:

    python tools/build.py --target switch-os-probe --build-root build/switch-os-contract

Use the native devkitPro environment as for switch-probe. The output
switch-os-probe/build-* directory contains the NRO, ELF, linker map and
build.json (compiler, commands, source hashes and NRO hash).

Run recomp-switch-os-probe.nro in application mode. It writes
sdmc:/switch/recomp-probe/os-contract-latest.txt. Return that report and the
manifest. Press PLUS to exit. No game files or memory mapping are used.

Checks:
- pthread creation with the Switch default 1 MiB host stack and explicit
  1 MiB, handle/current identity, profile thread ID, process ID, thread
  exit, join visibility and detached completion;
- monotonic time and sleep, UTC/local conversion, wall clock; timer
  resolution requests report unsupported, performance preference is a no-op;
- SD exclusive create, binary read/write/EOF, flush, stat, directory walk,
  early stop, shared offset after descriptor duplication, seek above 2 GiB
  without extending the file, truncate, fdopen ownership and cleanup.

The file test creates a unique directory using PID and monotonic time;
it does not touch any existing fixture directory on a name collision.
The largest file is five bytes. Unsupported dup or large-offset behavior
is a failure, not silently emulated. A failed operation must be investigated
against the installed devkitA64/newlib and libnx.

This is not the complete Horizon OS layer. Missing pieces include path
canonicalization/drive mapping, rename-replacement semantics, file locks,
temp/user-data/executable paths, plugin/process/network support, environment
and fault diagnostics. The game host still needs to choose an SD root and
initialize its services. Default per-thread stack memory is real host
budget, not guest stack memory; measure it during actual game startup.

References (API shape, not hardware results):
- https://switchbrew.github.io/libnx/svc_8h.html
- https://github.com/switchbrew/libnx/blob/v4.12.0/nx/source/runtime/devices/fs_dev.c
- https://github.com/switchbrew/libnx/blob/v4.12.0/nx/source/runtime/newlib.c
