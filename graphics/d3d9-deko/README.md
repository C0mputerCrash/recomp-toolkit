# deko3d renderer

With `deko-pipeline-check.flag` beside the NRO, startup renders a red triangle
over a blue offscreen target using the fast vertex and fragment shaders. The
GPU readback is checked and reported as `[deko3d-check] PASS` or `FAIL` in
`switch-latest.log`. Further draws sample an uploaded green texture, execute
translated D3D9 instructions, and sample a freshly rendered target. The check
covers basic vertex, raster, texture upload, sampling, synchronization and readback paths. It does
not validate arbitrary game textures or D3D9 shaders. The flag
adds a GPU wait at startup and should be absent for performance measurements.

For visual diagnosis, place `deko-capture.flag` beside the NRO. At frames 120,
1200 and 3600 the renderer saves paired backbuffer and swapchain BMPs beside the
NRO and logs their RGB difference count. Capturing waits for the GPU and writes
to the SD card, so disable the flag for timing measurements.

Build the experimental Switch renderer with `tools/build.py --target switch --deko3d`.
The OpenGL renderer remains the default. The deko3d renderer uses precompiled UAM
shaders for fixed function, common shaders and a general D3D9 interpreter.

`--deko3d-jit` also builds an experimental runtime shader compiler and implies
`--deko3d`. The build fetches the pinned C/C++ UAM sources from
[SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD/tree/136f8d12c10b740be28acc9656db4eb352244e9f/runtime/third_party/uam)
into the ignored build directory. It requires Git and network access on the first
build. The compiler runs on the Switch without Rust. The source and modifications
are described in that project's `PATCHES.md`; licenses are in `licenses/`.

For GPU API diagnostics, add `--deko3d-validation` to link `libdeko3dd`.
Warnings and errors are written to stderr with the `[deko3d-validation]` prefix.
Use the release library for performance measurements. Validation can stop the
application on an invalid GPU call.

With `render-metrics.flag`, the watchdog alternates between
`deko-progress-0.txt` and `deko-progress-1.txt` beside the NRO. Each file is
closed after writing so it can be downloaded while the application is running.
The snapshots include the last present, current GPU call and most recent slow
render phases. Copy both files after a stall. `switch-latest.log` may remain
locked until the application exits.

Place `deko-jit.flag` beside the NRO to use precompiled shader entries. Missing
entries use the interpreter. The experimental on-device UAM worker can be
enabled separately with `deko-runtime-uam.flag`. It has crashed on Switch in
Mesa's shader optimization and should remain disabled for normal testing.
The worker holds up to 128 compiled programs for the process lifetime. No disk
cache is written. `deko-metrics.flag` reports fixed, fast,
interpreted and JIT draw counts. Remove the JIT flag for an A/B comparison using
the same NRO. Compilation consumes CPU and RAM, including an 8 MiB worker stack.
Hardware correctness and performance require verification on a Switch.

Place `deko-direct-present.flag` beside the NRO to render the implicit
backbuffer directly into an acquired swapchain image. This experimental mode
requires discard-style backbuffer contents after presentation and supports the
32-bit color formats. Without the flag the separate backbuffer and blit remain
active. Direct-mode captures contain only the swapchain image.

Shader data in the batch upload arena is allocated at fresh, 256-byte-aligned
offsets. Shader caches are invalidated when starting a batch and when uploading
separate JIT code. Place `deko-conservative-flush.flag` beside the NRO to also
invalidate them after each shader-data upload for comparison. Check image
correctness and `shader_flushes` on hardware before relying on the optimization.

Render-to-texture reads in the fragment stage use a fragment barrier. Vertex
texture reads and pending copies retain the stronger ordering. Place
`deko-full-texture-barrier.flag` beside the NRO to compare with the previous
ordering. The pipeline check uses the same barrier selection.

