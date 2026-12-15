# First Switch hardware bring-up

This is a standalone diagnostic homebrew NRO, not a game port or a renderer.
It does not contain any game files, generated translation, runtime or shaders.

Use an installed devkitPro Switch development environment (devkitA64, libnx and
switch-tools). On Windows, run native Python with DEVKITPRO and DEVKITA64 set
to Windows-accessible paths such as C:/devkitPro and C:/devkitPro/devkitA64.
The OpenGL target launches the installed MSYS2 CMake through its sibling
bash.exe and translates build paths with cygpath, as required by Switch.cmake.
Build through the existing toolkit entrypoint:

    python tools/build.py --target switch-probe --build-root <ignored-build-dir>

Each attempt writes to a new switch-probe/build-* directory. Successful
attempts contain the ELF, map, NRO, NACP and build.json (compiler, commands,
source and NRO hashes). No automatic deployment or game regeneration.

Copy only recomp-switch-probe.nro to an ordinary homebrew directory on the SD
card of your own already homebrew-capable Switch. Start the probe normally in
the homebrew menu. Test in application mode for representative process memory;
an applet-mode run is also useful but has different limits. Do not compare
the two as equivalent. Press PLUS to exit once the summary appears.

The probe writes sdmc:/switch/recomp-probe/latest.txt (replaced on each run)
and an exclusive temporary binary test file that is removed afterwards.
Preserve the report after each run; note the NRO SHA, model, launch mode and
firmware. No game installation, save or system settings are modified.

A 2 GiB reservation is a libnx virtual address reservation only, not a
2 GiB allocation. In application mode, only if process memory and syscall
hints permit, map/touch/unmap 32 MiB at its base. Do not touch the rest of the
reserved address space. The probe never requests extra heap size, JIT/code
memory, overclocking or system-level privileges. A skipped physical mapping
is not a successful mapping. Report failures and skips separately.

The existing MirapolisInvestigation reference (c4bab9362cb0e5307763eb06b0ec3f67b01c4b87)
uses devkitA64/libnx with switch-sdl2 and switch-mesa (OpenGL 3.3 core), and
uses a 1 MiB pthread stack to accommodate translated code. This probe tests
that explicit stack size and a separate bounded 32 MiB heap allocation in
application mode. The reported process memory can include the pre-reserved
libnx heap; mapping and malloc results therefore measure different paths.
Neither one proves a full 2 GiB read/write guest arena.

Next: isolated SDL2/OpenGL 3.3 clear/triangle/texture/depth/instanced-draw
probe using that same toolchain, then a real generated-C fixture using the
runtime ABI, then a Horizon platform implementation and renderer.
Keep deko3d as a separate alternative rather than a prerequisite. The existing OS layer is Win32/POSIX,
and the existing wgpu backend is not proven on Horizon. The Windows native
effect compiler is not available on Switch; portable FXO inputs are distinct
from native GPU shader binaries. No full guest/graphics claim from this probe.

References: https://github.com/switchbrew/switch-examples/tree/master/templates/application
and https://switchbrew.github.io/libnx/virtmem_8h.html .

## OpenGL hardware probe (second stage)

After the platform probe, install the same switch-sdl2/switch-mesa packages
as the reference port and build:

    python tools/build.py --target switch-gl-probe --build-root <ignored-build-dir> --jobs 2

This target uses the devkitPro CMake Switch.cmake toolchain and the static
SDL2 pkg-config dependencies, like MirapolisInvestigation. In Windows
devkitPro/MSYS2, use the same SDK shell and accessible path conventions as
the existing reference build; the native Python toolchain must resolve
DEVKITPRO to the real SDK directory. See the fresh switch-gl-probe/build-*
directory for its NRO, ELF, CMakeCache.txt and build.json.

Launch the NRO in application mode on the same Switch. It requests one
OpenGL 3.3 core context (no cross-thread/context sharing). It logs driver,
limits, program-binary support, process memory, compile/link and draw/readback
timing, tests an RGBA8 render target with D24S8 depth/stencil, sampled RGBA8
texture, indexed instanced draws with per-instance vertex attributes,
depth rejection and exact/tolerance-1 pixel values. Blits to the window and
submits one swap; red/green blocks should be visible for up to eight seconds.
The v5 report is sdmc:/switch/recomp-probe/graphics-v5-latest.txt (earlier
versions used graphics-latest.txt, graphics-v2-latest.txt, graphics-v3-latest.txt
and graphics-v4-latest.txt). Preserve it and
the build manifest. Report whether the image was actually visible.

This is synthetic, not a game benchmark. No D3D9 compatibility, shared
context, native shader translation, memory-budget or FPS proof. A successful
probe establishes an initial renderer candidate. GL binary cache support
may report zero formats; do not assume persistent program binaries.

### Sparse arena probe v2

