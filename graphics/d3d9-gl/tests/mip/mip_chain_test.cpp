#include "../../mip_chain.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstdio>

using namespace d3d9_gl;

int main() {
    const uint32_t formats[] = {21, 22, 0x31545844, 0x33545844, 0x35545844};
    unsigned cases = 0;
    for (uint32_t format : formats)
        for (uint32_t w = 1; w <= 33; ++w)
            for (uint32_t h = 1; h <= 33; ++h)
                for (size_t padding : {size_t(0), size_t(7)}) {
                    const bool bc = format > 22;
                    const size_t unit = !bc ? 4 : format == 0x31545844 ? 8 : 16;
                    MipSource sources[32]{};
                    std::vector<uint8_t> source, expected;
                    uint32_t x = w, y = h;
                    const size_t levels = full_mip_count(w, h);
                    size_t rgba = 0;
                    for (size_t i = 0; i < levels; ++i) {
                        const size_t row = (bc ? (x + 3) / 4 : x) * unit;
                        const size_t rows = bc ? (y + 3) / 4 : y;
                        source.resize(source.size() + padding, 0xe7);
                        sources[i] = {source.size(), row + padding};
                        for (size_t r = 0; r < rows; ++r) {
                            for (size_t b = 0; b < row; ++b) {
                                uint8_t v = uint8_t(i * 19 + r * 7 + b);
                                source.push_back(v);
                                expected.push_back(v);
                            }
                            if (r + 1 < rows)
                                source.resize(source.size() + padding, 0xf3);
                        }
                        rgba += size_t(x) * y * 4;
                        x = x > 1 ? x / 2 : 1;
                        y = y > 1 ? y / 2 : 1;
                    }
                    std::vector<uint8_t> out(expected.size() + 2, 0x92);
                    MipChain p;
                    assert(pack_mip_chain(format, w, h, sources, levels, source.data(),
                                          source.size(), out.data() + 1, expected.size(), p));
                    assert(p.count == levels && p.packed_bytes == expected.size() &&
                           p.rgba8_bytes == rgba && p.levels[levels - 1].width == 1 &&
                           p.levels[levels - 1].height == 1);
                    assert(!memcmp(out.data() + 1, expected.data(), expected.size()));
                    assert(out.front() == 0x92 && out.back() == 0x92);
                    std::fill(out.begin(), out.end(), 0x92);
                    assert(!pack_mip_chain(format, w, h, sources, levels, source.data(),
                                           source.size() - 1, out.data() + 1, expected.size(), p));
                    assert(!pack_mip_chain(format, w, h, sources, levels, source.data(),
                                           source.size(), out.data() + 1, expected.size() - 1, p));
                    for (uint8_t v : out)
                        assert(v == 0x92);
                    assert(p.count == levels && p.packed_bytes == expected.size());
                    if (levels > 1) {
                        MipChain partial;
                        assert(plan_mip_chain(format, w, h, sources, levels - 1, source.size(),
                                              expected.size(), partial));
                        assert(partial.packed_bytes == p.levels[levels - 1].packed_offset);
                        sources[1].offset = sources[0].offset;
                        assert(!plan_mip_chain(format, w, h, sources, levels, source.size(),
                                               expected.size(), p));
                    }
                    ++cases;
                }
    MipSource one{0, 4};
    MipChain p;
    assert(!plan_mip_chain(21, 0, 1, &one, 1, 4, 4, p));
    assert(!plan_mip_chain(21, 1, 1, &one, 2, 4, 4, p));
    assert(!plan_mip_chain(99, 1, 1, &one, 1, 4, 4, p));
    one.offset = SIZE_MAX;
    assert(!plan_mip_chain(21, 1, 1, &one, 1, SIZE_MAX, SIZE_MAX, p));
    one = {0, SIZE_MAX};
    assert(!plan_mip_chain(21, 1, 2, &one, 1, SIZE_MAX, SIZE_MAX, p));
    assert(full_mip_count(UINT32_MAX, 1) == 32);
    const MipSource volume_sources[] = {{0, 12}, {40, 4}};
    VolumeMipChain volume;
    assert(full_mip_count(2, 2, 2) == 2);
    assert(plan_volume_mip_chain(21, 2, 2, 2, volume_sources, 2, 44, 36, volume));
    assert(volume.count == 2 && volume.packed_bytes == 36 && volume.rgba8_bytes == 36);
    assert(volume.levels[0].depth == 2 && volume.levels[0].source_slice_bytes == 20 &&
           volume.levels[0].tight_slice_bytes == 16 && volume.levels[0].packed_offset == 0);
    assert(volume.levels[1].width == 1 && volume.levels[1].height == 1 &&
           volume.levels[1].depth == 1 && volume.levels[1].source_offset == 40 &&
           volume.levels[1].packed_offset == 32);
    assert(!plan_volume_mip_chain(21, 2, 2, 0, volume_sources, 2, 44, 36, volume));
    assert(!plan_volume_mip_chain(21, 2, 2, 2, volume_sources, 2, 43, 36, volume));
    assert(!plan_volume_mip_chain(21, 2, 2, 2, volume_sources, 2, 44, 35, volume));
    const MipSource overflow_volume[] = {{0, SIZE_MAX}};
    assert(!plan_volume_mip_chain(21, 2, 2, 2, overflow_volume, 1, SIZE_MAX, SIZE_MAX, volume));
    std::printf("%u mip chains, exact bytes, truncation, budgets and canaries PASS\n", cases);
}