With `RECOMP_RENDER_SPLIT=1` the renderer runs on a thread of its own. The
thread that makes the D3D9 calls sends it the state that changed, buffer and
texture contents, and the calls. Calls that return a result wait for it, and
presenting allows one frame of delay. Failed calls appear only in the log.
The `[render-split]` metrics give the renderer thread's CPU time and what the
caller spent waiting for it.

The metrics include `gpu_sample_ms`, a single sampled frame's GPU time between
presentation blits. The sample is taken every 120 frames and read after a fence
without waiting. A value of `-1` means no completed sample was available.
Timestamp reports flush the tiled cache, so the sampled frame has measurement
overhead. `wall_ms` remains the average elapsed time over the reporting interval.
`draw_cpu_sample_us` samples one in 64 draw calls, including any waits inside
the call. `batch_wait_ms` and `acquire_ms` accumulate CPU wall time spent
waiting for batch reuse and acquiring swapchain images over the interval.

## Offline JIT inspection

The host `d3d9_deko_shader_report` target can export the same GLSL source used
by the runtime specializer. Pass the shader source directory and a fresh output
directory after the corpus directory.

```text
d3d9_deko_shader_report <corpus> <graphics/d3d9-deko/shaders> <output>
uam -s vert -o shader.dksh <output>/vs-1.vert
uam -s frag -o shader.dksh <output>/ps-1.frag
```

The report prints each exported file's corpus filename and byte offset. The
devkitPro host UAM checks source compilation. The Switch runtime uses a pinned
UAM fork, so host success alone does not establish runtime or GPU correctness.

To exercise the pinned fork's runtime API on the host, build it with native GCC
and G++ using `tools/build.py --target deko-uam-host --build-root <build-root>`.
Then run the corpus checker with the report and host compiler executables.

```text
python tools/check_deko_jit_corpus.py --report <report-exe> --compiler <deko-uam-host-exe> --corpus <corpus> --output <fresh-directory>
```

The checker records source mappings and compilation results. It validates DKSH
headers, but does not execute shaders on the GPU.
Add `--resident` to compile the entire corpus in one process with the same
resident frontend setting as the Switch worker. Per-shader times are written to
`resident-timings.tsv`.

Add `--cache` to generate and verify precompiled entries under
`<output>/resident/cache`. Copy that directory to `deko-cache` beside the NRO
and enable `deko-jit.flag`. Missing, stale or damaged entries fall back to the
interpreter unless the experimental runtime compiler is explicitly enabled. `jit_cache_hits_total` and `jit_cache_misses_total` in the metrics report cache
lookups. The cache stores the exact generated GLSL and checks the DKSH checksum.
The cache filename includes the pinned UAM revision. Update `compiler_id` in
`shader_cache.h` when changing the UAM revision in `fetch_deko_uam.py`.

## Collecting shaders on hardware

With `deko-jit.flag` enabled, add `deko-shader-dump.flag` to save cache misses
as GLSL files in `deko-shader-dump` beside the NRO. Leave
`deko-runtime-uam.flag` absent. Remove the dump flag for normal measurements,
since writing to the SD card affects timing. Copy the dump directory to the PC.
Build the `deko-uam-host` target, then run:

```text
python tools/build_deko_shader_cache.py --compiler <deko_uam_host> --dump <dump-directory> --base-cache <existing-deko-cache> --output <new-directory>
```

The output contains a verified `deko-cache` directory and a manifest. The output
directory must be new. Copy the resulting cache beside the NRO for the next run.

## Comparing OpenGL and deko3d on Switch

Place `frame-timing.flag` beside each NRO. Use the same toolkit commit, game
files, scene, resolution, clock settings and input sequence for both runs.
For deko3d, also enable `deko-jit.flag` and use the matching precompiled
`deko-cache`. Disable `render-metrics.flag`, `cpu-profile.flag`, shader dumps
and capture flags during timing. Save `switch-latest.log` separately after
each run. Warm up each renderer before measuring and repeat the same scene.