The platform probe now exercises the separate SwitchArena primitives in
platform/switch_arena.{c,h}. A reservation can hold up to 64 disjoint,
page-aligned explicit mappings; exact unmaps and release track ownership
and preserve failed mappings for a retry. The probe maps 32 MiB at the
base, one page at 1 GiB and two pages at the very end of the 2 GiB arena.
It checks range/overlap rejection, independent contents, a cross-page
store, the last byte, release and zero-fill on a remap. Total simultaneously
mapped bytes are at most 32 MiB + 12 KiB, subject to the existing memory/
mode/syscall gate. It never accesses an unmapped interval.

This is an isolated platform primitive, not an implementation of the
existing os_vm_reserve contract. The runtime currently expects its whole
guest arena to be readable/writable and performs raw direct-pointer accesses.
Integrating sparse backing requires explicit guest memory commitment/lifetime
semantics for loader, heaps, stacks, VirtualAlloc, auxiliary modules and
direct spans. Do not substitute SwitchArena.base for g_mem in the real
runtime before that work. A failed/unsupported physical mapping is a
real portability finding, not grounds for assuming demand paging.

### Probe v3: distinguish kernel headroom from the existing heap

Build the ordinary probe first (unset RECOMP_SWITCH_PROBE_HEAP_MIB or set 0).
It retains the existing allocation policy and writes latest.txt. The report
now identifies loader heap override/size, firmware version, malloc mapping
size and each independent physical mapping gate, including both syscall hints
even when memory headroom is insufficient.

For a separate application-mode diagnostic build set the build-time environment
variable RECOMP_SWITCH_PROBE_HEAP_MIB=128, then run the same switch-probe
target. Unset the variable afterward. Use a separate NRO/build manifest; this
variant writes heap128-latest.txt. It defines libnx's documented weak heap
size setting, not a runtime heap shrink. If the loader supplies an override,
libnx uses that instead and the report explicitly says so. Do not modify the
loader, firmware, system settings, or force a mapping to make this work.
The physical mapping gate is unchanged: at least 32 MiB + 12 KiB plus 64 MiB
unallocated process headroom and both syscall hints. A low total-minus-used
does not measure free space inside an already allocated newlib heap. A skipped
map is still a skip. Do not use the bounded-heap binary in applet mode.

See libnx v4.12.0 nx/source/runtime/init.c (heap initialization precedence):
https://github.com/switchbrew/libnx/blob/v4.12.0/nx/source/runtime/init.c

### OpenGL probe v2: D3D9 texture uploads

The same switch-gl-probe target now tests the reusable
graphics/d3d9-gl/texture_upload.h layout helper. It validates dimensions,
source extent and row/block-row pitch, packs padded rows without reading
their padding, and leaves tight inputs zero-copy. The first format subset
is A8R8G8B8/X8R8G8B8 (little-endian BGRA upload, X8 alpha swizzled to one)
and DXT1/3/5 (BC1/2/3). Unsupported formats or truncated data are rejected.
The manifest records the helper hash.

The existing instancing/depth test runs first. The same geometry with
white tint then samples a pitched 2x2 BGRA image at (0.75,0.75) and
checks the four channels, including ignored X8 alpha. A native S3TC
capability line reports DXT1/3/5 independently; where advertised,
synthetic compressed blocks must sample the expected RGBA (including
DXT3/5 alpha) without GL errors. Unadvertised native compressed formats
are explicitly skipped, not claimed supported; a CPU decode fallback
would still be required. The original smoke image is restored for swap.

This is a backend building block and driver probe, not full D3D9
resource management. Mips, sRGB, lock/update, cubemaps, render-target
formats, compressed fallback, shaders and device state remain open.
The graphics result PASS means required cases and advertised compressed
cases passed; inspect native_s3tc and SKIP lines before choosing a backend
policy. No persistent GL program binaries are used.

### OpenGL probe v3: software DXT fallback

The reusable graphics/d3d9-gl/dxt_decode.h decodes one pitched BC1/2/3 mip
into caller-owned, tightly packed RGBA8 without a GL context. It validates
source and output extents before writing, handles partial edge blocks,
DXT1 transparent mode, DXT3 explicit alpha, and both DXT5 alpha modes.
Source and output must not overlap. It does not allocate or silently
change the format; callers must enforce their upload and memory budgets.

The v3 probe runs a CPU selftest for palette selectors, alpha selectors,
pitched 5x7 edges, canaries and rejection of truncated spans, then forces
software uploads of all three formats and a transparent DXT1 block even
when native S3TC is advertised. Native advertised cases still run
separately. Missing native compression is no longer a blocker for these
synthetic cases. Both new headers are hashed in build.json.

A software RGBA8 fallback consumes more texture memory (up to 8x BC1 or
4x BC2/3 for dimensions divisible by four), and these tests do not measure
real asset budgets, speed, sRGB, mipchains or the game renderer. Preserve
native compression where verified; use CPU decode as a fallback, not as
a global default. No hardware results are assumed from v2.

### OpenGL probe v4: draw-state translation

