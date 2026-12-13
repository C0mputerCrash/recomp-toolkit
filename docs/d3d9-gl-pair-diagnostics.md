# Live D3D9 GLSL shader pair diagnostics (Windows)

This is an opt-in diagnostic for the existing WGPU guest renderer, not
a backend selector. Set RECOMP_D3D9_GL_VALIDATE_PROGRAMS=1 before launching
the Windows application or headless host. Leave it unset for normal play
and performance comparisons. RECOMP_D3D9_GL_VALIDATE_SHADERS remains a
separate existing single-stage diagnostic.

At the four guest draw entrypoints (DrawPrimitive, DrawIndexedPrimitive,
DrawPrimitiveUP, DrawIndexedPrimitiveUP), after existing host/guest
buffer validation, query the currently bound shader handles from Rust,
rather than validating transient pairings at SetShader calls. This moves the
existing PROGRAMS diagnostic from the setters to actual attempted draws.
That includes shaders selected through stateblocks/effect passes as
represented in the actual Rust binding state. Fixed-function or mixed
fixed/programmed stages are skipped. The tracker attempts each exact
nonzero VS/PS handle pair once, including failures, up to 1024 distinct
pairs per D3d9HostDevice; a single coverage-cap warning indicates that
later distinct pairs are not checked. Shader handles are monotonically
allocated and immutable in D3d9Objects. No pair cache is shared across
devices.

Retrieve the actual bound bytecode, translate both DEFAULT GLSL variants
and compile/link them in the existing isolated WGL 4.3 context using
the existing bounded source-keyed ProgramCache. Cached programs remain
owned by the diagnostic context; no program names escape into WGPU.
Activation and cache teardown do not steal another current WGL context. A foreign context, translation,
compile/link or context error is reported, not fatal to the original
WGPU draw. The ordinary WGPU draw and its HRESULT remain unchanged.
The diagnostic does not set shader constants, infer sampler/texture
variants, validate semantic input binding, render pixels or measure FPS.

Log markers:
- d3d9: GL default shader pair linked vs=... ps=...
- d3d9: GL default shader pair failed vs=... ps=...: ...
- d3d9: GL shader pair diagnostic coverage capped at 1024 distinct pairs

The first pair result is not necessarily a successful original D3D9 draw:
it is observed before dispatch. Pair failures can indicate translation
or linkage problems for default variants, not prove actual game-shader
incompatibility with the final specialized GL renderer. Driver context
setup and compilation make this diagnostic unsuitable for benchmarking.

Validation:
- central d3d9-gl-tests: tracker exact-pair identity, duplicate skip,
  fixed-function skip, capacity/reset; WGL valid pair, independently
  valid but type-incompatible fragment shader, failed link, successful
  link after failure, refusal to steal a current foreign WGL context during activation and teardown.
- Windows headless stub build (with VS developer environment).
- Then isolated real-game build/run using existing generated guest code,
  separate profile, record shader pair counts and exact first failures.
  Compare against an ordinary WGPU run; do not rebuild/regenerate guest
  code unnecessarily or claim an OpenGL game renderer.
