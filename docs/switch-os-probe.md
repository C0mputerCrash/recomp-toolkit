# Switch OS contract probe

The standalone target exercises real subsets of platform/os.h rather than
calling libnx/newlib directly from the test. It links
platform/os_switch_thread.c, platform/os_switch_io.c and
platform/os_switch_paths.c, independently of the guest ABI or GL probe. Build through the standard entrypoint:

    python tools/build.py --target switch-os-probe --build-root build/switch-os-contract

Use the native devkitPro environment as for switch-probe. The output
switch-os-probe/build-* directory contains the NRO, ELF, linker map and
build.json (compiler, commands, source hashes and NRO hash).

Run recomp-switch-os-probe.nro in application mode. It writes
sdmc:/switch/recomp-probe/os-contract-v3-latest.txt. Earlier reports
os-contract-latest.txt and os-contract-v2-latest.txt are not overwritten.
Return the new report and manifest. Press PLUS to exit. No game files or memory mapping are used.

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

## v2: SD paths and environment

The host must call os_switch_configure_paths(executable, writable_root)
before runtime workers start. Both paths must already exist on SD; the
executable must be a regular file and the writable root a non-root
directory selected by the host. Configuration failure leaves previous
values unchanged. os_exe_path reports the configured executable;
os_temp_dir returns the configured writable root. Before initialization
the former fails and the latter returns an intentionally invalid device
path. os_user_data_dir derives <writable_root>/data/<app> without creating
it; app is a safe ASCII identifier (letters, digits, dot, underscore,
hyphen, not a leading/trailing dot). The host must create necessary
directories. Do not initialize concurrently with runtime calls.

os_realpath supports explicit sdmc:/ absolute paths and relative/rooted
paths when getcwd identifies the current device as sdmc. It validates
each component, normalizes separators and dot/dot-dot, rejects symlinks,
foreign/ambiguous device paths and missing or non-directory intermediates.
It preserves the spelling of components rather than querying FAT's
canonical case. This is path resolution, not a sandbox boundary.
os_directory_contains performs case-insensitive directory enumeration.
Temporary files/directories use bounded exclusive creation (see below). Environment
functions preserve the distinction between absent and empty values.

The probe uses only its newly created unique fixture directory and
synthetic executable path. It checks both successful and rejected
configuration, dot/relative/case lookup, buffer canaries, exclusive temp
creation and environment values. Native rename is tested against an
existing one-byte fixture: on success verify replacement and source
removal; on refusal verify both original files survive and report FAIL.
No unlink-and-retry replacement is attempted by the OS implementation.
Actual newlib/libnx rename-replacement, getcwd device prefix and temporary
file support are pending device verification. If rename replacement is
unsupported, design a recoverable save/cache publication protocol before
relying on it; never delete existing save files as a workaround.

This is not the complete Horizon OS layer. Missing pieces include guest
drive/root integration, file locks, timestamp changes, null device,
directory watch, plugin/process/network support, UTF-16 collation and
fault diagnostics. Default per-thread stack memory is real host budget,
not guest stack memory; measure it during actual game startup.

References (API shape, not hardware results):
- https://switchbrew.github.io/libnx/svc_8h.html
- https://github.com/switchbrew/libnx/blob/v4.12.0/nx/source/runtime/devices/fs_dev.c
- https://github.com/switchbrew/libnx/blob/v4.12.0/nx/source/runtime/newlib.c

## SD temporary creation after the v2 hardware failure

The v2 hardware report stopped its path checks at FAIL exclusive temporary
directory, without errno or a native FS result for that operation.
The underlying newlib mkdtemp failure is not symbolized. The replacement
uses the already hardware-tested os_mkdir and O_CREAT|O_EXCL descriptor
open, not the native mkdtemp/mkstemp name generator. It accepts a final
six-X template, uses six uppercase base-36 digits (case-insensitive FAT),
and tries at most 128 distinct candidates. Only EEXIST is retried. Other
errors are returned immediately; on failure the template is restored.
Names are not cryptographically unpredictable: exclusivity prevents
overwriting, not disclosure. No stat-before-create, delete, truncate,
rename, or fallback to another directory is performed.

Run the portable regression with a C11 compiler, for example:
    cc -std=c11 -Wall -Wextra -Werror platform/tests/switch_temp_create_test.c -o temp-test
    ./temp-test

The hardware probe logs the temporary-directory errno and FS result,
plus both temporary-file descriptor results, before doing any subsequent
operation. A successful directory creation allows the previously skipped
path, configuration, file and rename tests to execute. The device report
must confirm them separately. This fix does not claim to resolve the
subsequent hbloader exit abort.

## v3: detached worker lifetime and exit trace

The v2 device log reported test completion, but PLUS was followed by an
Atmosphere User Break in hbl (kernel result 0xd401, InvalidMemoryState).
The crash report contained only one thread and the hbl module, not a
symbolized NRO stack. It does not prove which earlier operation caused
the loader abort. In particular, a worker's completion flag is not
evidence that its stack mapping has been released.

libnx v4.12.0 runtime/newlib.c has no implemented native
__syscall_thread_detach hook. Avoid depending on the installed newlib's
pthread_detach behavior or discarding its result. os_thread_detach now
transfers the joinable worker to a mutex-protected queue. The worker
publishes its borrowed kernel handle before entering the callback; a
zero-timeout kernel wait must signal termination before pthread_join
reclaims the worker. Errors retain the queued entry and are reported by
os_switch_reap_detached. The handle is never closed by the queue itself.

The host must reap periodically, stop producing workers at shutdown,
and require zero pending detached workers before destroying services.
The probe deliberately holds four workers in each of eight rounds,
verifies they remain queued, releases them, then checks kernel exit,
join, and published results (normal return and explicit os_thread_exit).
It performs a bounded final drain after PLUS. A timeout is a recorded
failure, not proof of safe shutdown.

The report distinguishes tests_result from the exit-stage markers:
request, before-console-exit, after-console-exit, and
before-report-close-and-main-return. These delimit code we control;
even a complete report cannot prove successful return to hbmenu.
If another crash occurs, preserve the partial/new report, exact NRO,
ELF/map and build manifest, Atmosphere crash report and thread dump;
record whether hbmenu was visible. Do not infer the original cause from
the absence of another crash in a single run.

References:
- https://github.com/switchbrew/libnx/blob/v4.12.0/nx/source/runtime/newlib.c
- https://github.com/switchbrew/libnx/blob/v4.12.0/nx/source/kernel/thread.c
- https://github.com/switchbrew/libnx/blob/v4.12.0/nx/include/switch/result.h