graphics/d3d9-gl/render_state.h implements a portable, validated subset
of D3D9 render states: depth enable/write/function, alpha blending with
separate RGB/alpha factors and equations, ARGB blend constant, culling
with explicit guest-to-GL winding convention, two-sided stencil on an
8-bit stencil attachment, four color-write masks, scissor enable.
Unsupported values and states return false without silently mutating the
stored state. The adapter reapplies all supported fields, including
disabled features. The caller must handle shader alpha test/fog, viewport
and scissor rectangles, attachment selection, clear-time mask overrides,
coordinate conversion and stateblock/GetRenderState integration. This is
not the complete D3D9 state machine. BOTH* and 9Ex dual-source blend
factors, W-buffer, depth bias and non-solid fill are not implemented.
The GL mapping of the subset still needs device validation.

Portable CPU regression:
    cmake -S graphics/d3d9-gl/tests -B build/gl-state-cpu
    cmake --build build/gl-state-cpu --config Release
    ctest --test-dir build/gl-state-cpu -C Release --output-on-failure

The v4 graphics probe retains v3's texture tests, then uses the actual
adapter and D24S8 FBO to test separate alpha blending, color write mask,
depth-write disable and depth rejection, cull/winding flip, stencil
write/reject/accept and two-sided selection, and scissor enable/disable.
Each case checks a known pixel and GL error, then restores the old
fixture before the final red/green blit. Manifest hashes the new header.
No renderer-wide wiring, asset draws, shader translation or FPS claim.

### OpenGL probe v5: actual resource and draw integration

The v4 hardware run passed all 13 draw-state pixel checks; the new
resource fixture retains those checks and uses the merged sampler,
vertex/index and mip-chain planners to submit real GL operations.
It creates a separate shader, VAO, buffers, sampler objects and textures
on the existing RGBA8/D24S8 FBO. Four instances, two records with divisor
2, nonzero vertex-stream offsets, nonzero start index, signed base vertex
-4 and normalized D3DCOLOR BGRA must produce four expected colors.
The same indexed instanced draws then sample the packed, pitched
4x4/2x2/1x1 BGRA chain at explicit integer LODs. Two sampler objects
simultaneously bind the same texture on different units; repeat vs
border at an out-of-range coordinate must yield different pixels.
A pitched odd 7x5/3x2/1x1 BC1 chain is packed, decoded into caller-owned
RGBA8, uploaded and sampled. Native BC1 runs separately if advertised.
Five named cases, four pixels per case when native is available;
unadvertised native BC1 is an explicit skip, not a pass. Existing
native/CPU DXT1/3/5 checks are still required as before.

The fixture uses complete mip chains, not per-sampler texture-level
mutation; it logs mirror-once/anisotropy/LOD bias capabilities but does
not pixel-test them. No sRGB/texture view allocation, nonzero base-mip
views, mixed resource formats, shader translation or game renderer yet.
After fixture cleanup, restore the original program, VAO and image
before the red/green blit. A GL error during successful fixture cleanup
fails the run. Manifest hashes the fixture and all three planner headers.

Run the existing switch-gl-probe build target, with a new build root and
unique NRO name. Preserve graphics-v4-latest.txt. Read back the v5 report
and confirm the visible blit separately. Synthetic draws do not establish
game FPS, resource budgets or complete D3D9 compatibility.

### Draw submission state ownership

The shared v13 fixture uses sparse shader-register locations and an unused
COLOR1 declaration entry, via the shader semantic binder. The submitter's
attribute-state tracking is now explicitly tied to its VAO. Maintain one
DrawSubmissionState per live VAO; initialize it only for a freshly created
VAO (or seed its known enabled locations from that same VAO). Do not clear
tracking on a live VAO without disabling its attributes. A different VAO,
out-of-range prior location or duplicate prior location is rejected before
any GL calls. The additional CPU regression covers indexed/nonindexed points,
zero shader inputs, unused declaration streams, malformed semantic metadata,
and stale-attribute cleanup. No new hardware report or fixture version is
required by this CPU hardening alone; existing v13 is still a pending device
acceptance run for the previously built version.

## Rust toolchain probe

The game host links the Rust renderer (graphics/d3d8-wgpu) as a static
library. Rust's aarch64-nintendo-switch-freestanding target offers only core
and alloc, no std. Before any renderer work targets Horizon, this probe shows
that no_std + alloc Rust built for that target links into an ordinary libnx
NRO and runs there:

    rustup toolchain install nightly --component rust-src
    python tools/build.py --target switch-rust-probe --build-root <ignored-build-dir>

The crate (platform/switch_rust_probe) allocates through newlib malloc and
memalign, aborts on panic, and checks a 1 Mi-element sort, a BTreeMap, u128
multiply/divide/shift (compiler-builtins against libgcc), an f64 series and
page-aligned allocations. main.c prints the report and writes
sdmc:/switch/recomp-probe/rust-v1-latest.txt, then waits for PLUS. The build
directory holds the NRO, ELF, map and build.json (rustc and compiler versions,
commands, source, static library and NRO hashes).

A pass proves the toolchain and link path only. It does not make the existing
renderer build for Horizon: d3d8-wgpu, wgpu, naga, image and cxx need std.
