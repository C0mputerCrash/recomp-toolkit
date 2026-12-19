# deko3d renderer

Build the experimental Switch renderer with `tools/build.py --target switch --deko3d`.
The OpenGL renderer remains the default. The deko3d renderer uses precompiled UAM
shaders for fixed function, common shaders and a general D3D9 interpreter.

`--deko3d-jit` also builds an experimental runtime shader compiler and implies
`--deko3d`. The build fetches the pinned C/C++ UAM sources from
[SwitchWakerHD](https://github.com/centollOS/SwitchWakerHD/tree/136f8d12c10b740be28acc9656db4eb352244e9f/runtime/third_party/uam)
into the ignored build directory. It requires Git and network access on the first
build. The compiler runs on the Switch without Rust. The source and modifications
are described in that project's `PATCHES.md`; licenses are in `licenses/`.

Place `deko-jit.flag` beside the NRO to enable JIT at runtime. A background
thread compiles eligible straight-line shaders to DKSH. Draws use the interpreter
until compilation finishes. Control flow and shaders above the size limit retain
the interpreter. The cache holds up to 128 compiled programs for the process
lifetime. No disk cache is written. `deko-metrics.flag` reports fixed, fast,
interpreted and JIT draw counts. Remove the JIT flag for an A/B comparison using
the same NRO. Compilation consumes CPU and RAM, including an 8 MiB worker stack.
Hardware correctness and performance require verification on a Switch.

The metrics include `gpu_sample_ms`, a single sampled frame's GPU time between
presentation blits. The sample is taken every 120 frames and read after a fence
without waiting. A value of `-1` means no completed sample was available.
Timestamp reports flush the tiled cache, so the sampled frame has measurement
overhead. `wall_ms` remains the average elapsed time over the reporting interval.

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
