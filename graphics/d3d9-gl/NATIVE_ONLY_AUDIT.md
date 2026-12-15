# D3D9-GL Native-Only Audit

Status updated 2026-12-15 after Step 3B (`RECOMP_D3D9_GL_NATIVE_ONLY=ON` in `recomp_dx`).
This document tracks the boundary between the native C++ renderer/adapter and the
remaining D3DX effect/image services.

## Source map

| Area | Native C++ path | Remaining Rust/CXX Bridge dependency |
| --- | --- | --- |
| GL frame/device API | `frame_device.h` and `frame_device.cpp` use the portable `GlApi`/context interfaces; they contain no `rust::` or `recomp::d3d` types. | None in the frame-device layer. |
| Shader translation/cache | `shader_ir`, `glsl_translator`, `ProgramCache`, and `ProgramBinaryDiskCache` are C++ and the GL draw path uses them. | `dx/d3d9.cpp` still creates/destroys guest shader objects and calls Bridge functions for shader bytecode/size and effect-managed shaders. D3DX effect and constant-table behavior remains Bridge-backed. |
| CPU resource shadow | `CpuShadowResources` stores buffer and texture bytes and `NativeD3d9ResourceView` exposes native snapshots. Common buffer/texture/surface creation descriptors are derived from D3D9 create requests. GL buffer locks use `NativeGuestBuffer` to stage guest writes and update only writable ranges in the C++ shadow. `NativeGuestTexture` (`guest_texture_shadow.h/.cpp`) provides the matching C++ staging for 2D/cube/volume textures and surfaces, but the COM adapter does not call it yet. | `D3d9HostResource` still owns `rust::Box<D3d9Resource>`, `GuestBuffer`, and `GuestTexture`. Resource create/registration, the adapter wiring of texture locks and dirty rects, mip generation and reset/lifetime remain Bridge-backed. D3DX-created and imported/reset resources still require Bridge descriptor queries. |
| Buffer snapshots | Clean native buffers are consumed through `NativeD3d9ResourceView`. The GL guest Lock/Unlock and draw-time sync paths now use C++ `NativeGuestBuffer`, C++ guest-memory callbacks, and a per-device retained-staging budget. | The first/invalidated snapshot fallback calls Bridge buffer descriptor/byte getters; buffer resource creation and other resource operations remain Bridge-backed. Windows WGPU continues to use Bridge guest-buffer staging. |
| Texture snapshots | Clean native textures resolve from `CpuShadowResources`; unlock paths preserve pitch and slice pitch. | A dirty fallback queries Bridge texture metadata, requests stale-level readback, then obtains CPU level metadata and bytes through Bridge getters. Update, render-target readback, mip generation and D3DX stores still originate in the Bridge-backed resource. |
| Render targets | `NativeDeviceState` holds target bindings; `RenderTargetCache` and GL `StretchRect` use native resource views first when registered. | `SetRenderTarget`/`GetRenderTarget`, depth binding, implicit backbuffer/depth registration, reset and present still call Bridge APIs. Native target bindings are mirrors after Bridge validation. |
| Device state | `NativeDeviceState` stores render/sampler/texture-stage state, viewport/scissor, transforms, material, lights, clip planes, shader constants, stream bindings, indices, declarations, shader bindings, and selective D3D9 state-block snapshots. The GL bound-draw and UP-draw sessions consume `NativeDrawDeviceView`; successful setters mirror state into C++, while state-block create/begin/end/capture/apply/destroy keep a parallel native snapshot. It stores and exposes the full 512-register vertex float bank used by uniform capture. | The Bridge remains authoritative for validation, actual state mutation and handles. The C++ state blocks are mirrors, not yet a replacement; most guest getters, device setup/reset and resource/shader/declaration lifetime still use Bridge calls. |
| Guest COM adapter | C++ guest callbacks and GL draw submission live in `dx/d3d9.cpp`. For an active GL device, buffer Lock/Unlock and draw-time locked-buffer sync use the native C++ staging path; WGPU keeps the Bridge path. | The callbacks still use Bridge-owned `D3d9HostDevice`/`D3d9HostResource` and Bridge result/request types for device, resource, shader, query, D3DX, texture-lock, and guest-memory operations. The adapter has not been compiled without generated Bridge headers. |
| CMake selection | `RECOMP_D3D9_GL_NATIVE_ONLY=ON` is now supported in `dx/CMakeLists.txt`, `graphics/d3d9-gl/CMakeLists.txt`, and `host/CMakeLists.txt`. It compiles and links `recomp_dx`, `recomp_dx_null`, `d3d9_native_dx_tests`, `pad_tests`, and `null_host_link` using `dx/d3d_bridge_native.h/.cpp` + `dx/d3d_legacy_native_stubs.cpp` with zero Cargo, `rustc`, `d3d8-wgpu`, or CXX bridge headers. | `RECOMP_D3D9_GL_NATIVE_ONLY=OFF` keeps the existing Windows WGPU reference path unchanged. D3DX Effect/ConstantTable/image-decode calls in `d3d_bridge_native.cpp` fail closed with `StatusCode::Unsupported` until ported natively. |

