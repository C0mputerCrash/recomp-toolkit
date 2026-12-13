# D3D9 GL mip-chain layout

The allocation-free mip_chain.h helper builds a checked contiguous
2D mip chain from level zero using texture_upload.h's five existing
formats: A8R8G8B8, X8R8G8B8, DXT1, DXT3 and DXT5. Partial chains are
supported, but every declared level must be present. Dimensions halve
with a minimum of one; BC levels round up to complete blocks, including
the final 1x1 level. Each level has an explicit source offset and pitch.
Ascending nonoverlapping source intervals, row/block-row pitch, source
bounds, packed offsets and total packed payload budget are validated
before any destination write. Padding between rows or levels is skipped.
The output plan is unchanged on failure.

pack_mip_chain copies native-format rows/blocks into caller-owned
nonoverlapping storage; no hidden allocation, format conversion or BC
decode. A renderer may instead use the per-level descriptors directly
for zero-copy tight uploads. The plan reports both exact packed native
payload bytes and logical RGBA8 bytes for the same mip dimensions.
These are not actual host/driver allocations; a caller must account
separately for upload scratch, resource views, driver overhead and
additional decoded storage. The supplied budget is the native packed
payload limit, not a limit on the alternative RGBA8 size.

This does not create GL textures, choose sampler views, generate mips,
or handle dirty regions, cube/volume textures, sRGB, lock/update, or
device reset. Those are subsequent integration tasks. No changes to the
existing GL probe or guest renderer; this PR is independent of the
render-state and sampler PRs.

Portable regression:
    cmake -S graphics/d3d9-gl/tests/mip -B build/gl-mip-cpu
    cmake --build build/gl-mip-cpu --config Release
    ctest --test-dir build/gl-mip-cpu -C Release --output-on-failure

The test covers 10,890 complete chains (five formats, 33x33 dimension
pairs, two padding patterns), exact packed bytes, RGBA8 sizes, partial
chains, overlap/truncation/budget rejection, canaries and overflow.
It also verifies that invalid inputs leave the destination untouched.
The next GPU test should upload distinct per-level fixtures and sample
explicit LODs, including odd BC dimensions and the smallest levels.
