# D3D9-GL Native-Only Audit

Status at toolkit commit `dd96c2dc` (`d3d9-gl: mirror remaining fixed-function state`).
This document tracks the boundary between the native C++ renderer and the still
Bridge-backed D3D9 guest adapter.

## Source map

| Area | Native C++ path | Remaining Rust/CXX Bridge dependency |
| --- | --- | --- |
| GL frame/device API | `frame_device.h` and `frame_device.cpp` use the portable `GlApi`/context interfaces; they contain no `rust::` or `recomp::d3d` types. | None in the frame-device layer. |
| Shader translation/cache | `shader_ir`, `glsl_translator`, `ProgramCache`, and `ProgramBinaryDiskCache` are C++ and the GL draw path uses them. | `dx/d3d9.cpp` still creates/destroys guest shader objects and calls Bridge functions for shader bytecode/size and effect-managed shaders. D3DX effect and constant-table behavior remains Bridge-backed. |
| CPU resource shadow | `CpuShadowResources` stores buffer and texture bytes and `NativeD3d9ResourceView` exposes native snapshots. Common buffer/texture/surface creation descriptors are derived from D3D9 create requests. Writable buffer unlocks and texture unlocks copy their staging bytes into this store. | `D3d9HostResource` still owns `rust::Box<D3d9Resource>`, `GuestBuffer`, and `GuestTexture`. Resource create/registration, guest lock preparation/commit, dirty-rect/mip/copy operations, and reset/lifetime remain Bridge-backed. D3DX-created and imported/reset resources still require Bridge descriptor queries. |
| Buffer snapshots | Clean native buffers are consumed through `NativeD3d9ResourceView`. | A dirty fallback calls Bridge buffer descriptor/byte getters. Guest buffer creation, lock, sync, unlock and budget objects are also Bridge types. |
| Texture snapshots | Clean native textures resolve from `CpuShadowResources`; unlock paths preserve pitch and slice pitch. | A dirty fallback queries Bridge texture metadata, requests stale-level readback, then obtains CPU level metadata and bytes through Bridge getters. Update, render-target readback, mip generation and D3DX stores still originate in the Bridge-backed resource. |
| Render targets | `NativeDeviceState` holds target bindings; `RenderTargetCache` and GL `StretchRect` use native resource views first when registered. | `SetRenderTarget`/`GetRenderTarget`, depth binding, implicit backbuffer/depth registration, reset and present still call Bridge APIs. Native target bindings are mirrors after Bridge validation. |
| Device state | `NativeDeviceState` stores render/sampler/texture-stage state, viewport/scissor, transforms, material, lights, clip planes, shader constants and bindings. Setters for render/sampler/texture-stage state, viewport/scissor, transforms, material, lights and clip planes now mirror successful Bridge updates. | Those setters still call Bridge for validation and mutation. Most guest getters, device setup/reset, resource/shader/declaration handles and state-block capture/apply remain Bridge-backed; state-block application refreshes only selected native shader/uniform state. |
| Guest COM adapter | C++ guest callbacks and GL draw submission live in `dx/d3d9.cpp`. | The callbacks use `D3d9HostDevice`/`D3d9HostResource` and a broad set of Bridge result/request types for device, resource, shader, query, D3DX, and guest-memory operations. The adapter has not been compiled without generated Bridge headers. |
| CMake selection | Standalone `graphics/d3d9-gl` builds the renderer, translator, resource/state core, and CPU tests without Cargo or CXX. | `dx/CMakeLists.txt` still compiles `dx/d3d9.cpp`, generates/includes the D3D bridge headers, builds the `d3d8-wgpu` Rust library, and links it into `recomp_dx`. `RECOMP_D3D9_GL_NATIVE_ONLY` is currently isolated to the renderer subproject and does not select a native guest adapter. |

## What current checks prove

- The standalone native renderer target and its CPU tests compile/link without Rust or CXX.
- The `switch-gl-probe` compiles and links the native renderer/resource/state core with devkitA64; it does not compile `dx/d3d9.cpp` or prove an Anno host link.
- The direct Windows Clang syntax check parses `dx/d3d9.cpp` against the generated Bridge headers; it is not a native-only compile or link test.

## Remaining work to remove the Bridge from the Switch game build

1. Replace the Bridge-owned `D3d9HostResource` backing with native resource ownership and guest-memory callbacks. Route every create/lock/unlock/update/readback/reset path to the native CPU shadow or native GL resource implementation.
2. Replace `D3d9HostDevice` Bridge-backed state/device services with C++ implementations, including guest getters, stream/index/declaration state, shader handles and state blocks. Keep Windows WGPU behavior on its existing target.
3. Implement the D3DX/COM services the game uses without depending on CXX Bridge types; isolate unsupported legacy operations explicitly.
4. Split CMake source/target selection so a real `recomp_dx` guest adapter can compile and link with no generated `d3d_bridge.h`, `rust/cxx.h`, Cargo target, or `d3d8_wgpu` library. Add a link test for that target before claiming Switch-host readiness.