## What current checks prove

- The standalone native renderer target and its CPU tests compile/link without Rust or CXX.
- The `switch-gl-probe` compiles and links the native renderer/resource/state core with devkitA64; it does not compile `dx/d3d9.cpp` or prove an Anno host link.
- The direct Windows Clang syntax check parses `dx/d3d9.cpp` against the generated Bridge headers; it is not a native-only compile or link test.
- Native bound-geometry preparation reads stream/index/declaration values from `NativeDrawDeviceView`; the resource adapter can still fall back to Bridge snapshots when a CPU shadow is marked dirty.

## Remaining work to remove the Bridge from the Switch game build

1. Replace the Bridge-owned `D3d9HostResource` backing with native resource ownership and guest-memory callbacks. Route every create/lock/unlock/update/readback/reset path to the native CPU shadow or native GL resource implementation.
2. Replace `D3d9HostDevice` Bridge-backed state/device services with C++ implementations, including guest getters and shader handles. Stream/index/declaration state and state-block snapshots now have native mirrors, but Bridge validation/application remains authoritative. Keep Windows WGPU behavior on its existing target.
3. Implement the D3DX/COM services the game uses without depending on CXX Bridge types; isolate unsupported legacy operations explicitly.
4. Split CMake source/target selection so a real `recomp_dx` guest adapter can compile and link with no generated `d3d_bridge.h`, `rust/cxx.h`, Cargo target, or `d3d8_wgpu` library. Add a link test for that target before claiming Switch-host readiness.

## 2026-12-15 — Native guest buffer staging slice

`NativeGuestBuffer` implements per-resource guest staging, heap-generation
checks, nested locks, retained allocation accounting, read-only locks, and
range-limited CPU-shadow updates in C++17. The GL COM adapter selects it for
buffer Lock/Unlock and draw-time sync; the Windows WGPU route keeps the existing
Bridge staging. A dirty initial/reset shadow still resolves through the
Bridge-backed `native_buffer_view` fallback, so this is not yet a Rust-free
guest-resource implementation.

The fast native CTests cover writable/read-only and nested buffer locks, sparse
write ranges, retained staging reuse, invalid requests, and stale heap
generations. `switch-gl-probe` compiles the new source with devkitA64, but its
NRO does not link the guest adapter or prove a native-only `recomp_dx` build.

## 2026-12-15 — Native draw geometry state in the GL session

Toolkit commit `723bffb9` changes the active GL bound and UP draw sessions to
prepare geometry through `NativeDrawDeviceView`. Successful stream-source,
stream-frequency, index, vertex-declaration and FVF calls mirror their values
into `NativeDeviceState`; declaration records retain the guest handle so the
native view resolves the same active object. Applying a state block refreshes
these bindings from the existing reference device. The native GL draw path now
fails explicitly if that mirror becomes invalid. WGPU still uses its existing
Bridge-backed path.

### Verification

- Standalone native renderer: **24/24 CTests PASS** with
  `RECOMP_D3D9_GL_NATIVE_ONLY=ON`; `native_device_test` also feeds a guest-keyed
  declaration through native bound-geometry planning.
- devkitA64 `switch-gl-probe`: **13/13 build steps PASS**, GCC 16.1.0, using
  `C:\devkitPro` and its installed Switch SDL2/Mesa libraries. NRO
  `C:\d9s3-native-geometry-20261215\switch-gl-probe\build-uahugsu0\recomp-switch-gl-probe.nro`,
  **6,168,632 bytes**, SHA-256
  `1BFE6402AFF008BCA4C9944F4255B234776A405862B17EB0038B5F7E4B2A86CE`.
- `dx/d3d9.cpp` Clang `-fsyntax-only` against the Windows Bridge headers: PASS
  with the same five existing warnings. This was not a native-only adapter
  build or link.
- Targeted `tools/format.py`, `tools/check_game_literals.py`, and
  `git diff --check`: PASS. No Cargo/rustc, Anno run, or guest regeneration.

The requested rust-free `recomp_dx` configure/build/link remains open. Resource
creation and several dirty-snapshot fallbacks, D3DX/COM services, and most
device lifecycle APIs still depend on the Bridge; see the dependency rows above.

## 2026-12-15 — Native state-block shadow

`NativeDeviceState` now supports selective ALL, PIXELSTATE and VERTEXSTATE
blocks, Begin/End recording, Capture and Apply. The state masks follow the
existing D3D9 reference categories for render states, texture-stage states,
samplers, textures, shaders, constants, streams/frequencies, viewport/scissor,
transforms, material, lights, clip planes, indices and declarations. The
existing COM helper mirrors successful Bridge operations into this C++ layer;
the Bridge remains authoritative and the renderer is not yet a Rust-free
`recomp_dx` target.

