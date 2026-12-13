#pragma once

#include "../dxt_decode.h"

namespace d3d9_gl {

inline bool dxt_decode_selftest() {
    constexpr uint32_t bc1 = 0x31545844, bc2 = 0x33545844, bc3 = 0x35545844;
    const uint8_t four[] = {0x00, 0xf8, 0x1f, 0, 0xe4, 0xe4, 0xe4, 0xe4};
    const uint8_t three[] = {0x1f, 0, 0, 0xf8, 0xe4, 0xe4, 0xe4, 0xe4};
    const uint8_t expected_four[][4] = {{255, 0, 0, 255}, {0, 0, 255, 255},
                                       {170, 0, 85, 255}, {85, 0, 170, 255}};
    const uint8_t expected_three[][4] = {{0, 0, 255, 255}, {255, 0, 0, 255},
                                        {127, 0, 127, 255}, {0, 0, 0, 0}};
    uint8_t out[64]{};
    for (unsigned mode = 0; mode < 2; ++mode) {
        if (!decode_dxt_rgba(bc1, 4, 4, 8, mode ? three : four, 8, out, sizeof out))
            return false;
        const uint8_t (*expected)[4] = mode ? expected_three : expected_four;
        for (unsigned i = 0; i < 16; ++i)
            if (memcmp(out + i * 4, expected[i % 4], 4))
                return false;
    }

    uint8_t block[16]{};
    memcpy(block + 8, three, 8);
    for (unsigned i = 0; i < 8; ++i)
        block[i] = uint8_t(2 * i | ((2 * i + 1) << 4));
    if (!decode_dxt_rgba(bc2, 4, 4, 16, block, sizeof block, out, sizeof out))
        return false;
    for (unsigned i = 0; i < 16; ++i) {
        const uint8_t rgb[][3] = {{0, 0, 255}, {255, 0, 0}, {85, 0, 170}, {170, 0, 85}};
        if (memcmp(out + i * 4, rgb[i % 4], 3) || out[i * 4 + 3] != i * 17)
            return false;
    }

    const uint8_t expected_alpha[][8] = {{210, 0, 180, 150, 120, 90, 60, 30},
                                         {10, 110, 30, 50, 70, 90, 0, 255}};
    for (unsigned mode = 0; mode < 2; ++mode) {
        block[0] = expected_alpha[mode][0];
        block[1] = expected_alpha[mode][1];
        uint64_t bits = 0;
        for (unsigned i = 0; i < 16; ++i)
            bits |= uint64_t(i % 8) << (3 * i);
        for (unsigned i = 0; i < 6; ++i)
            block[2 + i] = uint8_t(bits >> (8 * i));
        if (!decode_dxt_rgba(bc3, 4, 4, 16, block, sizeof block, out, sizeof out))
            return false;
        for (unsigned i = 0; i < 16; ++i) {
            const uint8_t rgb[][3] = {{0, 0, 255}, {255, 0, 0}, {85, 0, 170}, {170, 0, 85}};
            if (memcmp(out + i * 4, rgb[i % 4], 3) ||
                out[i * 4 + 3] != expected_alpha[mode][i % 8])
                return false;
        }
    }

    // 5x7: four distinct solid blocks, padded source pitch, clipped edges,
    // no padding after the last block row. Output includes guard bytes.
    uint8_t pitched[40]{};
    const uint16_t endpoints[] = {0xf800, 0x07e0, 0x001f, 0xffff};
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t *p = pitched + i / 2 * 24 + i % 2 * 8;
        p[0] = uint8_t(endpoints[i]);
        p[1] = uint8_t(endpoints[i] >> 8);
    }
    memset(pitched + 16, 0x91, 8);
    uint8_t clipped[5 * 7 * 4 + 2];
    memset(clipped, 0xa5, sizeof clipped);
    DxtDecode plan;
    if (!describe_dxt_decode(bc1, 5, 7, 24, plan) ||
        plan.source_bytes != sizeof pitched || plan.rgba_bytes != sizeof clipped - 2 ||
        !decode_dxt_rgba(bc1, 5, 7, 24, pitched, sizeof pitched,
                         clipped + 1, sizeof clipped - 2))
        return false;
    const uint8_t solid[][4] = {{255, 0, 0, 255}, {0, 255, 0, 255},
                               {0, 0, 255, 255}, {255, 255, 255, 255}};
    for (unsigned y = 0; y < 7; ++y)
        for (unsigned x = 0; x < 5; ++x)
            if (memcmp(clipped + 1 + (y * 5 + x) * 4, solid[y / 4 * 2 + x / 4], 4))
                return false;
    if (clipped[0] != 0xa5 || clipped[sizeof clipped - 1] != 0xa5)
        return false;
    memset(clipped, 0xa5, sizeof clipped);
    if (decode_dxt_rgba(bc1, 5, 7, 24, pitched, sizeof pitched - 1,
                        clipped + 1, sizeof clipped - 2) ||
        decode_dxt_rgba(bc1, 5, 7, 24, pitched, sizeof pitched,
                        clipped + 1, sizeof clipped - 3) ||
        decode_dxt_rgba(bc1, 5, 7, 15, pitched, sizeof pitched,
                        clipped + 1, sizeof clipped - 2) ||
        describe_dxt_decode(21, 4, 4, 16, plan) ||
        describe_dxt_decode(bc1, 0, 4, 8, plan) ||
        describe_dxt_decode(bc3, 0x7fffffffu, 0x7fffffffu, SIZE_MAX, plan))
        return false;
    for (uint8_t v : clipped)
        if (v != 0xa5)
            return false;
    return true;
}

} // namespace d3d9_gl
