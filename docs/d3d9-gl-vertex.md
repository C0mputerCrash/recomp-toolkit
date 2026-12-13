# D3D9 GL vertex draw planning

The portable header graphics/d3d9-gl/vertex_draw_plan.h provides checked
topology counts, actual little-endian 16/32-bit index range validation
(including signed BaseVertexIndex) and a bounded vertex stream plan for
GL 3.3+ programmable inputs. It uses the actual fetched index min/max,
validates the D3D declared range and the last accessed byte of each
attribute before submitting a draw. Instancing supports the D3D stream
0 INDEXEDDATA count and nonzero-stream INSTANCEDATA divisors. No
allocations, no GPU calls; output is unchanged on rejected input.
Zero primitive count is a no-op; other planning functions require
nonempty draws.

The subset supports up to 16 attributes, 16 streams, DEFAULT declaration
method, unique usage/index semantics, a proper D3DDECL_END, float/half,
byte/short normalized and unnormalized formats, and D3DCOLOR as BGRA
normalized bytes. UDEC3/DEC3N, zero stride (D3D constant record is not
GL's tightly packed default), nondefault methods and unsupported
declarations require explicit alternative paths. This is a conservative
subset, not a complete D3D declaration validator. Unreferenced streams
are not checked except stream 0 frequency.

The caller maps semantic to shader locations, fills D3D missing-component
defaults as necessary, owns GL buffers/VAOs, disables stale attributes
and primitive restart, applies VertexAttribPointer/Divisor, checks
GLsizei/GLintptr limits for actual calls, and submits the matching
Draw*BaseVertex/Instanced call. The byte counts must describe current
uploaded storage and the scanned index bytes must match it. No FVF
translation, UP upload, shader translation, or resource ownership yet.

Portable test:
    cmake -S graphics/d3d9-gl/tests/vertex -B build/gl-vertex-cpu
    cmake --build build/gl-vertex-cpu --config Release
    ctest --test-dir build/gl-vertex-cpu -C Release --output-on-failure

The next GL fixture should verify actual indexed draws with nonzero
stream offsets, signed base vertex, normalized packed colors, two streams
and instance divisor greater than one. The existing instancing smoke test
does not validate this new planner.