The fast native CTests cover category selection, deferred Begin/End recording,
apply/capture behavior and invalid handles. Windows `d3d9-gl-tests` pass
32/32. The devkitA64 `switch-gl-probe` crossbuild passes 14/14 steps without
compiler warnings; it compiles `native_device.cpp` but does not build the Guest
COM adapter. Both build roots are under `C:\Anno1404Gold` and the generated
NRO is an internal crossbuild artifact, not a request for a hardware run.
Format, game-literal checks and `git diff --check` pass. No Cargo/rustc,
guest-code regeneration or Anno run was used.

## 2026-12-15 — Native vertex constant bank parity

`NativeDeviceState` now retains all 512 vertex float registers exposed by the
existing D3D9 state implementation, and `NativeDrawDeviceView` returns the full
bank consumed by the GL uniform snapshot. This lets native setter/getter paths
preserve values written above c255 instead of rejecting them or zero-filling
their later reads. The pixel float bank remains 224 registers. This is a parity
fix inside the C++ state core; the guest adapter still uses Bridge validation
and mutation for these calls.

Windows CTests pass **32/32** and the devkitA64 `switch-gl-probe` crossbuild
passes **14/14** after the change. The probe compiles `native_device.cpp`; its
NRO is only a graphics smoke-test artifact and does not link `dx/d3d9.cpp` or
the Anno guest adapter. See the latest AD1404 handoff entry for the exact build
root, NRO size and hash.

Native viewport validation now follows the reference behavior for finite depth
endpoints, including reversed ranges. Stream bindings enforce the 16-bit stride
limit and the D3D9 indexed/instance frequency flag restrictions; tests cover
valid and rejected combinations. These checks also remain inside the C++ state
core and do not bypass the Bridge in the current Guest adapter.

## 2026-12-15 — Native guest texture staging slice

`NativeGuestTexture` is the texture counterpart of `NativeGuestBuffer`: a pure
C++17 layer over `CpuShadowResources` and the same `NativeGuestMemory` callback
table, with no Rust, CXX or runtime types.

- **Locks.** `lock_rect` (2D, cube face, surface) and `lock_box` (volume) stage
  the whole subresource in guest memory, write `D3DLOCKED_RECT`/`D3DLOCKED_BOX`
  to the guest output pointer and return pitch, slice pitch and the pointer to
  the requested region. One lock per face/level may be open; a second lock
  reports `already_locked`. Flag, rect/box, face/level and block-alignment
  validation follow the reference resolver in `resource.rs`; DXT1/DXT3/DXT5
  rects must start on a block boundary and end on one or at the level edge.
  Pitches are the shadow's tight layout. DXT2/DXT4 and other formats outside
  the supported table report `unsupported_format` so the caller can fall back.
- **Commit.** Unlock (and `sync` for open writable locks) reads back only the
  locked byte range, merges it into the level and writes the result with
  `write_subresource`. Unchanged bytes do not bump the shadow generation; the
  first writable commit always materializes the level.
- **Dirty and generation tracking.** Writable locks accumulate a per-level dirty
  box unless `D3DLOCK_NO_DIRTY_UPDATE`; `add_dirty_rect`/`add_dirty_box` act on
  level 0. Each level counts the shadow modifications made through the object,
  and `note_external_write` records transfers.
- **Budget.** Staging blocks are retained under the same 64 MiB per-device limit
  and heap-generation rules as buffers. A retained block is refilled whenever the
  shadow generation moved (for example after `UpdateTexture`) or after a partial
  writable lock.
- **Transfers.** `native_update_surface` and `native_update_texture` implement
  the reference UpdateSurface/UpdateTexture rules on `CpuShadowResources`:
  system-memory to default-pool, matching format/kind, no depth or multisample,
  rect/point bounds, block alignment, mip offsets, autogen destinations and cube
  faces/volumes. `UpdateTexture` validates every level before the first write.
  Unwritten source levels copy as zeros.

The fast native CTests (`guest_texture_shadow_test`) cover these paths. Windows
`d3d9-gl-tests` with `RECOMP_D3D9_GL_NATIVE_ONLY=ON` pass **33/33** (32 before
this slice). The devkitA64 `switch-gl-probe` crossbuild passes **23/23** steps
without compiler warnings; it compiles `guest_texture_shadow.cpp` but links
neither the guest adapter nor `dx/d3d9.cpp`. The NRO is an internal crossbuild
artifact. Build roots: `C:\Anno1404Gold\d9s3-texture-shadow\windows` and
`...\switch`. No Cargo/rustc, Anno run or guest regeneration.

Still open: `dx/d3d9.cpp` does not yet call `NativeGuestTexture`; Windows WGPU
keeps the Bridge path. Lockability follows a conservative rule (default-pool
textures need `D3DUSAGE_DYNAMIC`; surfaces may not be depth-stencil) that should
be compared with the Bridge when the adapter is wired. The reference LockRect
behavior for `D3DUSAGE_AUTOGENMIPMAP` levels above 0 is not restricted here.
