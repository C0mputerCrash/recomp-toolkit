#include "video_frame.h"
#include <algorithm>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#if defined(__aarch64__) && defined(__ARM_NEON)
namespace {

struct Rgb8 {
    uint8x8_t r, g, b;
};

// The scalar formula below: a negative sum saturates to zero either way.
Rgb8 convert_8(uint8x8_t luma, int16x8_t d, int16x8_t e) {
    const int16x8_t c = vreinterpretq_s16_u16(vsubl_u8(luma, vdup_n_u8(16)));
    const int32x4_t cl = vmull_n_s16(vget_low_s16(c), 298);
    const int32x4_t ch = vmull_n_s16(vget_high_s16(c), 298);
    const int32x4_t rl = vmlal_n_s16(cl, vget_low_s16(e), 409);
    const int32x4_t rh = vmlal_n_s16(ch, vget_high_s16(e), 409);
    const int32x4_t gl = vmlal_n_s16(vmlal_n_s16(cl, vget_low_s16(d), -100), vget_low_s16(e), -208);
    const int32x4_t gh =
        vmlal_n_s16(vmlal_n_s16(ch, vget_high_s16(d), -100), vget_high_s16(e), -208);
    const int32x4_t bl = vmlal_n_s16(cl, vget_low_s16(d), 516);
    const int32x4_t bh = vmlal_n_s16(ch, vget_high_s16(d), 516);
    return {vqmovun_s16(vcombine_s16(vrshrn_n_s32(rl, 8), vrshrn_n_s32(rh, 8))),
            vqmovun_s16(vcombine_s16(vrshrn_n_s32(gl, 8), vrshrn_n_s32(gh, 8))),
            vqmovun_s16(vcombine_s16(vrshrn_n_s32(bl, 8), vrshrn_n_s32(bh, 8)))};
}

// Converts whole groups of 16 pixels and returns how many pixels it did.
uint32_t convert_xrgb_420(uint8_t *dest, const uint8_t *y, const uint8_t *u, const uint8_t *v,
                          uint32_t width) {
    uint32_t x = 0;
    for (; x + 16 <= width; x += 16) {
        const uint8x16_t luma = vld1q_u8(y + x);
        const int16x8_t d = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(u + x / 2), vdup_n_u8(128)));
        const int16x8_t e = vreinterpretq_s16_u16(vsubl_u8(vld1_u8(v + x / 2), vdup_n_u8(128)));
        const Rgb8 low = convert_8(vget_low_u8(luma), vzip1q_s16(d, d), vzip1q_s16(e, e));
        const Rgb8 high = convert_8(vget_high_u8(luma), vzip2q_s16(d, d), vzip2q_s16(e, e));
        uint8x16x4_t pixels;
        pixels.val[0] = vcombine_u8(low.b, high.b);
        pixels.val[1] = vcombine_u8(low.g, high.g);
        pixels.val[2] = vcombine_u8(low.r, high.r);
        pixels.val[3] = vdupq_n_u8(0);
        vst4q_u8(dest + (size_t)x * 4, pixels);
    }
    return x;
}

} // namespace
#endif

// BT.601 studio range: Y=16 is black, Y=235 is white, and chroma is
// centred on 128. Store guest little-endian pixels without alignment casts.
void video_frame_convert_row(uint8_t *dest, const uint8_t *y, const uint8_t *u, const uint8_t *v,
                             uint32_t width, VideoSurfaceType type, unsigned chroma_shift) {
    uint32_t x = 0;
#if defined(__aarch64__) && defined(__ARM_NEON)
    if (type == VIDEO_XRGB8888 && chroma_shift == 1) {
        x = convert_xrgb_420(dest, y, u, v, width);
        dest += (size_t)x * 4;
    }
#endif
    for (; x < width; ++x) {
        int c = (int)y[x] - 16, d = (int)u[x >> chroma_shift] - 128,
            e = (int)v[x >> chroma_shift] - 128;
        auto clip = [](int value) { return (uint32_t)std::clamp(value / 256, 0, 255); };
        uint32_t r = clip(298 * c + 409 * e + 128);
        uint32_t g = clip(298 * c - 100 * d - 208 * e + 128);
        uint32_t b = clip(298 * c + 516 * d + 128);
        if (type == VIDEO_XRGB8888) {
            *dest++ = (uint8_t)b;
            *dest++ = (uint8_t)g;
            *dest++ = (uint8_t)r;
            *dest++ = 0;
        } else if (type == VIDEO_BGR24) {
            *dest++ = (uint8_t)b;
            *dest++ = (uint8_t)g;
            *dest++ = (uint8_t)r;
        } else {
            uint32_t pixel = type == VIDEO_RGB565 ? ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
                                                  : ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
            *dest++ = (uint8_t)pixel;
            *dest++ = (uint8_t)(pixel >> 8);
        }
    }
}