The log reports inter-presentation times in windows of up to 120 frames or ten
seconds. Select comparable steady-state windows after the scene has loaded.
For example

```text
python tools/compare_switch_renderers.py --gl gl.log --deko deko.log --skip-gl 3 --skip-deko 3 --windows 5
```

The speedup is OpenGL mean frame time divided by deko3d mean frame time.
Values above one favor deko3d. Per-window p95 values expose stalls without
claiming a combined percentile. The tool cannot verify scene equivalence or
visual correctness. Check both on hardware before interpreting the ratio.

## Capturing a particular frame

With `deko-capture.flag` beside the NRO, optionally put a decimal frame number
in `deko-capture-frame.txt` in the same directory. Only that frame is saved.
Without the file, frames 120, 1200 and 3600 are captured as before. Each
capture writes the backbuffer and swap image, logs their RGB difference and
counts nonblack and chromatic pixels. The filename includes a session ID.
Capture stalls the GPU and writes to the SD card, so disable it for timing.

## Optional watchdog

Set `RECOMP_DEKO3D_WATCHDOG=1` to enable GPU call and per-draw phase tracking
and the alternating progress files. It is independent of
`RECOMP_DEKO3D_METRICS`, which still reports frame counters without the watchdog.
Disable the watchdog for performance measurements because phase tracking adds
clock reads and atomic stores to the draw path.

## Offline 2D pixel shader variants

The renderer selects a 2D-only pixel shader when all sampled slots contain
ordinary 2D textures or are unbound. If the matching variant is absent, it
uses the generic shader. Build a new cache directory from an existing cache
with the host UAM compiler:

```text
python tools/build_deko_shader_2d_cache.py --compiler <deko_uam_host> --base-cache <existing-deko-cache> --output <new-directory>
```

Copy the output's `deko-cache` beside the NRO. The manifest records the base
and variant counts. The original cache is left untouched. With render metrics
enabled, `ps_2d` counts draws using a specialized pixel shader.

## Optional packed shader cache

The Switch can read the existing D9K files from a single indexed file, reducing
the number of SD file opens during shader loading. Generate it with

```text
python tools/pack_deko_shader_cache.py <deko-cache-directory> <resources-directory>/deko-cache.d9pk
```

Place the pack beside the NRO. Keep the original `deko-cache` directory as a
fallback for missing or damaged entries. The reader verifies the complete
shader source, DKSH header and checksum on each hit. Invalid packs are ignored.
The pack is limited to 32 MiB and is loaded once on the first shader request.
It uses additional RAM equal to the pack size. Timing on Switch remains to be
measured.

## Optional simple-output pixel variants

When alpha testing, fog and sRGB writes are disabled, the renderer can use
a precompiled pixel shader without those output operations. The 2D sampler
specialization is preferred when available. Other states and missing variants
use the existing shader paths.

Generate a replacement pack from the existing individual D9K files:

```text
python tools/build_deko_simple_output_pack.py --compiler <deko_uam_host> --base-cache <deko-cache-directory> --output <new-pack-file>
```

Keep the original `deko-cache` directory beside the pack for fallback.
`ps_simple` in render metrics counts draws using a simple-output variant.
Hardware measurements are needed to determine the performance impact.

## Merged draws

With `RECOMP_RENDER_SPLIT=1`, consecutive draws that differ only in some vertex
float registers can become the instances of one draw.
`RECOMP_DEKO3D_MERGE_CONSTANTS` lists these registers, for example
`0-3,12-14`; without it, or with 0, every draw keeps its own call. At most 16
registers are possible. The vertex shader variant for merged draws has to be in
the pack. Without it, the draws are issued one by one.

Generate a replacement pack with the same list:

```text
python tools/build_deko_simple_output_pack.py --merged-constants 0-3,12-14 --compiler <deko_uam_host> --base-cache <deko-cache-directory> --output <new-pack-file>
```

`merged` in the `[render-split]` metrics counts the draws saved per frame. The
order of the draws and the values each one uses stay the same.
