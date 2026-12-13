# D3D9 GL sampler planning

sampler_state.h is the next portable building block for the GL backend.
It handles D3DSAMP_ADDRESSU/V/W (wrap, mirror, clamp, border, optional
mirror-once), ARGB border color, point/linear magnification, point/linear
and optional anisotropic minification, none/point/linear mip filtering,
DWORD float LOD bias, MAXMIPLEVEL (the largest mip to expose, not the last
mip), MAXANISOTROPY, and the sRGB-read request. It stores guest values and
produces a separate checked sampler/resource plan. Unknown states, invalid
values, nonfinite bias, missing capabilities and absent/out-of-range mips
are reported instead of silently translated. Anisotropic magnification,
convolution filters, displacement and multielement textures are not in
this subset. The chosen anisotropy maps to GL's implementation-defined
anisotropic minification, not a claim of D3D9 pixel-identical filtering.

The adapter applies a complete sampler object (wraps, filters, border,
bias, LOD limits, comparison disabled, optional anisotropy reset). It
never changes a shared texture object. The renderer must own sampler
creation, caching, deletion, texture/unit binding, GL error checks, and
texture-view/resource selection for first_level, level_count and srgb.
Levels are contiguous and defined from mip 0. MIPFILTER=NONE exposes
only the selected mip; a mipmapped plan exposes the remaining chain.
sRGB decoding requires a compatible resource/view; a linear/sRGB
switch cannot be emulated by blindly applying a sampler parameter.
A successful plan does not implement resource views or prove that
immutable storage/views are supported on the target. This is deliberately
not wired into the GL probe or the guest renderer yet.

Portable test, independent of the render-state PR:
    cmake -S graphics/d3d9-gl/tests/sampler -B build/gl-sampler-cpu
    cmake --build build/gl-sampler-cpu --config Release
    ctest --test-dir build/gl-sampler-cpu -C Release --output-on-failure

The regression covers 2250 address/filter combinations, capability
refusals, malformed states, transactional failure, base-mip selection,
ARGB border color, bias and anisotropy reset. The next integration needs
real Switch GL capability queries, actual sampler objects and texture
sampling/readbacks with distinct mip colors, border/wrap and sRGB
fixtures, including two units bound to one resource with distinct plans.
Do not globally change shared texture BASE_LEVEL or internal format.
No new hardware results are assumed.

References:
- https://learn.microsoft.com/windows/win32/direct3d9/d3dsamplerstatetype
- https://learn.microsoft.com/en-us/windows/desktop/direct3d9/d3dtexturefiltertype
- https://registry.khronos.org/OpenGL/extensions/EXT/EXT_texture_filter_anisotropic.txt
