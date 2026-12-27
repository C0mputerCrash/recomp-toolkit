#include "../graphics/d3d9-deko/renderer.h"
#include "../graphics/d3d9-deko/image_page_arena.h"
#include "../graphics/d3d9-deko/raster_bindings.h"
#include "../graphics/d3d9-deko/shader_program.h"
#include "../graphics/d3d9-deko/texture_sampling_cache.h"
#include "../graphics/d3d9-deko/upload_visibility.h"
#include "../graphics/d3d9-gl/live_raster.h"
#include "../graphics/d3d9-gl/texture_upload.h"
#include "../graphics/d3d9-gl/uniform_buffers.h"
#include "constant_data_hash.h"
#include "arena_constant_cache.h"
#include "shader_constant_inputs.h"
#include "shader_variant_cache.h"
#include "id_cached_map.h"
#include "window_upload_cache.h"
#include "switch_memory.h"
#include "os.h"
#include "embedded.h"
#include "../runtime/win32.h"
#ifdef RECOMP_D3D9_DEKO3D_JIT
#include "../graphics/d3d9-deko/shader_2d.h"
#include "../graphics/d3d9-deko/shader_cache.h"
#include "../graphics/d3d9-deko/shader_jit.h"
#include "../graphics/d3d9-deko/shader_merged.h"
#endif

#include <deko3d.h>
#include <switch.h>

#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <limits>
#include <map>
#include <set>
#include <malloc.h>
#include <cstdlib>
#include <tuple>
#include <utility>
#include <vector>

extern "C" bool switch_deko_cursor_position(int *x, int *y);

namespace d3d9_deko {
namespace {
constexpr std::uint32_t data_size = 64 * 1024 * 1024;
constexpr std::uint32_t command_size = 8 * 1024 * 1024;
constexpr std::uint32_t descriptor_count = 16384;
constexpr std::uint32_t max_batch_draws = 8192;
constexpr std::size_t resident_buffer_limit = 96 * 1024 * 1024;
constexpr std::size_t resident_buffer_min = 256 * 1024;
constexpr std::size_t resident_pooled_min = 4 * 1024;
constexpr std::size_t resident_page_size = 1024 * 1024;
constexpr std::uint32_t resident_slice_alignment = 256;
constexpr std::uint32_t dynamic_buffer_usage = 0x200;
// Idle images are dropped below the low mark, until the high mark is reached.
constexpr std::size_t host_heap_low = 160 * 1024 * 1024;
constexpr std::size_t host_heap_high = 256 * 1024 * 1024;

struct BufferWindow {
    std::size_t offset = 0, size = 0;
};

bool vertex_buffer_window(std::size_t bytes, std::uint32_t offset, std::uint32_t stride,
                          std::uint32_t first, std::uint32_t last, BufferWindow &out) {
    if (!stride || first > last || offset > bytes || first > (bytes - offset) / stride)
        return false;
    const auto start = std::size_t(offset) + std::size_t(first) * stride;
    const auto remaining = bytes - start;
    const auto count = std::uint64_t(last) - first + 1;
    const auto size = count > remaining / stride ? remaining : std::size_t(count) * stride;
    if (!size)
        return false;
    out = {start, size};
    return true;
}

#ifdef RECOMP_D3D9_DEKO3D_JIT
constexpr std::size_t jit_code_limit = 32 * 1024 * 1024;
constexpr std::size_t jit_shader_limit = 1024;
#endif
// Fixed vertex constants end with eight 4-row texture transforms. Fixed pixel
// constants end with eight pairs of bump-mapping vectors.
constexpr unsigned fixed_vertex_float_count = 80 + 8 * 4;
constexpr unsigned fixed_pixel_float_count = 8 + 8 * 2;

std::uint32_t aligned(std::uint32_t n, std::uint32_t alignment) {
    return (n + alignment - 1) & ~(alignment - 1);
}

DkMemBlock block(DkDevice device, std::uint32_t size, std::uint32_t flags) {
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device, aligned(size, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = flags;
    return dkMemBlockCreate(&maker);
}

// Supply image backing storage explicitly so allocation failure can be handled
// before dkMemBlockCreate (which raises a fatal error on allocation failure).
DkMemBlock image_block(DkDevice device, std::uint32_t size, std::uint32_t flags, void *&storage) {
    const auto allocation = aligned(size, DK_MEMBLOCK_ALIGNMENT);
    storage = memalign(DK_MEMBLOCK_ALIGNMENT, allocation);
    if (!storage && switch_memory_release_reserve())
        storage = memalign(DK_MEMBLOCK_ALIGNMENT, allocation);
    if (!storage)
        return nullptr;
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device, allocation);
    maker.flags = flags;
    maker.storage = storage;
    auto memory = dkMemBlockCreate(&maker);
    if (!memory) {
        std::free(storage);
        storage = nullptr;
    }
    return memory;
}

void deko_debug(void *, const char *context, DkResult result, const char *message) {
    std::fprintf(stderr, "[deko3d-validation] %s result=%u: %s\n", context ? context : "unknown",
                 unsigned(result), message ? message : "no message");
    std::fflush(stderr);
}

bool depth_format(std::uint32_t format) {
    return format == 71 || format == 75 || format == 77 || format == 80;
}

float depth_bias_scale(DkImageFormat format) {
    switch (format) {
    case DkImageFormat_Z24S8:
    case DkImageFormat_Z24X8:
        return 16777215.f;
    case DkImageFormat_Z16:
        return 65535.f;
    case DkImageFormat_ZF32:
        return 8388608.f;
    default:
        return 0.f;
    }
}

bool image_format(std::uint32_t format, DkImageFormat &out) {
    switch (format) {
    case 21:
    case 22:
        out = DkImageFormat_BGRA8_Unorm;
        return true;
    case 23:
        out = DkImageFormat_BGR565_Unorm;
        return true;
    case 20:
    case 24:
    case 25:
    case 26:
    case 30:
        out = DkImageFormat_RGBA8_Unorm;
        return true;
    case 34:
        out = DkImageFormat_RG16_Unorm;
        return true;
    case 35:
        out = DkImageFormat_RGB10A2_Unorm;
        return true;
    case 36:
        out = DkImageFormat_RGBA16_Unorm;
        return true;
    case 81:
        out = DkImageFormat_R16_Unorm;
        return true;
    case 28:
        out = DkImageFormat_R8_Unorm;
        return true;
    case 32:
    case 33:
        out = DkImageFormat_RGBA8_Unorm;
        return true;
    case 50:
        out = DkImageFormat_R8_Unorm;
        return true;
    case 51:
        out = DkImageFormat_RG8_Unorm;
        return true;
    case 60:
        out = DkImageFormat_RG8_Snorm;
        return true;
    case 61:
    case 62:
        out = DkImageFormat_RGBA16_Float;
        return true;
    case 63:
        out = DkImageFormat_RGBA8_Snorm;
        return true;
    case 0x31545844:
        out = DkImageFormat_RGBA_BC1;
        return true;
    case 0x33545844:
        out = DkImageFormat_RGBA_BC2;
        return true;
    case 0x35545844:
        out = DkImageFormat_RGBA_BC3;
        return true;
    case 111:
        out = DkImageFormat_R16_Float;
        return true;
    case 112:
        out = DkImageFormat_RG16_Float;
        return true;
    case 113:
        out = DkImageFormat_RGBA16_Float;
        return true;
    case 114:
        out = DkImageFormat_R32_Float;
        return true;
    case 115:
        out = DkImageFormat_RG32_Float;
        return true;
    case 116:
        out = DkImageFormat_RGBA32_Float;
        return true;
    case 71:
        out = DkImageFormat_ZF32;
        return true;
    case 75:
        out = DkImageFormat_Z24S8;
        return true;
    case 77:
        out = DkImageFormat_Z24X8;
        return true;
    case 80:
        out = DkImageFormat_Z16;
        return true;
    default:
        return false;
    }
}

bool packed_color_upload(std::uint32_t format) {
    return format == 20 || format == 24 || format == 25 || format == 26 || format == 30 ||
           format == 35;
}

bool describe_deko_upload(std::uint32_t format, std::uint32_t width, std::uint32_t height,
                          std::size_t pitch, d3d9_gl::TextureUpload &plan) {
    if (packed_color_upload(format)) {
        const std::size_t unit = format == 20 ? 3 : format == 35 ? 4 : 2;
        constexpr auto max = std::numeric_limits<std::size_t>::max();
        if (!width || !height || width > max / unit || width > max / 4)
            return false;
        const auto row = std::size_t(width) * unit;
        if (pitch < row || height - 1 > (max - row) / pitch)
            return false;
        plan = {};
        plan.rows = height;
        plan.row_bytes = std::size_t(width) * 4;
        plan.source_bytes = (height - 1) * pitch + row;
        return true;
    }
    const auto source_format = format == 61   ? 51u
                               : format == 62 ? 32u
                               : format == 34 ? 21u
                               : format == 36 ? 113u
                               : format == 81 ? 23u
                                              : format;
    return d3d9_gl::describe_texture(source_format, width, height, pitch, plan);
}

void unpack_color_row(std::uint32_t format, const std::uint8_t *src, std::uint8_t *dst,
                      std::uint32_t width) {
    auto expand5 = [](unsigned v) { return std::uint8_t((v << 3) | (v >> 2)); };
    auto expand4 = [](unsigned v) { return std::uint8_t((v << 4) | v); };
    for (std::uint32_t x = 0; x < width; ++x) {
        if (format == 35) {
            std::uint32_t value;
            std::memcpy(&value, src + std::size_t(x) * 4, sizeof(value));
            value = (value & 0xc00ffc00u) | ((value & 0x3ffu) << 20) | ((value >> 20) & 0x3ffu);
            std::memcpy(dst + std::size_t(x) * 4, &value, sizeof(value));
        } else if (format == 20) {
            const auto *p = src + std::size_t(x) * 3;
            auto *out = dst + std::size_t(x) * 4;
            out[0] = p[2];
            out[1] = p[1];
            out[2] = p[0];
            out[3] = 255;
        } else {
            const auto *p = src + std::size_t(x) * 2;
            const unsigned v = unsigned(p[0]) | (unsigned(p[1]) << 8);
            auto *out = dst + std::size_t(x) * 4;
            if (format == 24 || format == 25) {
                out[0] = expand5((v >> 10) & 31);
                out[1] = expand5((v >> 5) & 31);
                out[2] = expand5(v & 31);
                out[3] = format == 24 || (v & 0x8000) ? 255 : 0;
            } else {
                out[0] = expand4((v >> 8) & 15);
                out[1] = expand4((v >> 4) & 15);
                out[2] = expand4(v & 15);
                out[3] = format == 30 ? 255 : expand4(v >> 12);
            }
        }
    }
}

// The inputs are finite normalized components in [-1, 1], either zero or
// normal in binary16. Round ties to even when expanding legacy bump formats.
std::uint16_t normalized_half(int value, int maximum) {
    const float f = std::max(-1.f, float(value) / float(maximum));
    if (f == 0.f)
        return 0;
    std::uint32_t bits;
    std::memcpy(&bits, &f, sizeof(bits));
    const auto sign = (bits >> 16) & 0x8000u;
    const auto magnitude = bits & 0x7fffffffu;
    const auto rounded = magnitude + 0xfffu + ((magnitude >> 13) & 1u);
    return std::uint16_t(sign | ((rounded - 0x38000000u) >> 13));
}

void expand_bump_row(std::uint32_t format, const std::uint8_t *src, std::uint8_t *dst,
                     std::uint32_t width) {
    for (std::uint32_t x = 0; x < width; ++x) {
        int u, v, luminance, maximum, lum_max;
        if (format == 61) {
            const unsigned packed = unsigned(src[x * 2]) | (unsigned(src[x * 2 + 1]) << 8);
            u = int(packed & 31u);
            v = int((packed >> 5) & 31u);
            u = u >= 16 ? u - 32 : u;
            v = v >= 16 ? v - 32 : v;
            luminance = int(packed >> 10);
            maximum = 15;
            lum_max = 63;
        } else {
            u = int(src[x * 4]);
            v = int(src[x * 4 + 1]);
            u = u >= 128 ? u - 256 : u;
            v = v >= 128 ? v - 256 : v;
            luminance = src[x * 4 + 2];
            maximum = 127;
            lum_max = 255;
        }
        const std::uint16_t pixel[] = {normalized_half(u, maximum), normalized_half(v, maximum),
                                       normalized_half(luminance, lum_max), 0x3c00};
        std::memcpy(dst + std::size_t(x) * sizeof(pixel), pixel, sizeof(pixel));
    }
}

struct alignas(16) Constants {
    std::array<float, 512 * 4> floats{};
    std::array<std::int32_t, 16 * 4> ints{};
    std::array<std::uint32_t, 4 * 4> bools{};
    std::array<float, 8 * 4> params{};
    std::array<std::uint32_t, 4 * 4> handles{};
    std::array<std::uint32_t, 4 * 4> flags{};
    std::array<float, 4 * 4> bias{};
};
static_assert(sizeof(Constants) == 8832);

using Matrix = std::array<float, 16>;

struct alignas(16) BlendMatrix {
    Matrix camera{}, clip{};
    std::array<float, 12> normal{};
};
static_assert(sizeof(BlendMatrix) == 11 * 16);

bool normal_matrix(const Matrix &m, float *out, bool required) {
    const float a[] = {m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]};
    const float c[] = {
        a[4] * a[8] - a[5] * a[7], a[5] * a[6] - a[3] * a[8], a[3] * a[7] - a[4] * a[6],
        a[2] * a[7] - a[1] * a[8], a[0] * a[8] - a[2] * a[6], a[1] * a[6] - a[0] * a[7],
        a[1] * a[5] - a[2] * a[4], a[2] * a[3] - a[0] * a[5], a[0] * a[4] - a[1] * a[3]};
    const float det = a[0] * c[0] + a[1] * c[1] + a[2] * c[2];
    std::fill_n(out, 12, 0.f);
    if (!std::isfinite(det) || std::abs(det) < 1e-20f)
        return !required;
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned col = 0; col < 3; ++col)
            out[r * 4 + col] = c[r * 3 + col] / det;
    return true;
}

Matrix multiply(const Matrix &a, const Matrix &b) {
    Matrix out{};
    for (unsigned r = 0; r < 4; ++r)
        for (unsigned c = 0; c < 4; ++c)
            for (unsigned k = 0; k < 4; ++k)
                out[r * 4 + c] += a[r * 4 + k] * b[k * 4 + c];
    return out;
}

void transform_vector(const Matrix &m, const float *v, float w, float *out) {
    for (unsigned c = 0; c < 3; ++c)
        out[c] = v[0] * m[c] + v[1] * m[4 + c] + v[2] * m[8 + c] + w * m[12 + c];
}

bool fixed_vertex_constants(const d3d9_gl::NativeDeviceState &device,
                            const d3d9_gl::NativeDeviceSnapshot &s, bool transformed, bool normal,
                            bool color0, bool color1, const std::array<unsigned, 8> &tex_dimensions,
                            Constants &out, std::string &error) {
    Matrix world{}, view{}, projection{};
    if (!device.get_transform(256, world) || !device.get_transform(2, view) ||
        !device.get_transform(3, projection)) {
        error = "missing fixed-function transform";
        return false;
    }
    const Matrix world_view = multiply(world, view);
    const Matrix wvp = multiply(world_view, projection);
    std::copy(world_view.begin(), world_view.end(), out.floats.begin());
    std::copy(wvp.begin(), wvp.end(), out.floats.begin() + 16);
    if (!normal_matrix(world_view, out.floats.data() + 8 * 4,
                       !transformed && normal &&
                           (!s.render_states[151] || s.render_states[151] == 255))) {
        error = "singular fixed-function normal transform";
        return false;
    }
    std::copy_n(s.material.begin(), 16, out.floats.begin() + 11 * 4);
    out.floats[16 * 4] = s.material[16];
    const unsigned ambient = s.render_states[139];
    constexpr unsigned shifts[] = {16, 8, 0, 24};
    for (unsigned c = 0; c < 4; ++c)
        out.floats[15 * 4 + c] = float((ambient >> shifts[c]) & 255u) / 255.f;
    out.ints[0] = s.render_states[137] != 0;
    out.ints[1] = s.render_states[143] != 0;
    out.ints[2] = s.render_states[29] != 0;
    out.ints[3] = s.render_states[142] != 0;
    out.ints[4] = s.render_states[145];
    out.ints[5] = s.render_states[147];
    out.ints[6] = s.render_states[146];
    out.ints[7] = s.render_states[148];
    out.ints[8] = s.render_states[141] != 0;
    out.ints[9] = normal;
    out.ints[10] = color0;
    out.ints[11] = color1;
    unsigned count = 0;
    for (const auto &enabled : s.light_enabled) {
        if (!enabled.second)
            continue;
        const auto light = s.lights.find(enabled.first);
        if (light == s.lights.end() || count >= 8) {
            if (!transformed && out.ints[0]) {
                error = "missing light or more than eight fixed-function lights";
                return false;
            }
            continue;
        }
        const auto &v = light->second.values;
        float *dst = out.floats.data() + (17 + 7 * count++) * 4;
        transform_vector(view, v.data() + 12, 1, dst);
        dst[3] = float(light->second.type);
        transform_vector(view, v.data() + 15, 0, dst + 4);
        dst[7] = v[18];
        std::copy_n(v.begin(), 4, dst + 8);
        std::copy_n(v.begin() + 4, 4, dst + 12);
        std::copy_n(v.begin() + 8, 4, dst + 16);
        dst[20] = v[20];
        dst[21] = v[21];
        dst[22] = v[22];
        dst[23] = v[19];
        dst[24] = std::cos(v[23] * .5f);
        dst[25] = std::cos(v[24] * .5f);
    }
    out.params[23] = float(count);
    out.params[16] = s.render_states[48] ? 1.f : 0.f;
    for (unsigned c = 0; c < 3; ++c)
        std::memcpy(&out.params[12 + c + 1], &s.render_states[36 + c], sizeof(float));
    out.params[12] = float(s.render_states[140]);
    std::memcpy(&out.params[15], &s.render_states[38], sizeof(float));
    out.params[11] = s.render_states[28] ? 1.f : 0.f;
    for (unsigned stage = 0; stage < 8; ++stage) {
        const unsigned coord = s.texture_stage_states[stage][11];
        const unsigned flags = s.texture_stage_states[stage][24];
        const unsigned source = coord & 0xffffu, generation = coord >> 16;
        if ((!generation && source >= 8) || generation > 4 || (flags & ~0x107u) ||
            (flags & 7u) > 4 || ((flags & 0x100u) && (flags & 7u) < 2)) {
            error = "unsupported fixed-function texture coordinates";
            return false;
        }
        out.ints[12 + stage * 4] = std::int32_t(source < 8 ? source : 0);
        out.ints[13 + stage * 4] = std::int32_t(generation);
        out.ints[14 + stage * 4] = std::int32_t(flags);
        out.ints[15 + stage * 4] = std::int32_t(tex_dimensions[source < 8 ? source : 0]);
        Matrix texture{};
        if (!device.get_transform(16 + stage, texture)) {
            error = "missing fixed-function texture transform";
            return false;
        }
        std::copy(texture.begin(), texture.end(), out.floats.begin() + (80 + stage * 4) * 4);
    }
    return true;
}

constexpr std::uint32_t image_page_size = 8u * 1024u * 1024u;
struct ImagePage {
    DkMemBlock memory{};
    void *storage = nullptr;
    ImagePageArena arena;
    explicit ImagePage(std::uint32_t capacity) : arena(capacity) {}
    ~ImagePage() {
        if (memory)
            dkMemBlockDestroy(memory);
        std::free(storage);
    }
};

struct Image {
    DkMemBlock memory{};
    void *storage = nullptr;
    std::shared_ptr<ImagePage> page;
    std::uint32_t page_offset = 0;
    DkImage image{};
    DkImageView view{};
    DkImageFormat format = DkImageFormat_None;
    DkImageType type = DkImageType_2D;
    std::size_t allocation_size = 0;
    std::uint64_t generation = 0;
    struct Upload {
        std::weak_ptr<const std::vector<std::uint8_t>> bytes;
        d3d9_gl::NativeSubresourceDescriptor shape;
    };
    std::vector<Upload> uploaded;
    std::uint32_t source_format = 0;
    std::array<std::uint32_t, 2> descriptor{};
    bool rendered = false;
    // The CPU shadow can restore the contents, so the image may be dropped.
    bool restorable = false;
    std::uint64_t last_used_ns = 0;
    ~Image() {
        if (page && allocation_size)
            page->arena.release(page_offset, std::uint32_t(allocation_size));
        if (memory && !page)
            dkMemBlockDestroy(memory);
        std::free(storage);
    }
};

DkCompareOp compare_op(std::uint32_t gl) {
    return static_cast<DkCompareOp>(gl - 0x0200u + 1u);
}
DkStencilOp stencil_op(std::uint32_t gl) {
    switch (gl) {
    case 0x1e00:
        return DkStencilOp_Keep;
    case 0:
        return DkStencilOp_Zero;
    case 0x1e01:
        return DkStencilOp_Replace;
    case 0x1e02:
        return DkStencilOp_Incr;
    case 0x1e03:
        return DkStencilOp_Decr;
    case 0x150a:
        return DkStencilOp_Invert;
    case 0x8507:
        return DkStencilOp_IncrWrap;
    case 0x8508:
        return DkStencilOp_DecrWrap;
    default:
        return DkStencilOp_Keep;
    }
}
DkBlendFactor blend_factor(std::uint32_t gl) {
    switch (gl) {
    case 0:
        return DkBlendFactor_Zero;
    case 1:
        return DkBlendFactor_One;
    case 0x0300:
        return DkBlendFactor_SrcColor;
    case 0x0301:
        return DkBlendFactor_InvSrcColor;
    case 0x0302:
        return DkBlendFactor_SrcAlpha;
    case 0x0303:
        return DkBlendFactor_InvSrcAlpha;
    case 0x0304:
        return DkBlendFactor_DstAlpha;
    case 0x0305:
        return DkBlendFactor_InvDstAlpha;
    case 0x0306:
        return DkBlendFactor_DstColor;
    case 0x0307:
        return DkBlendFactor_InvDstColor;
    case 0x0308:
        return DkBlendFactor_SrcAlphaSaturate;
    case 0x8001:
        return DkBlendFactor_ConstColor;
    case 0x8002:
        return DkBlendFactor_InvConstColor;
    case 0x8003:
        return DkBlendFactor_ConstAlpha;
    case 0x8004:
        return DkBlendFactor_InvConstAlpha;
    default:
        return DkBlendFactor_One;
    }
}
DkBlendOp blend_op(std::uint32_t gl) {
    switch (gl) {
    case 0x800a:
        return DkBlendOp_Sub;
    case 0x800b:
        return DkBlendOp_RevSub;
    case 0x8007:
        return DkBlendOp_Min;
    case 0x8008:
        return DkBlendOp_Max;
    default:
        return DkBlendOp_Add;
    }
}

bool vertex_format(const d3d9_gl::AttributeFormat &f, DkVtxAttribSize &size, DkVtxAttribType &type,
                   bool &bgra) {
    unsigned n = unsigned(f.components);
    bgra = n == 0x80e1;
    if (bgra)
        n = 4;
    if (n < 1 || n > 4)
        return false;
    const DkVtxAttribSize s32[] = {DkVtxAttribSize_1x32, DkVtxAttribSize_2x32, DkVtxAttribSize_3x32,
                                   DkVtxAttribSize_4x32};
    const DkVtxAttribSize s16[] = {DkVtxAttribSize_1x16, DkVtxAttribSize_2x16, DkVtxAttribSize_3x16,
                                   DkVtxAttribSize_4x16};
    const DkVtxAttribSize s8[] = {DkVtxAttribSize_1x8, DkVtxAttribSize_2x8, DkVtxAttribSize_3x8,
                                  DkVtxAttribSize_4x8};
    switch (f.gl_type) {
    case 0x1406:
        size = s32[n - 1];
        type = DkVtxAttribType_Float;
        break;
    case 0x140b:
        size = s16[n - 1];
        type = DkVtxAttribType_Float;
        break;
    case 0x1401:
        size = s8[n - 1];
        type = f.normalized ? DkVtxAttribType_Unorm : DkVtxAttribType_Uscaled;
        break;
    case 0x1402:
        size = s16[n - 1];
        type = f.normalized ? DkVtxAttribType_Snorm : DkVtxAttribType_Sscaled;
        break;
    case 0x1403:
        size = s16[n - 1];
        type = f.normalized ? DkVtxAttribType_Unorm : DkVtxAttribType_Uscaled;
        break;
    case 0x8368:
        size = DkVtxAttribSize_10_10_10_2;
        type = f.normalized ? DkVtxAttribType_Unorm : DkVtxAttribType_Uscaled;
        break;
    case 0x8d9f:
        size = DkVtxAttribSize_10_10_10_2;
        type = f.normalized ? DkVtxAttribType_Snorm : DkVtxAttribType_Sscaled;
        break;
    default:
        return false;
    }
    return true;
}

struct DeclarationElements {
    const std::vector<d3d9_gl::NativeVertexElement> *source = nullptr;
    std::size_t size() const {
        return source ? source->size() : 0;
    }
    d3d9_gl::NativeD3d9VertexElement operator[](std::size_t index) const {
        const auto &e = (*source)[index];
        return {std::uint16_t(e.stream), std::uint16_t(e.offset), std::uint8_t(e.type),
                std::uint8_t(e.method),  std::uint8_t(e.usage),   std::uint8_t(e.usage_index)};
    }
};

struct DeclarationView {
    d3d9_gl::NativeStatus status{};
    DeclarationElements elements{};
};

class DrawDeviceView : public d3d9_gl::NativeDrawDeviceView {
  public:
    explicit DrawDeviceView(const d3d9_gl::NativeDeviceState &state)
        : NativeDrawDeviceView(state), state_(state) {}

    DeclarationView declaration_elements(std::uint32_t handle) const {
        const auto &declarations = state_.declarations();
        const auto it = declarations.find(handle);
        if (it == declarations.end())
            return {};
        return {{d3d9_gl::NativeStatusCode::Ok}, {&it->second}};
    }

  private:
    const d3d9_gl::NativeDeviceState &state_;
};

} // namespace

struct Renderer::Impl {
#ifdef RECOMP_D3D9_DEKO3D_JIT
    struct JitGpu {
        DkMemBlock memory{};
        DkShader shader{};
        std::size_t allocation_size = 0;
        std::uint64_t last_used = 0, polled_frame = 0;
        bool failed = false, pending = false, reported = false;
        ~JitGpu() {
            if (memory)
                dkMemBlockDestroy(memory);
        }
    };
    std::unique_ptr<ShaderJit> jit;
    std::map<std::tuple<const ShaderProgram *, bool, bool, std::uint32_t>, std::unique_ptr<JitGpu>>
        jit_gpu;
    struct LastJit {
        const ShaderProgram *program = nullptr;
        JitGpu *gpu = nullptr;
        std::uint32_t state = 0;
    };
    std::array<LastJit, 7> last_jit{};
    struct MergedProgram {
        std::vector<std::uint16_t> registers;
        // Registers that the shader itself defines, by their place in the array.
        std::vector<std::pair<std::size_t, std::array<float, 4>>> defined;
    };
    std::vector<std::uint16_t> merge_constants;
    std::map<const ShaderProgram *, MergedProgram> merged_programs;
    std::pair<const ShaderProgram *, const MergedProgram *> last_merged{};
    bool state_shaders = true;
    unsigned state_misses_logged = 0;
    struct PixelVariant {
        JitGpu *gpu = nullptr;
        bool texture_2d = false, simple = false, state = false;
    };
    using PixelVariantCache = ShaderVariantCache<PixelVariant>;
    PixelVariantCache pixel_variants{};
    std::array<std::vector<std::unique_ptr<JitGpu>>, 2> retired_jit;
    std::array<std::size_t, 2> retired_jit_bytes{};
    std::size_t jit_bytes = 0, jit_count = 0;
    std::uint64_t jit_clock = 0, jit_frame = 0;
#endif
    DkDevice device{};
    DkQueue queue{};
    DkCmdBuf commands{};
    DkMemBlock command_memory{}, data{}, code{}, descriptors{}, samplers{};
    DkGpuAddr data_gpu_base = 0;
    std::uint8_t *data_cpu_base = nullptr;
    bool cached_uploads = true;
    UploadVisibility upload_visibility{};
    std::uint64_t metric_clean_bytes = 0;
    DkMemBlock timing_memory{};
    DkFence timing_fence{};
    bool timing_recording = false, timing_waiting = false, timing_failed = false;
    std::uint64_t timing_ns = 0;
    // One report per target change of the sampled frame: value and timestamp.
    static constexpr unsigned timing_pass_limit = 62;
    struct TimingPass {
        std::uint32_t width = 0, height = 0, format = 0, colors = 0, first_draw = 0;
    };
    std::array<TimingPass, timing_pass_limit> timing_passes{};
    std::array<std::uint64_t, timing_pass_limit> timing_pass_ns{}, timing_pass_fragments{};
    unsigned timing_pass_count = 0;
    std::uint32_t timing_draws = 0;
    std::array<DkMemBlock, 2> command_blocks{}, data_blocks{};
    std::array<std::vector<DkMemBlock>, 2> command_overflow;
    std::array<DkFence, 2> fences{};
    std::array<bool, 2> fenced{};
    std::array<std::uint32_t, 2> slot_draws{}, slot_bytes{}, slot_submissions{};
    struct BisectOp {
        const char *kind = "none";
        std::uint64_t frame = 0;
        std::uint32_t frame_draw = 0;
        std::uint32_t batch_slot = 0;
        std::uint32_t batch_draws = 0;
        std::uint32_t batch_bytes = 0;
        std::uint32_t batch_subs = 0;
        std::uint64_t vs_hash = 0;
        std::uint64_t ps_hash = 0;
        std::uint32_t vs_mode = 0, ps_mode = 0;
        std::uint32_t vs_insts = 0, ps_insts = 0;
        std::uint32_t prim = 0, count = 0, instances = 0;
        std::int32_t base_vertex = 0;
        std::uint32_t first_vertex = 0;
        std::uint32_t indexed = 0, idx_bits = 0, streams = 0, blend_mats = 0;
        std::uint32_t rt0_res = 0, rt0_w = 0, rt0_h = 0, rt0_fmt = 0, mrt_mask = 0;
        std::uint32_t depth_res = 0, depth_fmt = 0;
        std::uint32_t flags = 0;
        std::uint32_t upload_delta = 0;
        std::uint32_t tex_count = 0;
        std::array<std::uint32_t, 4> tex_res{};
        std::array<std::uint32_t, 4> tex_fmt{};
        std::uint32_t tex_copy_res = 0, tex_copy_w = 0, tex_copy_h = 0, tex_copy_d = 0,
                      tex_copy_fmt = 0;
        std::uint32_t cmd_overflow_count = 0;
        std::uint32_t vp_w = 0, vp_h = 0, sc_w = 0, sc_h = 0;
    };
    unsigned bisect_mode = 0;
    bool bisect_world_active = false;
    DkFence bisect_fence_obj{};
    std::uint32_t frame_draws = 0;
    std::uint32_t bisect_chunk_draws = 0;
    std::uint32_t bisect_bytes_mark = 0;
    std::uint32_t bisect_slow_logged = 0;
    std::uint32_t bisect_ok_logged = 0;
    double bisect_max_op_ms = 0.0;
    std::array<std::uint64_t, 64> bisect_interp_seen{};
    unsigned bisect_interp_count = 0;
    std::array<std::array<BisectOp, 16>, 2> bisect_ring{};
    std::array<std::uint32_t, 2> bisect_ring_pos{};
    static constexpr unsigned query_page_slots = 128, query_slot_size = 32;
    struct QueryPage {
        DkMemBlock memory{};
        std::array<std::uint16_t, query_page_slots> slots{};
        unsigned available = query_page_slots;
        QueryPage() {
            for (unsigned n = 0; n < slots.size(); ++n)
                slots[n] = std::uint16_t(n);
        }
        ~QueryPage() {
            if (memory)
                dkMemBlockDestroy(memory);
        }
    };
    struct QueryRun {
        QueryPage *page = nullptr;
        unsigned slot = 0;
        DkFence fence{};
        std::uint64_t serial = 0;
        std::uint32_t value = 0;
        bool recording = false, ended = false, ready = false;
        ~QueryRun() {
            release_slot();
        }
        void release_slot() {
            if (page) {
                page->slots[page->available++] = std::uint16_t(slot);
                page = nullptr;
            }
        }
        DkGpuAddr report_address() const {
            return dkMemBlockGetGpuAddr(page->memory) + slot * query_slot_size;
        }
    };
    std::vector<std::unique_ptr<QueryPage>> query_pages;
    std::map<std::uint32_t, std::unique_ptr<QueryRun>> queries;
    std::vector<std::unique_ptr<QueryRun>> retired_queries;
    std::uint32_t active_query = 0;
    std::uint64_t submission_serial = 1;
    std::uint64_t metric_query_issues = 0, metric_query_polls = 0, metric_query_pending = 0,
                  metric_query_flushes = 0;
    unsigned batch_slot = 0;
    unsigned batch_submissions = 0;
    DkShader vertex{}, fragment{}, depth_fragment{}, fast_fragment{}, fast_vertex{},
        fixed_vertex_shader{}, blend_vertex_shader{}, fixed_fragment{}, single_fragment{};
    DkSwapchain swapchain{};
    DkMemBlock swap_memory{};
    std::array<DkImage, 3> swap_images{};
    std::unique_ptr<Image> backbuffer, depthbuffer;
    std::unique_ptr<Image> cursor_image;
    HostCursor cursor;
    std::uint64_t cursor_revision = 0, cursor_started = 0;
    std::size_t cursor_uploaded_step = SIZE_MAX;
    bool cursor_uploaded_fallback = false;
    bool direct_present = false;
    int direct_slot = -1;
    DkImageView direct_view{};
    std::array<std::unique_ptr<Image>, 4> empty_targets;
    std::uint32_t empty_width = 0, empty_height = 0;
    std::map<std::uint32_t, std::unique_ptr<Image>> images;
    std::vector<std::weak_ptr<ImagePage>> image_pages;
    std::array<std::vector<std::unique_ptr<Image>>, 2> retired_images;
    std::array<std::size_t, 2> retired_image_bytes{};
    std::uint64_t frame_ns = 0, heap_checked_ns = 0;
    std::size_t heap_free = 0, evicted_images = 0;
    // Reads uploaded images back and compares them with the CPU shadow. An image
    // that differs is dropped, so its next use uploads it again.
    struct TextureCheck {
        static constexpr std::uint32_t capacity = 4u * 1024u * 1024u;
        struct Level {
            std::shared_ptr<const std::vector<std::uint8_t>> bytes;
            std::uint32_t id = 0, index = 0, offset = 0, depth = 0;
            std::size_t rows = 0, row_bytes = 0, row_pitch = 0, slice_pitch = 0;
        };
        DkMemBlock memory{};
        DkFence fence{};
        std::vector<Level> levels;
        std::map<std::uint32_t, unsigned> repairs;
        std::uint32_t next = 0;
        std::uint64_t serial = 0, started_ns = 0, reported_ns = 0;
        std::size_t images = 0, bytes = 0, rounds = 0, wrong = 0;
        bool enabled = false;
    } texture_check;
    bool heap_pressure_seen = false;
    struct TextureBindingCache {
        std::uint32_t resource = 0, lod = 0, handle = 0, flags = 0;
        std::uint64_t generation = 0, revision = 0;
        const d3d9_gl::CpuShadowResources *owner = nullptr;
        std::array<std::uint32_t, 14> states{};
        std::bitset<14> valid_states{};
        Image *image = nullptr;
    };
    std::array<TextureBindingCache, d3d9_gl::native_sampler_slot_count> texture_bindings{};
    // Bindings that a slot held before, valid while no image was discarded.
    struct TextureHistory {
        TextureBindingCache binding;
        std::uint64_t discards = 0;
    };
    std::vector<TextureHistory> texture_history = std::vector<TextureHistory>(1024);
    std::uint64_t image_discards = 1;
    TextureHistory &texture_history_slot(std::uint32_t resource,
                                         const std::array<std::uint32_t, 14> &states) {
        std::uint64_t h = resource;
        for (unsigned n = 1; n <= 11; ++n)
            h = h * 0x100000001b3ull ^ states[n];
        h *= 0x9e3779b185ebca87ull;
        return texture_history[h >> 54];
    }
    struct PreparedTextures {
        const d3d9_gl::NativeDeviceSnapshot *device = nullptr;
        const d3d9_gl::CpuShadowResources *resources = nullptr;
        const Constants *destination = nullptr;
        std::uint64_t sampling = 0, revision = 0;
        std::uint64_t checked_write_epoch = 0;
        unsigned mask = 0;
        bool samplers_2d = false;
        std::uint64_t sampler_kinds = 0; // three bits per slot
        std::array<Image *, 16> images{};
        TextureSamplingKey sampling_key;
    };
    std::array<PreparedTextures, 2> prepared_textures{};
    std::uint64_t image_write_epoch = 1;
    std::uint64_t metric_texture_hits = 0, metric_texture_misses = 0;
    std::vector<std::uint32_t> free_descriptors;
    std::map<std::vector<std::uint32_t>, ShaderProgram> shaders;
    std::map<std::pair<bool, std::uint32_t>, const ShaderProgram *> bound_programs;
    ShaderProgram fixed_vertex_program, fixed_pixel_program;
    struct LastProgram {
        std::uint32_t handle = 0;
        const ShaderProgram *program = nullptr;
    };
    std::array<LastProgram, 2> last_program{};
    const d3d9_gl::NativeDeviceState *shader_owner = nullptr;
    std::uint64_t shader_revision = 0;
    std::map<const ShaderProgram *, std::uint32_t> shader_uploads;
    std::map<std::array<std::uint32_t, 12>, std::uint32_t> sampler_ids;
    struct UploadKey {
        std::uint32_t id = 0, releases = 0;
        std::uint64_t generation = 0;
        bool operator==(const UploadKey &other) const {
            return id == other.id && releases == other.releases && generation == other.generation;
        }
        std::uint64_t hash() const {
            const auto h = (std::uint64_t(id) << 20 ^ generation) * 0x9e3779b185ebca87ull;
            return h ^ (h >> 32);
        }
    };
    BatchTable<UploadKey, std::uint32_t> uploads;
    // An ID may return with an old generation, so its key counts releases too.
    std::array<std::uint32_t, 256> upload_releases{};
    UploadKey upload_key(std::uint32_t id, std::uint64_t generation) const {
        return {id, upload_releases[id & (upload_releases.size() - 1)], generation};
    }
    WindowUploadCache<> window_uploads;
    std::uint64_t metric_window_hits = 0, metric_window_uploads = 0, metric_window_bytes = 0,
                  metric_window_draws = 0;
    struct ResidentPage {
        DkMemBlock memory{};
        std::size_t *total = nullptr;
        std::uint32_t used = 0;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> free;
        bool allocate(std::uint32_t size, std::uint32_t &offset) {
            for (auto it = free.begin(); it != free.end(); ++it) {
                if (it->second < size)
                    continue;
                offset = it->first;
                it->first += size;
                it->second -= size;
                if (!it->second)
                    free.erase(it);
                return true;
            }
            if (size > resident_page_size - used)
                return false;
            offset = used;
            used += size;
            return true;
        }
        void release(std::uint32_t offset, std::uint32_t size) {
            auto it =
                std::lower_bound(free.begin(), free.end(), offset,
                                 [](const auto &range, auto value) { return range.first < value; });
            if (it != free.begin() && (it - 1)->first + (it - 1)->second == offset) {
                --it;
                it->second += size;
            } else {
                it = free.insert(it, {offset, size});
            }
            if (it + 1 != free.end() && it->first + it->second == (it + 1)->first) {
                it->second += (it + 1)->second;
                free.erase(it + 1);
            }
            if (it->first + it->second == used) {
                used = it->first;
                free.erase(it);
            }
        }
        ~ResidentPage() {
            if (memory) {
                dkMemBlockDestroy(memory);
                *total -= resident_page_size;
            }
        }
    };
    struct ResidentBuffer {
        DkMemBlock memory{};
        DkGpuAddr gpu_address = 0;
        std::size_t size = 0;
        std::size_t *total = nullptr;
        std::shared_ptr<ResidentPage> page;
        std::uint32_t offset = 0, slice_size = 0;
        unsigned pins = 0;
        ~ResidentBuffer() {
            if (page) {
                if (page.use_count() > 1)
                    page->release(offset, slice_size);
            } else if (memory) {
                dkMemBlockDestroy(memory);
                *total -= size;
            }
        }
    };
    struct ResidentEntry {
        std::uint64_t generation = 0;
        std::shared_ptr<ResidentBuffer> buffer;
    };
    std::size_t resident_bytes = 0;
    std::uint64_t metric_resident_hits = 0, metric_resident_uploads = 0,
                  metric_resident_fallbacks = 0;
    IdCachedMap<ResidentEntry> resident_buffers;
    std::vector<std::weak_ptr<ResidentPage>> resident_pages;
    std::array<std::vector<std::shared_ptr<ResidentBuffer>>, 2> buffer_pins;
    struct BoundBufferSnapshot {
        const d3d9_gl::CpuShadowResources *owner = nullptr;
        std::uint64_t revision = 0;
        std::uint32_t id = 0;
        d3d9_gl::NativeResourceSnapshot snapshot;
    };
    // Keep one snapshot per vertex slot and one for the index buffer. The
    // resource revision also changes on deletion and ID reuse.
    std::array<BoundBufferSnapshot, 17> bound_buffer_snapshots{};
    struct BufferGeneration {
        const d3d9_gl::CpuShadowResources *owner = nullptr;
        std::uint64_t revision = 0, generation = 0;
        std::uint32_t id = 0;
    };
    std::array<BufferGeneration, 256> index_generations{};
    std::uint64_t index_generation(const d3d9_gl::CpuShadowResources &resources, std::uint32_t id) {
        auto &entry = index_generations[(id ^ (id >> 8)) & (index_generations.size() - 1)];
        const auto revision = resources.buffer_revision();
        if (entry.owner != &resources || entry.revision != revision || entry.id != id)
            entry = {&resources, revision, resources.generation(id), id};
        return entry.generation;
    }
    const d3d9_gl::NativeResourceSnapshot &
    bound_buffer_snapshot(const d3d9_gl::CpuShadowResources &resources, unsigned slot,
                          std::uint32_t id, d3d9_gl::NativeResourceSnapshot &temporary) {
        auto &cached = bound_buffer_snapshots[slot];
        const auto revision = resources.buffer_revision();
        if (cached.owner != &resources || cached.revision != revision || cached.id != id) {
            auto snapshot = resources.buffer_snapshot(id);
            // Dynamic snapshots must not keep the previous buffer version
            // alive across the next guest update.
            if (snapshot && (snapshot.resource.usage & dynamic_buffer_usage)) {
                cached = {};
                temporary = std::move(snapshot);
                return temporary;
            }
            cached.snapshot = std::move(snapshot);
            cached.owner = &resources;
            cached.revision = revision;
            cached.id = id;
        }
        return cached.snapshot;
    }
    struct IndexRangeEntry {
        std::weak_ptr<const std::vector<std::uint8_t>> bytes;
        std::uint64_t generation = 0;
        std::uint32_t format = 0, start = 0, count = 0, min_vertex = 0, num_vertices = 0;
        std::int32_t base_vertex = 0;
        d3d9_gl::IndexRange range{};
    };
    std::array<IndexRangeEntry, 16384> index_ranges{};
    std::uint64_t metric_index_hits = 0, metric_index_scans = 0;
    struct VertexLayout {
        std::array<DkVtxAttribState, 16> attributes{};
        std::array<DkVtxBufferState, 16> streams{};
        std::array<d3d9_gl::NativeResourceDescriptor, 16> descriptors{};
        std::array<unsigned, 16> sources{};
        unsigned source_count = 0, stream_count = 0, packed_mask = 0;
        std::uint64_t binding_token = 0;
        bool valid = false, has_dynamic = false;
    };
    struct GeometryEntry {
        const d3d9_gl::NativeDeviceState *owner = nullptr;
        const ShaderProgram *shader = nullptr;
        std::uint64_t epoch = 0, index_generation = 0, last_used = 0, revision = 0,
                      layout_revision = 0;
        std::uint32_t declaration = 0, indices = 0;
        d3d9_gl::BoundDrawRequest request{};
        std::array<d3d9_gl::NativeStreamBinding, 16> streams{};
        std::vector<d3d9_gl::NativeVertexElement> elements;
        std::array<d3d9_gl::shader_ir::GlslShaderInput, 16> inputs{};
        std::size_t input_count = 0;
        d3d9_gl::BoundGeometry plan{};
        VertexLayout layout{};
    };
    std::array<std::array<GeometryEntry, 4>, 2048> geometry_cache{};
    VertexLayout transient_layout{};
    std::uint64_t next_layout_token = 0, bound_layout_token = 0;
    std::uint64_t geometry_epoch = 1, geometry_clock = 0, metric_geometry_hits = 0,
                  metric_geometry_misses = 0;
    std::uint32_t data_offset = 0, image_count = 0, sampler_count = 0, draws = 0;
    struct ConstantUpload {
        std::array<std::uint8_t, 1024> bytes{};
        std::uint64_t hash = 0;
        std::uint32_t size = 0, offset = 0;
    };
    std::array<ConstantUpload, 1024> constant_uploads{};
    ArenaConstantCache<> arena_constant_cache;
    bool use_arena_constant_cache = true;
    struct LargeConstantUpload {
        std::vector<std::uint8_t> bytes;
        std::uint64_t hash = 0;
        std::uint32_t size = 0, offset = 0;
    };
    std::array<LargeConstantUpload, 512> large_constant_uploads{};
    struct SparseConstantUpload {
        const ShaderProgram *program = nullptr;
        std::uint64_t hash = 0;
        std::uint32_t offset = 0;
        std::vector<std::array<float, 4>> values;
    };
    std::array<SparseConstantUpload, 512> sparse_constant_uploads{};
    std::uint64_t metric_constant_hits = 0, metric_constant_misses = 0;
    std::uint64_t metric_sparse_bytes = 0, metric_sparse_reserved = 0;
    std::array<Constants, 2> last_constants{};
    std::array<std::uint64_t, 2> uploaded_float_versions{};
    std::array<const ShaderProgram *, 2> uploaded_sparse_program{};
    struct DrawConstants {
        Constants value{};
        std::array<std::int32_t, 64> source_ints{};
        std::array<std::uint32_t, 16> source_bools{};
        const d3d9_gl::NativeDeviceSnapshot *device = nullptr;
        const ShaderProgram *program = nullptr;
        std::uint64_t revision = 0, transform_revision = 0, raster_revision = 0, float_version = 0;
        std::uint64_t float_hash = 0;
        std::array<std::uint32_t, 7> raster{};
        std::array<std::uint32_t, 7> pixel_states{};
        unsigned float_count = 0;
    };
    std::array<DrawConstants, 2> draw_constants{};
    std::array<unsigned, 12> fixed_vertex_key{};
    bool fixed_vertex_constants_valid = false;
    std::array<std::array<std::uint32_t, 9>, 8> fixed_pixel_stages{};
    const d3d9_gl::NativeDeviceSnapshot *fixed_pixel_stage_owner = nullptr;
    std::uint64_t fixed_pixel_stage_revision = 0;
    unsigned fixed_pixel_stage_count = 0;
    bool fixed_pixel_constants_valid = false;
    std::array<std::uint32_t, 2> constant_offsets{}, state_offsets{};
    std::array<std::size_t, 2> uploaded_float_sizes{};
    std::array<bool, 2> constants_valid{}, states_valid{};
    // Shaders that index their constants read large arrays of which a draw
    // changes little. Their registers live in one buffer that the command
    // stream patches between draws; the copy here holds what it contains.
    static constexpr std::uint32_t pushed_registers = 512;
    DkMemBlock pushed_memory{};
    std::array<float, pushed_registers * 4> pushed_floats{};
    std::uint32_t pushed_count = 0, pushed_checked = 0;
    std::uint64_t pushed_version = 0;
    std::uint64_t metric_push_draws = 0, metric_push_ranges = 0, metric_push_bytes = 0;
    struct UniformBinding {
        DkGpuAddr address = 0;
        std::size_t size = 0;
    };
    std::array<UniformBinding, 5> bound_uniforms{};
    std::array<UniformBinding, 3> bound_storage{};
    DkGpuAddr bound_index_address = 0;
    DkIdxFormat bound_index_format = DkIdxFormat_Uint16;
    std::array<const DkShader *, 2> bound_shaders{};
    std::array<DkImageView, 5> bound_targets{};
    std::array<DkVtxAttribState, 16> bound_attributes{};
    std::array<DkVtxBufferState, 16> bound_streams{};
    std::array<DkBufExtents, 16> bound_buffers{};
    unsigned bound_stream_count = 0;
    std::uint32_t default_attribute_offset = 0;
    bool default_attribute_valid = false;
    std::uint32_t bound_image_count = 0, bound_sampler_count = 0;
    bool targets_valid = false, vertices_valid = false, descriptors_valid = false;
    struct ResolvedTargets {
        const d3d9_gl::CpuShadowResources *owner = nullptr;
        const d3d9_gl::NativeDeviceState *device = nullptr;
        std::uint64_t revision = 0, binding_revision = 0;
        std::array<d3d9_gl::NativeTargetBinding, 4> colors{};
        d3d9_gl::NativeTargetBinding depth{};
        std::array<DkImageView, 4> views{};
        // Explicit targets remain owned by images until discard_image invalidates
        // this cache. Retain their pointers to avoid tree lookups on every draw.
        std::array<Image *, 4> color_images{};
        Image *depth_image = nullptr;
        std::array<bool, 4> present{};
        DkImageView depth_view{};
        DkImageFormat depth_format = DkImageFormat_None;
        std::uint32_t width = 0, height = 0;
        bool has_depth = false, has_stencil = false, valid = false, bound = false;
    } resolved_targets;
    bool descriptors_dirty = true, shader_data_dirty = true, cpu_l2_dirty = true;
    bool conservative_shader_flush = false;
    std::array<std::uint32_t, 256> raster_states{};
    std::bitset<256> raster_valid_states{};
    d3d9_gl::NativeViewport raster_viewport{};
    d3d9_gl::NativeScissor raster_scissor{};
    d3d9_gl::RasterPlan cached_raster{};
    d3d9_gl::RasterPlan gpu_raster{};
    std::uint32_t raster_primitive = 0, raster_width = 0, raster_height = 0;
    std::uint64_t raster_revision = 0;
    bool raster_blending = false, raster_cached = false, raster_gpu_valid = false,
         raster_gpu_depth = false, raster_gpu_stencil = false;
    DkImageFormat raster_gpu_depth_format = DkImageFormat_None;
    std::unique_ptr<std::array<BlendMatrix, 256>> blend_palette;
    const d3d9_gl::NativeDeviceState *blend_owner = nullptr;
    std::uint64_t blend_revision = 0, uploaded_blend_revision = 0;
    unsigned blend_count = 0, uploaded_blend_count = 0;
    std::uint32_t blend_offset = 0;
    bool pending = false;
    bool texture_barrier_pending = false;
    bool texture_vertex_barrier_pending = false;
    bool full_texture_barrier = false;
    bool copy_pending = false;
    bool metrics = false;
    bool capture = false;
    bool draw_trace = false;
    std::uint64_t capture_frame = 0, capture_session = 0, capture_target = 0;
    std::uint64_t present_count = 0, draw_trace_target = 150, draw_trace_logged = 0;
    OsThread *watchdog = nullptr;
    std::atomic<bool> watchdog_stop{false};
    std::atomic<std::uint64_t> watchdog_present_ns{0}, watchdog_frames{0}, watchdog_draws{0};
    std::atomic<const char *> watchdog_phase{nullptr};
    std::atomic<const char *> gpu_call{nullptr};
    std::atomic<std::uint64_t> gpu_call_start{0};
    struct SlowRecord {
        std::atomic<std::uint64_t> reported{0}, duration{0};
        std::atomic<const char *> name{nullptr};
    };
    SlowRecord slow_gpu, slow_phase;
    std::array<std::string, 2> progress_paths;
    std::uint64_t metric_start = 0, metric_frames = 0, metric_draws = 0, metric_bytes = 0,
                  metric_waits = 0;
    std::uint64_t metric_target_binds = 0, metric_vertex_binds = 0, metric_flushes = 0,
                  metric_shader_flushes = 0, metric_raster_binds = 0, metric_raster_reuses = 0;
    std::uint64_t metric_texture_barriers = 0;
    std::uint64_t metric_draw_calls = 0, metric_draw_samples = 0, metric_draw_ns = 0;
    std::uint64_t metric_present_ns = 0;
    enum DrawStage : unsigned {
        DrawPrepare,
        DrawShaders,
        DrawGeometry,
        DrawRaster,
        DrawConstants,
        DrawTextures,
        DrawUpload,
        DrawCommands,
        DrawTail,
        DrawStageCount
    };
    std::array<std::uint64_t, DrawStageCount> metric_draw_stage_ns{};
    bool stage_timing = false;
    std::uint64_t metric_wait_ns = 0, metric_acquire_ns = 0;
    std::array<std::uint64_t, 4> metric_vertex{}, metric_pixel{};
    std::uint64_t metric_pixel_2d = 0;
    std::uint64_t metric_pixel_simple = 0;
    std::uint64_t metric_pixel_state = 0;
    std::uint32_t width = 0, height = 0, backbuffer_format = 0;
    int slot = -1;

    struct GpuCall {
        Impl &owner;
        bool active;
        const char *name;
        std::uint64_t start = 0;
        GpuCall(Impl &owner, const char *name)
            : owner(owner), active(owner.watchdog != nullptr), name(name) {
            if (active) {
                start = os_monotonic_ns();
                owner.gpu_call_start.store(start);
                owner.gpu_call.store(name);
            }
        }
        ~GpuCall() {
            if (active) {
                owner.gpu_call.store(nullptr);
                owner.report_slow(start, owner.slow_gpu, "GPU call", name);
            }
        }
    };

    struct RenderPhase {
        Impl &owner;
        bool active;
        const char *name;
        std::uint64_t start = 0;
        RenderPhase(Impl &owner, const char *phase)
            : owner(owner), active(owner.watchdog != nullptr), name(phase) {
            if (active)
                start = os_monotonic_ns();
            set(phase);
        }
        void set(const char *phase) {
            if (active)
                owner.watchdog_phase.store(phase);
        }
        ~RenderPhase() {
            if (active)
                owner.report_slow(start, owner.slow_phase, "render phase", name);
            set("between-render-calls");
        }
    };

    void report_slow(std::uint64_t start, SlowRecord &record, const char *kind, const char *name) {
        const auto now = os_monotonic_ns();
        if (!start || now < start || now - start < 250000000ull)
            return;
        record.duration.store(now - start);
        record.name.store(name);
        auto previous = record.reported.load();
        if (previous && now - previous < 2000000000ull && now - start < 2000000000ull)
            return;
        if (!record.reported.compare_exchange_strong(previous, now))
            return;
        const auto *phase = watchdog_phase.load();
        std::fprintf(stderr, "[deko3d] slow %s %s: %.1fms frame=%llu phase=%s\n", kind, name,
                     double(now - start) / 1e6, (unsigned long long)watchdog_frames.load(),
                     phase ? phase : "unknown");
        std::fflush(stderr);
    }

    void write_progress(unsigned slot, std::uint64_t now, std::uint64_t present) const {
        if (progress_paths[slot].empty())
            return;
        auto *file = std::fopen(progress_paths[slot].c_str(), "w");
        if (!file)
            return;
        const auto *phase = watchdog_phase.load();
        const auto *call = gpu_call.load();
        const auto *gpu = slow_gpu.name.load();
        const auto *render = slow_phase.name.load();
        std::fprintf(file,
                     "tick_ms=%llu frames=%llu draws=%llu since_present_ms=%.1f\n"
                     "phase=%s gpu_call=%s\n"
                     "last_slow_gpu=%s ms=%.1f last_slow_phase=%s ms=%.1f\n",
                     (unsigned long long)(now / 1000000),
                     (unsigned long long)watchdog_frames.load(),
                     (unsigned long long)watchdog_draws.load(),
                     present && now >= present ? double(now - present) / 1e6 : -1.,
                     phase ? phase : "unknown", call ? call : "none", gpu ? gpu : "none",
                     double(slow_gpu.duration.load()) / 1e6, render ? render : "none",
                     double(slow_phase.duration.load()) / 1e6);
        std::fclose(file);
    }

    static void *watch_gpu(void *arg) {
        auto &owner = *static_cast<Impl *>(arg);
        std::uint64_t last_report = 0;
        std::uint64_t last_progress_report = 0;
        std::uint64_t last_snapshot = 0;
        unsigned snapshot_slot = 0;
        while (!owner.watchdog_stop.load()) {
            os_sleep_us(1000000);
            const char *name = owner.gpu_call.load();
            const auto start = owner.gpu_call_start.load();
            const auto now = os_monotonic_ns();
            if (name && start && now >= start && now - start >= 2000000000ull &&
                now - last_report >= 5000000000ull && owner.gpu_call.load() == name &&
                owner.gpu_call_start.load() == start) {
                std::fprintf(stderr, "[deko3d] GPU call stalled: %s for %.1fs\n", name,
                             double(now - start) / 1e9);
                std::fflush(stderr);
                last_report = now;
            }
            const auto present = owner.watchdog_present_ns.load();
            if (!last_snapshot || now - last_snapshot >= 5000000000ull) {
                owner.write_progress(snapshot_slot, now, present);
                snapshot_slot ^= 1u;
                last_snapshot = now;
            }
            if (present && now >= present && now - present >= 3000000000ull &&
                now - last_progress_report >= 5000000000ull) {
                const char *phase = owner.watchdog_phase.load();
                const char *call = owner.gpu_call.load();
                std::fprintf(
                    stderr,
                    "[deko3d] no present for %.1fs frames=%llu draws=%llu phase=%s gpu_call=%s\n",
                    double(now - present) / 1e9, (unsigned long long)owner.watchdog_frames.load(),
                    (unsigned long long)owner.watchdog_draws.load(), phase ? phase : "unknown",
                    call ? call : "none");
                std::fflush(stderr);
                last_progress_report = now;
            }
        }
        return nullptr;
    }

    struct DrawTiming {
        Impl &owner;
        std::uint64_t start = 0, last = 0;
        DrawStage stage = DrawPrepare;
        explicit DrawTiming(Impl &owner) : owner(owner) {
            if (owner.metrics && (owner.metric_draw_calls++ % 64) == 0)
                last = start = os_monotonic_ns();
        }
        void mark(DrawStage next) {
            if (!start || !owner.stage_timing)
                return;
            const auto now = os_monotonic_ns();
            owner.metric_draw_stage_ns[stage] += now - last;
            last = now;
            stage = next;
        }
        ~DrawTiming() {
            if (start) {
                const auto now = os_monotonic_ns();
                owner.metric_draw_ns += now - start;
                if (owner.stage_timing)
                    owner.metric_draw_stage_ns[stage] += now - last;
                ++owner.metric_draw_samples;
            }
        }
    };

    template <class Wait> void measure_wait(Wait wait) {
        const auto start = metrics ? os_monotonic_ns() : 0;
        {
            SchedRenderWait release;
            wait();
        }
        if (start)
            metric_wait_ns += os_monotonic_ns() - start;
    }

    ~Impl() {
        if (watchdog) {
            watchdog_stop.store(true);
            os_thread_join(watchdog);
        }
#ifdef RECOMP_D3D9_DEKO3D_JIT
        jit.reset();
#endif
        if (queue)
            dkQueueWaitIdle(queue);
        queries.clear();
        retired_queries.clear();
        query_pages.clear();
        resident_buffers.clear();
        resident_pages.clear();
        for (auto &pins : buffer_pins)
            pins.clear();
#ifdef RECOMP_D3D9_DEKO3D_JIT
        jit_gpu.clear();
        for (auto &retired : retired_jit)
            retired.clear();
#endif
        images.clear();
        for (auto &retired : retired_images)
            retired.clear();
        for (auto &target : empty_targets)
            target.reset();
        backbuffer.reset();
        depthbuffer.reset();
        cursor_image.reset();
        if (swapchain)
            dkSwapchainDestroy(swapchain);
        if (swap_memory)
            dkMemBlockDestroy(swap_memory);
        if (commands)
            dkCmdBufDestroy(commands);
        for (auto &batch : command_overflow)
            for (auto mem : batch)
                dkMemBlockDestroy(mem);
        for (auto mem : command_blocks)
            if (mem)
                dkMemBlockDestroy(mem);
        for (auto mem : data_blocks)
            if (mem)
                dkMemBlockDestroy(mem);
        if (code)
            dkMemBlockDestroy(code);
        if (descriptors)
            dkMemBlockDestroy(descriptors);
        if (samplers)
            dkMemBlockDestroy(samplers);
        if (timing_memory)
            dkMemBlockDestroy(timing_memory);
        if (texture_check.memory)
            dkMemBlockDestroy(texture_check.memory);
        if (pushed_memory)
            dkMemBlockDestroy(pushed_memory);
        if (queue)
            dkQueueDestroy(queue);
        if (device)
            dkDeviceDestroy(device);
    }

    void invalidate_bindings() {
        bound_uniforms = {};
        bound_storage = {};
        bound_index_address = 0;
        bound_shaders = {};
        targets_valid = vertices_valid = descriptors_valid = false;
        descriptors_dirty = shader_data_dirty = true;
    }

    static void add_command_memory(void *user, DkCmdBuf buffer, std::size_t required) {
        auto &self = *static_cast<Impl *>(user);
        if (required > UINT32_MAX - DK_MEMBLOCK_ALIGNMENT) {
            std::fprintf(stderr, "[deko3d] command allocation too large: %zu\n", required);
            return;
        }
        const auto size = std::max(1024u * 1024u, std::uint32_t(required));
        auto mem =
            block(self.device, size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
        if (!mem) {
            std::fprintf(stderr, "[deko3d] command allocation failed: %u\n", size);
            return;
        }
        self.command_overflow[self.batch_slot].push_back(mem);
        dkCmdBufAddMemory(buffer, mem, 0, aligned(size, DK_MEMBLOCK_ALIGNMENT));
    }

    void release_command_overflow(unsigned slot) {
        for (auto mem : command_overflow[slot])
            dkMemBlockDestroy(mem);
        command_overflow[slot].clear();
    }

    bool batch_draws_full() const {
        return draws >= max_batch_draws || !command_overflow[batch_slot].empty();
    }

    void release_buffer_pins(unsigned slot) {
        for (auto &buffer : buffer_pins[slot])
            buffer->pins &= ~(1u << slot);
        buffer_pins[slot].clear();
    }

    void release_retired_images(unsigned slot) {
        for (const auto &image : retired_images[slot])
            for (auto descriptor : image->descriptor)
                if (descriptor)
                    free_descriptors.push_back(descriptor - 1);
        retired_images[slot].clear();
        retired_image_bytes[slot] = 0;
    }

    void release_retired_jit(unsigned slot) {
#ifdef RECOMP_D3D9_DEKO3D_JIT
        retired_jit[slot].clear();
        retired_jit_bytes[slot] = 0;
#else
        (void)slot;
#endif
    }

    void pin_buffer(const std::shared_ptr<ResidentBuffer> &buffer) {
        const unsigned bit = 1u << batch_slot;
        if (!(buffer->pins & bit)) {
            buffer_pins[batch_slot].push_back(buffer);
            buffer->pins |= bit;
        }
    }
    struct IndexContext {
        Impl &renderer;
        const d3d9_gl::CpuShadowResources &resources;
    };
    static bool resolve_indices(void *opaque, const d3d9_gl::bound_detail::Snapshot &index,
                                const d3d9_gl::BoundDrawRequest &request, std::uint32_t count,
                                d3d9_gl::IndexRange &range) {
        auto &context = *static_cast<IndexContext *>(opaque);
        auto &self = context.renderer;
        if (count < 32)
            return d3d9_gl::indexed_range(index.bytes, index.size, index.format, request.start,
                                          count, request.base_vertex, request.min_vertex,
                                          request.num_vertices, range);
        const auto snapshot = context.resources.buffer_snapshot(index.id);
        if (!snapshot || snapshot.generation != index.generation ||
            snapshot.bytes->data() != index.bytes || snapshot.bytes->size() != index.size)
            return false;
        std::uint32_t hash = index.id;
        for (auto v : {request.start, count, std::uint32_t(request.base_vertex), request.min_vertex,
                       request.num_vertices, index.format})
            hash = (hash ^ v) * 16777619u;
        auto &entry = self.index_ranges[hash & (self.index_ranges.size() - 1)];
        if (entry.generation == index.generation && entry.format == index.format &&
            entry.start == request.start && entry.count == count &&
            entry.base_vertex == request.base_vertex && entry.min_vertex == request.min_vertex &&
            entry.num_vertices == request.num_vertices && entry.bytes.lock() == snapshot.bytes) {
            range = entry.range;
            if (self.metrics)
                ++self.metric_index_hits;
            return true;
        }
        if (self.metrics)
            ++self.metric_index_scans;
        if (!d3d9_gl::indexed_range(index.bytes, index.size, index.format, request.start, count,
                                    request.base_vertex, request.min_vertex, request.num_vertices,
                                    range))
            return false;
        entry = {snapshot.bytes, index.generation,   index.format,         request.start,
                 count,          request.min_vertex, request.num_vertices, request.base_vertex,
                 range};
        return true;
    }

    d3d9_gl::BoundGeometryResult bound_geometry(const d3d9_gl::NativeD3d9Device &native,
                                                const d3d9_gl::BoundDrawRequest &request,
                                                const ShaderProgram &shader,
                                                d3d9_gl::BoundGeometry &out,
                                                const d3d9_gl::BoundGeometry *&selected,
                                                GeometryEntry *&cached) {
        using namespace d3d9_gl;
        const auto &state = native.state();
        const auto &s = state.snapshot();
        const auto generation =
            request.indexed ? index_generation(native.resources(), s.indices) : 0;
        auto hash = s.declaration * 16777619u ^ request.start;
        hash = (hash ^ request.type) * 16777619u ^ request.primitive_count;
        const auto indices = request.indexed ? s.indices : 0u;
        hash = (hash ^ std::uint32_t(request.base_vertex)) * 16777619u ^ indices;
        hash = (hash ^ request.min_vertex) * 16777619u ^ request.num_vertices;
        hash = (hash ^ unsigned(request.indexed)) * 16777619u;
        hash ^= hash >> 16;
        auto &ways = geometry_cache[hash & (geometry_cache.size() - 1)];
        auto same_request = [&](const GeometryEntry &entry) {
            const auto &r = entry.request;
            return r.type == request.type && r.primitive_count == request.primitive_count &&
                   r.indexed == request.indexed && r.start == request.start &&
                   r.base_vertex == request.base_vertex && r.min_vertex == request.min_vertex &&
                   r.num_vertices == request.num_vertices;
        };
        if (&shader != &fixed_vertex_program) {
            for (auto &entry : ways) {
                if (entry.owner == &state && entry.epoch == geometry_epoch &&
                    (entry.revision == s.geometry_revision ||
                     (entry.layout_revision == s.vertex_layout_revision &&
                      entry.indices == indices)) &&
                    entry.shader == &shader && entry.index_generation == generation &&
                    same_request(entry)) {
                    entry.revision = s.geometry_revision;
                    entry.last_used = ++geometry_clock;
                    selected = &entry.plan;
                    cached = &entry;
                    if (metrics)
                        ++metric_geometry_hits;
                    return {};
                }
            }
        }
        const auto declaration = state.declarations().find(s.declaration);
        auto same_stream = [](const NativeStreamBinding &a, const NativeStreamBinding &b) {
            return a.resource == b.resource && a.offset == b.offset && a.stride == b.stride &&
                   a.frequency == b.frequency;
        };
        auto same_element = [](const NativeVertexElement &a, const NativeVertexElement &b) {
            return a.stream == b.stream && a.offset == b.offset && a.type == b.type &&
                   a.method == b.method && a.usage == b.usage && a.usage_index == b.usage_index;
        };
        GeometryEntry *victim = &ways[0];
        const auto clock = ++geometry_clock;
        for (auto &entry : ways) {
            if ((entry.epoch != geometry_epoch && victim->epoch == geometry_epoch) ||
                (entry.epoch == geometry_epoch && victim->epoch == geometry_epoch &&
                 entry.last_used < victim->last_used))
                victim = &entry;
            bool same = entry.owner == &state && entry.epoch == geometry_epoch &&
                        entry.declaration == s.declaration && entry.indices == indices &&
                        entry.index_generation == generation && same_request(entry) &&
                        entry.input_count == shader.inputs.size() &&
                        declaration != state.declarations().end() &&
                        entry.elements.size() == declaration->second.size() &&
                        std::equal(entry.streams.begin(), entry.streams.end(), s.streams.begin(),
                                   same_stream) &&
                        std::equal(entry.elements.begin(), entry.elements.end(),
                                   declaration->second.begin(), same_element);
            for (std::size_t n = 0; same && n < entry.input_count; ++n) {
                const auto &a = entry.inputs[n], &b = shader.inputs[n];
                same = a.usage == b.usage && a.usage_index == b.usage_index &&
                       a.register_index == b.register_index;
            }
            if (same) {
                entry.last_used = clock;
                entry.revision = s.geometry_revision;
                entry.layout_revision = s.vertex_layout_revision;
                entry.shader = &shader;
                selected = &entry.plan;
                cached = &entry;
                if (metrics)
                    ++metric_geometry_hits;
                return {};
            }
        }
        auto &entry = *victim;
        if (metrics)
            ++metric_geometry_misses;
        NativeD3d9ResourceView resource_view(native.resources(), 0);
        auto lookup = [&](std::uint32_t id, BufferSnapshotKind) -> const NativeD3d9ResourceView * {
            if (!native.resources().contains(id))
                return nullptr;
            resource_view = NativeD3d9ResourceView(native.resources(), id);
            return &resource_view;
        };
        IndexContext context{*this, native.resources()};
        const auto result = prepare_bound_geometry(native.draw_view(), lookup, request,
                                                   shader.inputs.data(), shader.inputs.size(),
                                                   nullptr, out, true, resolve_indices, &context);
        if (result.status == BoundGeometryStatus::ok && declaration != state.declarations().end() &&
            shader.inputs.size() <= entry.inputs.size()) {
            entry.owner = &state;
            entry.shader = &shader;
            entry.revision = s.geometry_revision;
            entry.layout_revision = s.vertex_layout_revision;
            entry.epoch = geometry_epoch;
            entry.last_used = clock;
            entry.declaration = s.declaration;
            entry.indices = indices;
            entry.index_generation = generation;
            entry.request = request;
            entry.streams = s.streams;
            entry.elements = declaration->second;
            entry.input_count = shader.inputs.size();
            std::copy(shader.inputs.begin(), shader.inputs.end(), entry.inputs.begin());
            entry.plan = out;
            entry.layout.valid = false;
            cached = &entry;
        }
        selected = &out;
        return result;
    }
    bool prepare_vertex_layout(VertexLayout &layout, const d3d9_gl::BoundGeometry &geometry,
                               const d3d9_gl::NativeD3d9Device &native,
                               const d3d9_gl::InlineDrawRequest *up, std::string &error) {
        if (layout.valid)
            return true;
        VertexLayout next{};
        std::array<int, 16> slots;
        slots.fill(-1);
        const auto &s = native.state().snapshot();
        for (std::size_t n = 0; n < geometry.shader.vertices.count; ++n) {
            const auto &a = geometry.shader.vertices.attributes[n];
            const auto loc = geometry.shader.locations[n];
            if (a.stream >= 16 || loc >= 16) {
                error = "deko3d vertex stream or location out of range";
                return false;
            }
            const auto &binding = s.streams[a.stream];
            const auto base = up ? 0u : binding.offset;
            if (slots[a.stream] < 0) {
                const auto slot = next.source_count++;
                slots[a.stream] = int(slot);
                next.sources[slot] = a.stream;
                next.streams[slot] = {up ? up->stride : binding.stride, up ? 0u : a.divisor};
                if (!up &&
                    !native.resources().descriptor(binding.resource, next.descriptors[slot])) {
                    error = "missing D3D9 vertex buffer descriptor";
                    return false;
                }
                next.has_dynamic |= (next.descriptors[slot].usage & dynamic_buffer_usage) != 0;
            }
            DkVtxAttribSize size;
            DkVtxAttribType type;
            bool bgra;
            if (!vertex_format(a.format, size, type, bgra) || a.offset < base ||
                a.offset - base >= (1u << 14)) {
                error = "invalid deko3d vertex format or offset";
                return false;
            }
            auto &attr = next.attributes[loc];
            attr.bufferId = unsigned(slots[a.stream]);
            attr.offset = a.offset - base;
            attr.size = size;
            attr.type = type;
            attr.isBgra = bgra;
            if (a.format.gl_type == 0x8368 || a.format.gl_type == 0x8d9f)
                next.packed_mask |= 1u << loc;
        }
        next.stream_count = next.source_count;
        if (next.source_count < 16) {
            for (unsigned loc = 0; loc < 16; ++loc) {
                bool used = false;
                for (std::size_t n = 0; n < geometry.shader.vertices.count; ++n)
                    used |= geometry.shader.locations[n] == loc;
                if (!used) {
                    auto &attr = next.attributes[loc];
                    attr.bufferId = next.source_count;
                    attr.size = DkVtxAttribSize_4x32;
                    attr.type = DkVtxAttribType_Float;
                }
            }
            ++next.stream_count;
        }
        next.valid = true;
        next.binding_token = ++next_layout_token;
        if (!next.binding_token)
            next.binding_token = ++next_layout_token;
        layout = next;
        return true;
    }
    static bool same_view(const DkImageView &a, const DkImageView &b) {
        if (a.pImage != b.pImage)
            return false;
        if (!a.pImage)
            return true;
        if (a.type != b.type || a.format != b.format || a.dsSource != b.dsSource ||
            a.layerOffset != b.layerOffset || a.layerCount != b.layerCount ||
            a.mipLevelOffset != b.mipLevelOffset || a.mipLevelCount != b.mipLevelCount)
            return false;
        for (unsigned n = 0; n < 4; ++n)
            if (a.swizzle[n] != b.swizzle[n])
                return false;
        return true;
    }
    void bind_targets(const std::array<const DkImageView *, 4> &colors, const DkImageView *depth) {
        // deko3d requires a valid view for every slot below numColorTargets.
        auto views = colors;
        unsigned count = unsigned(views.size());
        while (count && !views[count - 1])
            --count;
        for (unsigned n = 0; n < count; ++n)
            if (!views[n])
                views[n] = &empty_targets[n]->view;
        std::array<DkImageView, 5> current{};
        for (unsigned n = 0; n < count; ++n)
            current[n] = *views[n];
        if (depth)
            current[4] = *depth;
        bool same = targets_valid;
        for (unsigned n = 0; same && n < current.size(); ++n)
            same = same_view(current[n], bound_targets[n]);
        if (!same) {
            dkCmdBufBindRenderTargets(commands, views.data(), count, depth);
            if (metrics)
                ++metric_target_binds;
            if (timing_recording && timing_pass_count < timing_pass_limit) {
                dkCmdBufReportCounter(commands, DkCounter_FragmentShaderInvocations,
                                      dkMemBlockGetGpuAddr(timing_memory) + 32 +
                                          timing_pass_count * 16);
                const auto &color = resolved_targets.color_images[0];
                timing_passes[timing_pass_count++] = {
                    resolved_targets.width, resolved_targets.height,
                    std::uint32_t(color ? color->format : DkImageFormat_None), count, frame_draws};
            }
            bound_targets = current;
            targets_valid = true;
        }
    }
    void bind_resolved_targets() {
        auto &cached = resolved_targets;
        if (targets_valid && cached.bound)
            return;
        std::array<const DkImageView *, 4> colors{};
        for (unsigned n = 0; n < colors.size(); ++n)
            if (cached.present[n])
                colors[n] = &cached.views[n];
        bind_targets(colors, cached.has_depth ? &cached.depth_view : nullptr);
        cached.bound = true;
    }
    void bind_vertices(const VertexLayout &layout, const DkBufExtents *buffers) {
        const auto *attrs = layout.attributes.data();
        const auto *streams = layout.streams.data();
        const auto count = layout.stream_count;
        // A token is assigned only when an immutable layout is rebuilt.
        const bool same_layout = vertices_valid && bound_layout_token == layout.binding_token;
        bool same_attrs =
            same_layout || (vertices_valid &&
                            !std::memcmp(attrs, bound_attributes.data(), sizeof(bound_attributes)));
        if (vertices_valid && !same_attrs) {
            same_attrs = true;
            for (unsigned n = 0; same_attrs && n < 16; ++n) {
                const auto &a = attrs[n];
                const auto &b = bound_attributes[n];
                same_attrs = a.bufferId == b.bufferId && a.isFixed == b.isFixed &&
                             a.offset == b.offset && a.size == b.size && a.type == b.type &&
                             a.isBgra == b.isBgra;
            }
        }
        bool same_streams = vertices_valid && count == bound_stream_count;
        bool same_buffers = same_streams;
        if (same_streams && !same_layout)
            same_streams = !std::memcmp(streams, bound_streams.data(), count * sizeof(*streams));
        for (unsigned n = 0; n < count; ++n) {
            same_buffers &= buffers[n].addr == bound_buffers[n].addr &&
                            buffers[n].size == bound_buffers[n].size;
        }
        if (!same_attrs) {
            dkCmdBufBindVtxAttribState(commands, attrs, 16);
            if (metrics)
                ++metric_vertex_binds;
            std::copy_n(attrs, 16, bound_attributes.begin());
        }
        if (!same_streams) {
            dkCmdBufBindVtxBufferState(commands, streams, count);
            if (metrics)
                ++metric_vertex_binds;
            std::copy_n(streams, count, bound_streams.begin());
        }
        if (!same_buffers) {
            dkCmdBufBindVtxBuffers(commands, 0, buffers, count);
            if (metrics)
                ++metric_vertex_binds;
            std::copy_n(buffers, count, bound_buffers.begin());
        }
        bound_stream_count = count;
        bound_layout_token = layout.binding_token;
        vertices_valid = true;
    }
    void bind_uniform(unsigned key, DkStage stage, unsigned slot, std::uint32_t offset,
                      std::size_t size) {
        bind_uniform_at(key, stage, slot, address(offset), size);
    }
    void bind_uniform_at(unsigned key, DkStage stage, unsigned slot, DkGpuAddr addr,
                         std::size_t size) {
        auto &bound = bound_uniforms[key];
        if (bound.address != addr || bound.size != size) {
            dkCmdBufBindUniformBuffer(commands, stage, slot, addr, size);
            bound = {addr, size};
        }
    }
    void bind_storage(unsigned key, DkStage stage, unsigned slot, std::uint32_t offset,
                      std::size_t size) {
        const auto addr = address(offset);
        auto &bound = bound_storage[key];
        if (bound.address != addr || bound.size != size) {
            dkCmdBufBindStorageBuffer(commands, stage, slot, addr, std::uint32_t(size));
            bound = {addr, size};
        }
    }
    void image_barrier(std::uint32_t invalidate = 0) {
        dkCmdBufBarrier(commands, copy_pending ? DkBarrier_Full : DkBarrier_Primitives, invalidate);
        copy_pending = false;
    }
    void texture_read_barrier(bool vertex) {
        if (copy_pending || vertex || full_texture_barrier)
            image_barrier(DkInvalidateFlags_Image);
        else
            dkCmdBufBarrier(commands, DkBarrier_Fragments, DkInvalidateFlags_Image);
    }
    void invalidate_cpu_writes() {
        if (cpu_l2_dirty) {
            dkCmdBufBarrier(commands, DkBarrier_None, DkInvalidateFlags_L2Cache);
            cpu_l2_dirty = false;
            pushed_count = 0;
        }
    }
    void capture_images(const DkImageView &swap) {
        if (!capture)
            return;
        const auto frame = ++capture_frame;
        if (capture_target ? frame != capture_target
                           : frame != 120 && frame != 1200 && frame != 3600)
            return;
        if (backbuffer_format != 21 && backbuffer_format != 22 && backbuffer_format != 32 &&
            backbuffer_format != 33)
            return;
        const char *root = os_getenv("RECOMP_RESOURCES_DIR");
        const auto bytes64 = std::uint64_t(width) * height * 4;
        if (!root || !*root || !bytes64 || bytes64 > 64u * 1024u * 1024u)
            return;
        const auto bytes = std::uint32_t(bytes64);
        const auto stride = aligned(bytes, 256);
        auto memory = block(device, stride * (direct_present ? 1 : 2),
                            DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
        if (!memory) {
            std::fprintf(stderr, "[deko3d-capture] allocation failed\n");
            return;
        }
        DkImageRect rect{0, 0, 0, width, height, 1};
        const auto base = dkMemBlockGetGpuAddr(memory);
        DkCopyBuf first{base, 0, 0}, second{base + stride, 0, 0};
        image_barrier();
        if (direct_present) {
            dkCmdBufCopyImageToBuffer(commands, &swap, &rect, &first, 0);
        } else {
            dkCmdBufCopyImageToBuffer(commands, &backbuffer->view, &rect, &first, 0);
            dkCmdBufCopyImageToBuffer(commands, &swap, &rect, &second, 0);
        }
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        pending = true;
        submit();
        dkQueueWaitIdle(queue);
        const auto *pixels = static_cast<const std::uint8_t *>(dkMemBlockGetCpuAddr(memory));
        const auto *scanout = direct_present ? pixels : pixels + stride;
        const bool bgra = !direct_present && (backbuffer_format == 21 || backbuffer_format == 22);
        std::uint64_t differences = 0, nonblack = 0, chromatic = 0;
        for (std::uint32_t p = 0; p < bytes; p += 4) {
            const auto r = pixels[p + (bgra ? 2 : 0)], g = pixels[p + 1],
                       b = pixels[p + (bgra ? 0 : 2)];
            nonblack += r != 0 || g != 0 || b != 0;
            chromatic += r != g || g != b;
            if (pixels[p + (bgra ? 2 : 0)] != scanout[p] || pixels[p + 1] != scanout[p + 1] ||
                pixels[p + (bgra ? 0 : 2)] != scanout[p + 2])
                ++differences;
        }
        auto save = [&](const char *name, const std::uint8_t *src, bool source_bgra) {
            const auto path = std::string(root) + "/deko-frame-" + std::to_string(capture_session) +
                              "-" + std::to_string(frame) + "-" + name + ".bmp";
            auto *file = std::fopen(path.c_str(), "wb");
            if (!file)
                return false;
            std::array<std::uint8_t, 54> header{};
            header[0] = 'B';
            header[1] = 'M';
            auto put = [&](unsigned offset, std::uint32_t value, unsigned size) {
                for (unsigned n = 0; n < size; ++n)
                    header[offset + n] = std::uint8_t(value >> (8 * n));
            };
            put(2, 54 + bytes, 4);
            put(10, 54, 4);
            put(14, 40, 4);
            put(18, width, 4);
            put(22, 0u - height, 4);
            put(26, 1, 2);
            put(28, 32, 2);
            put(34, bytes, 4);
            bool ok = std::fwrite(header.data(), 1, header.size(), file) == header.size();
            std::vector<std::uint8_t> row(std::size_t(width) * 4);
            for (std::uint32_t y = 0; ok && y < height; ++y) {
                for (std::uint32_t x = 0; x < width; ++x) {
                    const auto *p = src + (std::size_t(y) * width + x) * 4;
                    row[x * 4] = p[source_bgra ? 0 : 2];
                    row[x * 4 + 1] = p[1];
                    row[x * 4 + 2] = p[source_bgra ? 2 : 0];
                    row[x * 4 + 3] = 255;
                }
                ok = std::fwrite(row.data(), 1, row.size(), file) == row.size();
            }
            return std::fclose(file) == 0 && ok;
        };
        const bool saved_back = !direct_present && save("backbuffer", pixels, bgra);
        const bool saved_swap = save("swap", scanout, false);
        std::fprintf(stderr,
                     "[deko3d-capture] frame=%llu direct=%d rgb_differences=%llu/%u nonblack=%llu "
                     "chromatic=%llu saved=%d/%d\n",
                     (unsigned long long)frame, int(direct_present),
                     (unsigned long long)differences, width * height, (unsigned long long)nonblack,
                     (unsigned long long)chromatic, int(saved_back), int(saved_swap));
        dkMemBlockDestroy(memory);
    }
    void submit() {
        GpuCall call(*this, "submit");
        if (cached_uploads) {
            upload_visibility.publish(data_offset, [&](std::uint32_t start, std::uint32_t size) {
                armDCacheClean(data_cpu_base + start, size);
                if (metrics)
                    metric_clean_bytes += size;
            });
        }
        if (copy_pending) {
            dkCmdBufBarrier(commands, DkBarrier_Full, 0);
            copy_pending = false;
        }
        dkQueueSubmitCommands(queue, dkCmdBufFinishList(commands));
        ++submission_serial;
        ++batch_submissions;
        pending = false;
        cpu_l2_dirty = true;
    }
    void finish_query(QueryRun &run) {
        dkCmdBufSignalFence(commands, &run.fence, true);
        run.serial = submission_serial;
        run.recording = false;
        run.ended = true;
        pending = true;
    }
    bool query_complete(QueryRun &run) {
        return run.ended && run.serial < submission_serial &&
               dkFenceWait(&run.fence, 0) == DkResult_Success;
    }
    bool allocate_query_slot(QueryRun &run) {
        QueryPage *page = nullptr;
        for (auto &candidate : query_pages)
            if (candidate->available) {
                page = candidate.get();
                break;
            }
        if (!page) {
            auto candidate = std::make_unique<QueryPage>();
            candidate->memory = block(device, query_page_slots * query_slot_size,
                                      DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
            if (!candidate->memory)
                return false;
            page = candidate.get();
            query_pages.push_back(std::move(candidate));
        }
        run.page = page;
        run.slot = page->slots[--page->available];
        return true;
    }
    void collect_queries() {
        retired_queries.erase(std::remove_if(retired_queries.begin(), retired_queries.end(),
                                             [&](const auto &run) { return query_complete(*run); }),
                              retired_queries.end());
        bool spare = false;
        query_pages.erase(std::remove_if(query_pages.begin(), query_pages.end(),
                                         [&](const auto &page) {
                                             if (page->available != query_page_slots)
                                                 return false;
                                             if (spare)
                                                 return true;
                                             spare = true;
                                             return false;
                                         }),
                          query_pages.end());
    }
    void retire_query(std::uint32_t handle) {
        auto it = queries.find(handle);
        if (it == queries.end())
            return;
        auto &run = *it->second;
        if (run.recording) {
            active_query = 0;
            finish_query(run);
        }
        if (!query_complete(run))
            retired_queries.push_back(std::move(it->second));
        queries.erase(it);
    }
    bool issue_query(std::uint32_t handle, std::uint32_t kind, std::uint32_t flags,
                     std::string &error) {
        if (metrics)
            ++metric_query_issues;
        collect_queries();
        if ((kind != 8 && kind != 9) || (kind == 8 && flags != 1) ||
            (kind == 9 && flags != 1 && flags != 2)) {
            error = "invalid deko3d query type or flags";
            return false;
        }
        if (kind == 9 && flags == 1) {
            auto it = queries.find(handle);
            if (active_query != handle || it == queries.end() || !it->second->recording) {
                error = "deko3d occlusion query is not active";
                return false;
            }
            auto &run = *it->second;
            dkCmdBufReportCounter(commands, DkCounter_SamplesPassed, run.report_address() + 16);
            finish_query(run);
            active_query = 0;
            return true;
        }
        if (kind == 9 && active_query) {
            error = "another deko3d occlusion query is active";
            return false;
        }
        auto run = std::make_unique<QueryRun>();
        if (kind == 9 && !allocate_query_slot(*run)) {
            error = "deko3d query allocation failed";
            return false;
        }
        retire_query(handle);
        auto &record = *queries.emplace(handle, std::move(run)).first->second;
        if (kind == 9) {
            dkCmdBufReportCounter(commands, DkCounter_SamplesPassed, record.report_address());
            record.recording = true;
            active_query = handle;
            pending = true;
        } else {
            finish_query(record);
        }
        return true;
    }
    void reset_batch() {
        if (pending)
            submit();
        if (metrics)
            ++metric_waits;
        measure_wait([&] {
            GpuCall call(*this, "queue-wait-idle");
            dkQueueWaitIdle(queue);
        });
        for (unsigned n = 0; n < buffer_pins.size(); ++n)
            release_buffer_pins(n);
        for (unsigned n = 0; n < retired_images.size(); ++n) {
            release_retired_images(n);
            release_retired_jit(n);
        }
        fenced = {};
        dkCmdBufClear(commands);
        dkCmdBufAddMemory(commands, command_memory, 0, command_size);
        for (unsigned n = 0; n < command_overflow.size(); ++n)
            release_command_overflow(n);
        batch_submissions = 0;
        data_offset = 0;
        upload_visibility.reset();
        bisect_bytes_mark = 0;
        bisect_chunk_draws = 0;
        cpu_l2_dirty = true;
        draws = 0;
        uploads.clear();
        window_uploads.clear();
        shader_uploads.clear();
        for (auto &entry : constant_uploads)
            entry.size = 0;
        arena_constant_cache.reset();
        for (auto &entry : large_constant_uploads)
            entry.size = 0;
        for (auto &entry : sparse_constant_uploads)
            entry.program = nullptr;
        constants_valid = states_valid = {};
        pushed_count = 0;
        default_attribute_valid = false;
        invalidate_bindings();
        raster_gpu_valid = false;
        uploaded_blend_count = 0;
    }
    void rotate_batch() {
        if (pending)
            submit();
        slot_draws[batch_slot] = draws;
        slot_bytes[batch_slot] = data_offset;
        slot_submissions[batch_slot] = batch_submissions;
        dkQueueSignalFence(queue, &fences[batch_slot], true);
        dkQueueFlush(queue);
        fenced[batch_slot] = true;
        batch_slot ^= 1u;
        if (fenced[batch_slot]) {
            if (metrics)
                ++metric_waits;
            measure_wait([&] {
                GpuCall call(*this, "fence-wait");
                constexpr std::int64_t slice_ns = 1000000000ll;
                unsigned seconds = 0;
                for (;;) {
                    const auto result = dkFenceWait(&fences[batch_slot], slice_ns);
                    if (result == DkResult_Success)
                        break;
                    const bool err = dkQueueIsInErrorState(queue);
                    if (result != DkResult_Timeout) {
                        std::fprintf(stderr,
                                     "[deko3d] fence-wait error=%d err_state=%d slot=%u frame=%llu "
                                     "wait_draws=%u wait_bytes=%u wait_subs=%u\n",
                                     int(result), int(err), batch_slot,
                                     (unsigned long long)(present_count + 1),
                                     slot_draws[batch_slot], slot_bytes[batch_slot],
                                     slot_submissions[batch_slot]);
                        if (!err)
                            dkQueueWaitIdle(queue);
                        break;
                    }
                    ++seconds;
                    if (err || seconds == 1 || seconds == 3 || seconds % 5 == 0) {
                        std::fprintf(
                            stderr,
                            "[deko3d] fence-wait timeout %us err_state=%d slot=%u "
                            "frame=%llu wait_draws=%u wait_bytes=%u wait_subs=%u "
                            "prev_draws=%u prev_bytes=%u prev_subs=%u\n",
                            seconds, int(err), batch_slot, (unsigned long long)(present_count + 1),
                            slot_draws[batch_slot], slot_bytes[batch_slot],
                            slot_submissions[batch_slot], slot_draws[batch_slot ^ 1u],
                            slot_bytes[batch_slot ^ 1u], slot_submissions[batch_slot ^ 1u]);
                        if (seconds == 1)
                            dump_bisect_ring(batch_slot);
                        std::fflush(stderr);
                    }
                    if (err)
                        break;
                }
            });
            fenced[batch_slot] = false;
        }
        release_buffer_pins(batch_slot);
        release_retired_images(batch_slot);
        release_retired_jit(batch_slot);
        command_memory = command_blocks[batch_slot];
        data = data_blocks[batch_slot];
        data_gpu_base = dkMemBlockGetGpuAddr(data);
        data_cpu_base = static_cast<std::uint8_t *>(dkMemBlockGetCpuAddr(data));
        dkCmdBufClear(commands);
        dkCmdBufAddMemory(commands, command_memory, 0, command_size);
        release_command_overflow(batch_slot);
        batch_submissions = 0;
        data_offset = 0;
        upload_visibility.reset();
        bisect_bytes_mark = 0;
        bisect_chunk_draws = 0;
        cpu_l2_dirty = true;
        draws = 0;
        uploads.clear();
        window_uploads.clear();
        shader_uploads.clear();
        for (auto &entry : constant_uploads)
            entry.size = 0;
        arena_constant_cache.reset();
        for (auto &entry : large_constant_uploads)
            entry.size = 0;
        for (auto &entry : sparse_constant_uploads)
            entry.program = nullptr;
        constants_valid = states_valid = {};
        pushed_count = 0;
        default_attribute_valid = false;
        invalidate_bindings();
        raster_gpu_valid = false;
        uploaded_blend_count = 0;
    }
    void discard_image(std::map<std::uint32_t, std::unique_ptr<Image>>::iterator it) {
        ++image_discards;
        prepared_textures = {};
        retired_image_bytes[batch_slot] += it->second->allocation_size;
        retired_images[batch_slot].push_back(std::move(it->second));
        images.erase(it);
        targets_valid = false;
        resolved_targets.valid = false;
        if (retired_image_bytes[batch_slot] >= 64u * 1024u * 1024u ||
            retired_images[batch_slot].size() >= 256)
            rotate_batch();
    }
    // Runs between frames, when no draw holds an image pointer.
    void trim_images() {
        const auto now = os_monotonic_ns();
        for (auto &binding : texture_bindings)
            if (binding.image)
                binding.image->last_used_ns = frame_ns;
        frame_ns = now;
        const bool pressure = switch_memory_pressure();
        // Measuring walks the whole heap with the allocator locked, about 48 ms on hardware.
        // Far from the limit, wait as long as a loss of 16 MiB per second would allow.
        const std::uint64_t spare = heap_free > host_heap_low ? heap_free - host_heap_low : 0;
        const bool urgent = pressure && !heap_pressure_seen;
        heap_pressure_seen = pressure;
        const std::uint64_t seconds =
            pressure ? 1 : std::clamp<std::uint64_t>(spare / (16u * 1024 * 1024), 3, 30);
        if (!urgent && heap_checked_ns && now - heap_checked_ns < seconds * 1000000000ull)
            return;
        heap_checked_ns = now;
        heap_free = switch_memory_free();
        if (heap_free >= host_heap_low && !pressure)
            return;
        const auto wanted = host_heap_high > heap_free ? host_heap_high - heap_free : 0;
        const std::uint64_t idle_ns =
            pressure || heap_free < host_heap_low / 2 ? 2000000000ull : 10000000000ull;
        std::vector<std::pair<std::uint64_t, std::uint32_t>> idle;
        for (const auto &[id, image] : images)
            if (image->restorable && now - image->last_used_ns >= idle_ns)
                idle.push_back({image->last_used_ns, id});
        std::sort(idle.begin(), idle.end());
        std::size_t dropped = 0, count = 0;
        for (const auto &[used, id] : idle) {
            if (dropped >= wanted)
                break;
            const auto it = images.find(id);
            for (auto &binding : texture_bindings)
                if (binding.resource == id)
                    binding = {};
            dropped += it->second->allocation_size;
            ++count;
            discard_image(it);
        }
        if (count) {
            // Both batches must pass their fences before the memory is free.
            rotate_batch();
            rotate_batch();
        }
        evicted_images += count;
        if (pressure && heap_free >= host_heap_low) {
            switch_memory_rearm();
            heap_pressure_seen = switch_memory_pressure();
        }
        if (count || pressure)
            std::fprintf(stderr,
                         "[deko3d-memory] dropped=%zu images, %zu MiB idle textures, "
                         "heap_free_before=%zu MiB pressure=%d\n",
                         count, dropped >> 20, heap_free >> 20, pressure ? 1 : 0);
    }
    void start_texture_check() {
        using namespace d3d9_gl;
        auto &check = texture_check;
        if (!check.enabled || !check.levels.empty() || images.empty() ||
            frame_ns - check.started_ns < 50000000ull)
            return;
        if (!check.memory) {
            check.memory = block(device, TextureCheck::capacity,
                                 DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuUncached);
            if (!check.memory) {
                check.enabled = false;
                return;
            }
        }
        check.started_ns = frame_ns;
        auto it = images.upper_bound(check.next);
        if (it == images.end()) {
            it = images.begin();
            ++check.rounds;
        }
        std::uint32_t used = 0;
        for (unsigned visited = 0; it != images.end() && visited < 64; ++it, ++visited) {
            const auto &image = *it->second;
            const auto format = image.source_format;
            const auto first = check.levels.size();
            const auto start = used;
            const bool cube = image.type == DkImageType_Cubemap;
            const auto mips = std::uint32_t(image.uploaded.size() / (cube ? 6 : 1));
            bool full = false;
            for (std::uint32_t n = 0; image.restorable && !full && n < image.uploaded.size(); ++n) {
                const auto &upload = image.uploaded[n];
                const auto &shape = upload.shape;
                TextureUpload plan;
                auto bytes = upload.bytes.lock();
                if (!bytes || format == 61 || format == 62 || packed_color_upload(format) ||
                    !describe_deko_upload(format, shape.width, shape.height, shape.row_pitch, plan))
                    continue;
                const auto size = plan.row_bytes * plan.rows * shape.depth;
                if (size > TextureCheck::capacity)
                    continue;
                const auto offset = aligned(used, 256);
                full = offset > TextureCheck::capacity || size > TextureCheck::capacity - offset;
                if (full)
                    break;
                used = offset + std::uint32_t(size);
                check.levels.push_back({std::move(bytes), it->first, n, offset, shape.depth,
                                        plan.rows, plan.row_bytes, shape.row_pitch,
                                        shape.slice_pitch});
            }
            if (full && start) {
                check.levels.resize(first);
                break;
            }
            check.next = it->first;
            if (first == check.levels.size())
                continue;
            if (!first)
                image_barrier();
            for (auto n = first; n < check.levels.size(); ++n) {
                const auto &level = check.levels[n];
                const auto &shape = image.uploaded[level.index].shape;
                DkImageView view = image.view;
                view.mipLevelOffset = std::uint8_t(level.index % mips);
                view.mipLevelCount = 1;
                if (cube) {
                    view.type = DkImageType_2DArray;
                    view.layerOffset = std::uint16_t(level.index / mips);
                    view.layerCount = 1;
                }
                DkImageRect rect{0, 0, 0, shape.width, shape.height, shape.depth};
                DkCopyBuf target{dkMemBlockGetGpuAddr(check.memory) + level.offset, 0, 0};
                dkCmdBufCopyImageToBuffer(commands, &view, &rect, &target, 0);
            }
            if (full)
                break;
        }
        if (check.levels.empty())
            return;
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkCmdBufSignalFence(commands, &check.fence, true);
        check.serial = submission_serial;
        pending = true;
    }
    void finish_texture_check() {
        auto &check = texture_check;
        if (check.levels.empty() || check.serial >= submission_serial ||
            dkFenceWait(&check.fence, 0) != DkResult_Success)
            return;
        auto *data = static_cast<std::uint8_t *>(dkMemBlockGetCpuAddr(check.memory));
        armDCacheFlush(data, TextureCheck::capacity);
        std::uint32_t last = 0;
        std::set<std::uint32_t> broken;
        for (const auto &level : check.levels) {
            check.images += level.id != last;
            last = level.id;
            std::size_t wrong = 0, first = 0, blank = 0;
            for (std::uint32_t z = 0; z < level.depth; ++z)
                for (std::size_t y = 0; y < level.rows; ++y) {
                    const auto row = z * level.rows + y;
                    const auto *want =
                        level.bytes->data() + z * level.slice_pitch + y * level.row_pitch;
                    const auto *got = data + level.offset + row * level.row_bytes;
                    if (!std::memcmp(want, got, level.row_bytes))
                        continue;
                    if (!wrong++)
                        first = row;
                    blank += std::all_of(got, got + level.row_bytes, [](auto v) { return !v; });
                }
            check.bytes += level.rows * level.row_bytes * level.depth;
            if (!wrong)
                continue;
            broken.insert(level.id);
            if (++check.wrong > 64)
                continue;
            const auto found = images.find(level.id);
            std::fprintf(stderr,
                         "[deko3d-check] image %u differs: level=%u format=%u rows=%zu/%zu "
                         "first=%zu blank=%zu row_bytes=%zu gpu=%llx\n",
                         level.id, level.index,
                         found != images.end() ? found->second->source_format : 0u, wrong,
                         level.rows * level.depth, first, blank, level.row_bytes,
                         found != images.end()
                             ? (unsigned long long)dkImageGetGpuAddr(&found->second->image)
                             : 0ull);
        }
        check.levels.clear();
        for (const auto id : broken) {
            const auto it = images.find(id);
            if (it == images.end() || ++check.repairs[id] > 3)
                continue;
            for (auto &binding : texture_bindings)
                if (binding.resource == id)
                    binding = {};
            discard_image(it);
        }
        if (frame_ns - check.reported_ns >= 30000000000ull) {
            check.reported_ns = frame_ns;
            std::fprintf(stderr, "[deko3d-check] rounds=%zu images=%zu mib=%zu wrong_levels=%zu\n",
                         check.rounds, check.images, check.bytes >> 20, check.wrong);
        }
    }
    void mark_image_rendered(Image *image) {
        if (image && !image->rendered) {
            image->rendered = true;
            ++image_write_epoch;
        }
    }
    void mark_rendered(std::uint32_t resource) {
        const auto it = images.find(resource);
        if (it != images.end())
            mark_image_rendered(it->second.get());
    }
    bool reserve(std::size_t size, std::uint32_t alignment, std::uint32_t &offset) {
        if (size > data_size)
            return false;
        auto start = aligned(data_offset, alignment);
        if (start > data_size || size > data_size - start)
            return false;
        offset = start;
        data_offset = start + std::uint32_t(size);
        if (metrics)
            metric_bytes += size;
        return true;
    }
    bool upload(const void *src, std::size_t size, std::uint32_t alignment, std::uint32_t &offset) {
        if (!src || !size || !reserve(size, std::max(alignment, 256u), offset))
            return false;
        std::memcpy(data_cpu_base + offset, src, size);
        return true;
    }
    bool upload_blend_palette(const d3d9_gl::NativeDeviceState &device, unsigned count,
                              std::string &error) {
        const auto revision = device.snapshot().transform_revision;
        if (blend_owner != &device || blend_revision != revision || blend_count < count) {
            if (!blend_palette)
                blend_palette = std::make_unique<std::array<BlendMatrix, 256>>();
            Matrix view{}, projection{};
            if (!device.get_transform(2, view) || !device.get_transform(3, projection)) {
                error = "missing vertex blend view or projection";
                return false;
            }
            for (unsigned n = 0; n < count; ++n) {
                Matrix world{};
                if (!device.get_transform(256 + n, world)) {
                    error = "missing vertex blend matrix";
                    return false;
                }
                auto &entry = (*blend_palette)[n];
                entry.camera = multiply(world, view);
                entry.clip = multiply(entry.camera, projection);
                normal_matrix(entry.camera, entry.normal.data(), false);
            }
            blend_owner = &device;
            blend_revision = revision;
            blend_count = count;
            uploaded_blend_count = 0;
        }
        if (uploaded_blend_revision != revision || uploaded_blend_count < count) {
            if (!upload(blend_palette->data(), count * sizeof(BlendMatrix), 256, blend_offset)) {
                error = "deko3d vertex blend palette upload exhausted";
                return false;
            }
            shader_data_dirty |= conservative_shader_flush;
            uploaded_blend_revision = revision;
            uploaded_blend_count = count;
        }
        return true;
    }
    bool upload_shader(const ShaderProgram &shader, std::uint32_t &offset) {
        if (shader.words.empty())
            return false;
        auto found = shader_uploads.find(&shader);
        if (found != shader_uploads.end()) {
            offset = found->second;
            return true;
        }
        if (!upload(shader.words.data(), shader.words.size() * sizeof(Word), 256, offset))
            return false;
        shader_data_dirty |= conservative_shader_flush;
        shader_uploads.emplace(&shader, offset);
        return true;
    }
    bool upload_cached_constants(const void *src, std::size_t size, std::uint32_t &offset,
                                 std::uint64_t hash_hint = 0) {
        // CPU-cached upload slices remain immutable until the batch is retired.
        // Keep only their offsets in the cache and compare against the slice.
        if (cached_uploads && use_arena_constant_cache) {
            const auto *bytes = static_cast<const std::uint8_t *>(src);
            std::uint64_t hash;
            if (size <= constant_uploads[0].bytes.size()) {
                hash = constant_data_hash(src, size);
            } else if (hash_hint) {
                hash = hash_hint;
            } else {
                hash = 14695981039346656037ull ^ size;
                const auto stride = std::max<std::size_t>(sizeof(std::uint64_t), size / 16);
                for (std::size_t pos = 0; pos + sizeof(std::uint64_t) <= size; pos += stride) {
                    std::uint64_t word;
                    std::memcpy(&word, bytes + pos, sizeof(word));
                    hash = (hash ^ word) * 1099511628211ull;
                }
                hash ^= hash >> 32;
            }
            if (auto hit = arena_constant_cache.find(hash, src, size, data_cpu_base, data_offset)) {
                offset = *hit;
                if (metrics)
                    ++metric_constant_hits;
                return true;
            }
            if (!upload(src, size, DK_UNIFORM_BUF_ALIGNMENT, offset))
                return false;
            shader_data_dirty |= conservative_shader_flush;
            arena_constant_cache.insert(hash, size, offset);
            if (metrics)
                ++metric_constant_misses;
            return true;
        }
        if (size > constant_uploads[0].bytes.size()) {
            const auto *bytes = static_cast<const std::uint8_t *>(src);
            std::uint64_t hash = hash_hint;
            if (!hash) {
                hash = 14695981039346656037ull ^ size;
                const auto stride = std::max<std::size_t>(sizeof(std::uint64_t), size / 16);
                for (std::size_t pos = 0; pos + sizeof(std::uint64_t) <= size; pos += stride) {
                    std::uint64_t word;
                    std::memcpy(&word, bytes + pos, sizeof(word));
                    hash = (hash ^ word) * 1099511628211ull;
                }
                hash ^= hash >> 32;
            }
            auto &entry = large_constant_uploads[hash & (large_constant_uploads.size() - 1)];
            if (entry.size == size && entry.hash == hash &&
                !std::memcmp(entry.bytes.data(), src, size)) {
                offset = entry.offset;
                if (metrics)
                    ++metric_constant_hits;
                return true;
            }
            if (!upload(src, size, DK_UNIFORM_BUF_ALIGNMENT, offset))
                return false;
            shader_data_dirty |= conservative_shader_flush;
            entry.bytes.assign(bytes, bytes + size);
            entry.hash = hash;
            entry.size = std::uint32_t(size);
            entry.offset = offset;
            if (metrics)
                ++metric_constant_misses;
            return true;
        }
        const auto *bytes = static_cast<const std::uint8_t *>(src);
        const auto hash = constant_data_hash(src, size);
        auto &entry = constant_uploads[hash & (constant_uploads.size() - 1)];
        if (entry.size == size && entry.hash == hash &&
            !std::memcmp(entry.bytes.data(), src, size)) {
            offset = entry.offset;
            if (metrics)
                ++metric_constant_hits;
            return true;
        }
        if (!upload(src, size, DK_UNIFORM_BUF_ALIGNMENT, offset))
            return false;
        shader_data_dirty |= conservative_shader_flush;
        entry.hash = hash;
        entry.size = std::uint32_t(size);
        entry.offset = offset;
        std::memcpy(entry.bytes.data(), src, size);
        if (metrics)
            ++metric_constant_misses;
        return true;
    }
    bool upload_sparse_constants(const ShaderProgram &program, const Constants &value,
                                 std::size_t size, std::uint64_t hash, std::uint32_t &offset) {
        const auto key = hash ^ (std::uint64_t(reinterpret_cast<std::uintptr_t>(&program)) >> 4);
        auto &entry = sparse_constant_uploads[key & (sparse_constant_uploads.size() - 1)];
        bool same = entry.program == &program && entry.hash == hash &&
                    entry.values.size() == program.float_registers.size();
        for (std::size_t n = 0; same && n < program.float_registers.size(); ++n)
            same = !std::memcmp(entry.values[n].data(),
                                value.floats.data() + program.float_registers[n] * 4, 16);
        if (same) {
            offset = entry.offset;
            if (metrics)
                ++metric_constant_hits;
            return true;
        }
        if (!reserve(size, std::max<unsigned>(DK_UNIFORM_BUF_ALIGNMENT, 256u), offset))
            return false;
        auto *dst = data_cpu_base + offset;
        entry.program = nullptr;
        entry.values.resize(program.float_registers.size());
        // Statically addressed shaders cannot read the other registers. Keep
        // their original UBO offsets while avoiding writes to unused slots.
        for (std::size_t n = 0; n < program.float_registers.size(); ++n) {
            const auto reg = program.float_registers[n];
            const auto *src = value.floats.data() + reg * 4;
            std::memcpy(dst + reg * 16, src, 16);
            std::memcpy(entry.values[n].data(), src, 16);
        }
        entry.hash = hash;
        entry.offset = offset;
        entry.program = &program;
        if (metrics) {
            ++metric_constant_misses;
            metric_sparse_bytes += program.float_registers.size() * 16;
            metric_sparse_reserved += size;
        }
        return true;
    }
    static bool sparse_constants(const ShaderProgram &program, std::size_t count) {
        return !program.ir.relative_constants && count > 64 && !program.float_registers.empty() &&
               program.float_registers.back() < count &&
               program.float_registers.size() <= count / 2;
    }
    void push_range(const float *values, std::uint32_t first, std::uint32_t end) {
        const auto offset = first * 16, size = (end - first) * 16;
        dkCmdBufPushConstants(commands, dkMemBlockGetGpuAddr(pushed_memory), pushed_registers * 16,
                              offset, size, values + first * 4);
        std::memcpy(pushed_floats.data() + first * 4, values + first * 4, size);
        if (metrics) {
            ++metric_push_ranges;
            metric_push_bytes += size;
        }
    }
    void push_floats(const Constants &value, std::uint32_t count, std::uint64_t version) {
        const auto *values = value.floats.data();
        count = std::min(count, pushed_registers);
        const auto known = std::min(count, pushed_count);
        if (metrics)
            ++metric_push_draws;
        if (known && (pushed_version != version || pushed_checked < count)) {
            auto differs = [&](std::uint32_t reg, std::uint32_t registers) {
                std::uint64_t a[2], b[2], bits = 0;
                for (std::uint32_t n = 0; n < registers; ++n) {
                    std::memcpy(a, pushed_floats.data() + (reg + n) * 4, 16);
                    std::memcpy(b, values + (reg + n) * 4, 16);
                    bits |= (a[0] ^ b[0]) | (a[1] ^ b[1]);
                }
                return bits != 0;
            };
            // Every range costs seven command words, so small gaps are sent along.
            constexpr std::uint32_t gap = 2;
            std::uint32_t first = 0, end = 0;
            for (std::uint32_t reg = 0; reg < known;) {
                if (reg % 4 == 0 && known - reg >= 4 && !differs(reg, 4)) {
                    reg += 4;
                    continue;
                }
                if (differs(reg, 1)) {
                    if (first != end && reg > end + gap) {
                        push_range(values, first, end);
                        first = reg;
                    } else if (first == end) {
                        first = reg;
                    }
                    end = reg + 1;
                }
                ++reg;
            }
            if (first != end)
                push_range(values, first, end);
        }
        if (count > known) {
            push_range(values, known, count);
            pushed_count = count;
        }
        pushed_version = version;
        pushed_checked = count;
    }
    bool upload_state(unsigned stage, const Constants &value, std::uint32_t &offset) {
        constexpr auto full_float_size = sizeof(value.floats);
        constexpr auto state_size = sizeof(Constants) - full_float_size;
        auto *last_state =
            reinterpret_cast<std::uint8_t *>(&last_constants[stage]) + full_float_size;
        const auto *state = reinterpret_cast<const std::uint8_t *>(&value) + full_float_size;
        if (!states_valid[stage] || std::memcmp(last_state, state, state_size) != 0) {
            if (!upload_cached_constants(state, state_size, state_offsets[stage]))
                return false;
            std::memcpy(last_state, state, state_size);
        }
        offset = state_offsets[stage];
        states_valid[stage] = true;
        return true;
    }
    bool upload_constants(unsigned stage, const Constants &value, std::size_t float_size,
                          std::uint32_t &offset, std::uint32_t &state_offset,
                          std::uint64_t float_version = 0, std::uint64_t float_hash = 0,
                          const ShaderProgram *program = nullptr) {
        auto &last = last_constants[stage];
        const bool sparse = program && float_hash && sparse_constants(*program, float_size / 16);
        const auto *sparse_program = sparse ? program : nullptr;
        bool changed = !constants_valid[stage] || uploaded_float_sizes[stage] < float_size ||
                       uploaded_sparse_program[stage] != sparse_program;
        if (!changed && (!float_version || uploaded_float_versions[stage] != float_version)) {
            if (sparse) {
                for (const auto reg : program->float_registers)
                    if (std::memcmp(last.floats.data() + reg * 4, value.floats.data() + reg * 4,
                                    16)) {
                        changed = true;
                        break;
                    }
            } else
                changed = std::memcmp(last.floats.data(), value.floats.data(), float_size) != 0;
        }
        if (changed) {
            if (sparse) {
                if (!upload_sparse_constants(*program, value, float_size, float_hash,
                                             constant_offsets[stage]))
                    return false;
                for (const auto reg : program->float_registers)
                    std::memcpy(last.floats.data() + reg * 4, value.floats.data() + reg * 4, 16);
            } else {
                if (!upload_cached_constants(value.floats.data(), float_size,
                                             constant_offsets[stage], float_hash))
                    return false;
                std::memcpy(last.floats.data(), value.floats.data(), float_size);
            }
            uploaded_float_sizes[stage] = float_size;
        }
        if (!upload_state(stage, value, state_offset))
            return false;
        offset = constant_offsets[stage];
        constants_valid[stage] = true;
        uploaded_float_versions[stage] = float_version;
        uploaded_sparse_program[stage] = sparse_program;
        return true;
    }
    DkGpuAddr address(std::uint32_t offset) const {
        return data_gpu_base + offset;
    }
    bool backbuffer_view(DkImageView &view, std::string &error) {
        if (!direct_present) {
            view = backbuffer->view;
            return true;
        }
        // The acquired image must remain owned until the corresponding present.
        if (direct_slot < 0) {
            const auto start = metrics ? os_monotonic_ns() : 0;
            GpuCall call(*this, "acquire-image");
            SchedRenderWait release;
            const int slot = dkQueueAcquireImage(queue, swapchain);
            if (start)
                metric_acquire_ns += os_monotonic_ns() - start;
            if (slot < 0 || slot >= 3) {
                error = "deko3d swapchain acquire failed";
                return false;
            }
            direct_slot = slot;
            dkImageViewDefaults(&direct_view, &swap_images[slot]);
            targets_valid = false;
        }
        view = direct_view;
        return true;
    }
    bool color_view(const d3d9_gl::CpuShadowResources &resources,
                    const d3d9_gl::D3d9ColorView *target, DkImageView &view, std::uint32_t &w,
                    std::uint32_t &h, std::string &error) {
        if (!target) {
            w = width;
            h = height;
            return backbuffer_view(view, error);
        }
        if (target->format == d3d9_gl::null_render_target_format) {
            error = "NULL render target has no color image";
            return false;
        }
        auto *image = resource_image(resources, target->resource_id, error);
        if (!image)
            return false;
        view = image->view;
        if (image->type == DkImageType_Cubemap)
            view.type = DkImageType_2DArray;
        view.mipLevelOffset = std::uint8_t(target->level);
        view.mipLevelCount = 1;
        view.layerOffset = std::uint16_t(target->face);
        view.layerCount = 1;
        w = std::max(1u, target->width >> target->level);
        h = std::max(1u, target->height >> target->level);
        return true;
    }
    bool make_image(Image &out, DkImageFormat format, DkImageType type, std::uint32_t w,
                    std::uint32_t h, std::uint32_t d, std::uint32_t levels, bool render,
                    bool pooled = false) {
        DkImageLayoutMaker maker;
        dkImageLayoutMakerDefaults(&maker, device);
        maker.type = type;
        maker.format = format;
        const bool compressed = format == DkImageFormat_RGBA_BC1 ||
                                format == DkImageFormat_RGBA_BC2 ||
                                format == DkImageFormat_RGBA_BC3;
        const bool color_2d = type == DkImageType_2D && !compressed &&
                              format != DkImageFormat_Z24X8 && format != DkImageFormat_Z24S8 &&
                              format != DkImageFormat_ZF32 && format != DkImageFormat_Z16;
        maker.flags = (color_2d ? DkImageFlags_Usage2DEngine : 0) |
                      (render ? DkImageFlags_UsageRender | DkImageFlags_HwCompression : 0);
        maker.dimensions[0] = w;
        maker.dimensions[1] = h;
        maker.dimensions[2] = d;
        maker.mipLevels = levels;
        // For 6 to 8 rows deko3d picks blocks of two GOBs, counts the memory for one and
        // writes past the end of the image. One GOB holds all of these rows.
        const auto rows = compressed ? (h + 3) / 4 : h;
        if (type != DkImageType_3D && rows > 5 && rows <= 8) {
            maker.flags |= DkImageFlags_CustomTileSize;
            maker.tileSize = DkTileSize_OneGob;
        }
        DkImageLayout layout;
        dkImageLayoutInitialize(&layout, &maker);
        auto size = dkImageLayoutGetSize(&layout);
        if (!size || size > UINT32_MAX)
            return false;
        constexpr unsigned flags =
            DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image | DkMemBlockFlags_ZeroFillInit;
        std::uint32_t offset = 0;
        const auto alignment = dkImageLayoutGetAlignment(&layout);
        if (pooled && size <= image_page_size && alignment && alignment <= image_page_size) {
            for (auto it = image_pages.begin(); it != image_pages.end();) {
                auto page = it->lock();
                if (!page) {
                    it = image_pages.erase(it);
                    continue;
                }
                bool reused = false;
                if (page->arena.allocate(std::uint32_t(size), alignment, offset, &reused)) {
                    out.page = std::move(page);
                    if (reused) {
                        // Retired images have passed their GPU fence. Restore the
                        // zero-initialized backing promised by a fresh allocation.
                        std::memset(static_cast<std::uint8_t *>(out.page->storage) + offset, 0,
                                    std::size_t(size));
                        dkCmdBufBarrier(commands, DkBarrier_None,
                                        DkInvalidateFlags_L2Cache | DkInvalidateFlags_Image);
                        pushed_count = 0;
                    }
                    break;
                }
                ++it;
            }
            if (!out.page) {
                // Large contiguous heap allocations can fail late in a game.
                // Try smaller pages before falling back to an individual image.
                constexpr std::uint32_t capacities[] = {image_page_size, 1024u * 1024u,
                                                        256u * 1024u};
                for (auto capacity : capacities) {
                    if (size > capacity || alignment > capacity)
                        continue;
                    auto page = std::make_shared<ImagePage>(capacity);
                    page->memory = image_block(device, capacity, flags, page->storage);
                    if (!page->memory ||
                        !page->arena.allocate(std::uint32_t(size), alignment, offset))
                        continue;
                    image_pages.push_back(page);
                    out.page = std::move(page);
                    break;
                }
            }
            if (out.page)
                out.memory = out.page->memory;
        }
        if (!out.memory)
            out.memory = image_block(device, std::uint32_t(size), flags, out.storage);
        if (!out.memory)
            return false;
        out.page_offset = offset;
        dkImageInitialize(&out.image, &layout, out.memory, offset);
        dkImageViewDefaults(&out.view, &out.image);
        out.format = format;
        out.type = type;
        out.allocation_size = size;
        return true;
    }

    // The native swapchain bypasses the OpenGL cursor overlay. Composite the
    // same host cursor with the Deko 2D engine after copying the backbuffer.
    void draw_cursor(const DkImageView &destination) {
        int x = 0, y = 0;
        if (!switch_deko_cursor_position(&x, &y))
            return;
        if (host_cursor_snapshot(&cursor_revision, &cursor)) {
            cursor_started = os_monotonic_ns();
            cursor_uploaded_step = SIZE_MAX;
        }
        if ((!cursor.visible && (cursor.handle || !host_cursor_visible())) ||
            (!cursor.handle && !host_cursor_visible()))
            return;
        std::size_t step = 0;
        const HostCursorFrame *frame = nullptr;
        if (cursor.visible && !cursor.frames.empty() && !cursor.sequence.empty() &&
            cursor.rates.size() == cursor.sequence.size()) {
            std::uint64_t total = 0;
            for (auto rate : cursor.rates)
                total += rate;
            if (total) {
                auto tick = ((os_monotonic_ns() - cursor_started) * 60 / 1000000000ull) % total;
                while (step + 1 < cursor.rates.size() && tick >= cursor.rates[step])
                    tick -= cursor.rates[step++];
            }
            if (cursor.sequence[step] < cursor.frames.size())
                frame = &cursor.frames[cursor.sequence[step]];
        }
        if (frame &&
            (frame->width <= 0 || frame->height <= 0 || frame->width > 256 || frame->height > 256 ||
             frame->pixels.size() != std::size_t(frame->width) * frame->height))
            frame = nullptr;
        const bool fallback = !frame;
        const int w = frame ? frame->width : 16, h = frame ? frame->height : 22;
        const int left = x - (frame ? frame->hot_x : 0), top = y - (frame ? frame->hot_y : 0);
        const int x0 = std::max(0, left), y0 = std::max(0, top);
        const int x1 = std::min(int(width), left + w), y1 = std::min(int(height), top + h);
        if (x1 <= x0 || y1 <= y0)
            return;
        if (!cursor_image) {
            auto image = std::make_unique<Image>();
            if (!make_image(*image, DkImageFormat_RGBA8_Unorm, DkImageType_2D, 256, 256, 1, 1,
                            false))
                return;
            cursor_image = std::move(image);
        }
        if (cursor_uploaded_step != step || cursor_uploaded_fallback != fallback) {
            std::vector<std::uint8_t> pixels(std::size_t(w) * h * 4, 0);
            for (int row = 0; row < h; ++row) {
                for (int col = 0; col < w; ++col) {
                    const auto n = std::size_t(row * w + col);
                    if (frame) {
                        const auto p = frame->pixels[n];
                        pixels[n * 4] = std::uint8_t(p >> 16);
                        pixels[n * 4 + 1] = std::uint8_t(p >> 8);
                        pixels[n * 4 + 2] = std::uint8_t(p);
                        pixels[n * 4 + 3] = std::uint8_t(p >> 24);
                    } else {
                        const int edge = std::min(row / 2 + 1, 8);
                        const bool arrow = row < 15 && col <= edge;
                        const bool stem = row >= 11 && row < 21 && col >= 4 + (row - 11) / 3 &&
                                          col <= 6 + (row - 11) / 3;
                        if (!arrow && !stem)
                            continue;
                        const bool border = col == 0 || row == 0 || (arrow && col == edge) ||
                                            (stem && (col == 4 + (row - 11) / 3 ||
                                                      col == 6 + (row - 11) / 3 || row == 20)) ||
                                            row == 14;
                        pixels[n * 4] = pixels[n * 4 + 1] = pixels[n * 4 + 2] = border ? 0 : 255;
                        pixels[n * 4 + 3] = 255;
                    }
                }
            }
            std::uint32_t offset = 0;
            if (!upload(pixels.data(), pixels.size(), 256, offset))
                return;
            cpu_l2_dirty = true;
            invalidate_cpu_writes();
            image_barrier();
            DkCopyBuf src{address(offset), 0, 0};
            DkImageRect area{0, 0, 0, std::uint32_t(w), std::uint32_t(h), 1};
            dkCmdBufCopyBufferToImage(commands, &src, &cursor_image->view, &area, 0);
            copy_pending = pending = true;
            cursor_uploaded_step = step;
            cursor_uploaded_fallback = fallback;
        }
        image_barrier();
        DkImageRect src{std::uint32_t(x0 - left), std::uint32_t(y0 - top), 0,
                        std::uint32_t(x1 - x0),   std::uint32_t(y1 - y0),  1};
        DkImageRect dst{std::uint32_t(x0), std::uint32_t(y0), 0, src.width, src.height, 1};
        dkCmdBufBlitImage(commands, &cursor_image->view, &src, &destination, &dst,
                          DkBlitFlag_ModeAlphaBlend | DkBlitFlag_FilterNearest, 0);
        pending = true;
    }
    bool init(std::uint32_t w, std::uint32_t h, std::uint32_t color, std::uint32_t depth,
              std::string &error) {
        const char *metric_flag = os_getenv("RECOMP_DEKO3D_METRICS");
        metrics = metric_flag && metric_flag[0] == '1';
        const char *check_flag = os_getenv("RECOMP_DEKO3D_TEXTURE_CHECK");
        texture_check.enabled = check_flag && check_flag[0] == '1';
        const char *cached_flag = os_getenv("RECOMP_DEKO3D_CACHED_UPLOAD");
        cached_uploads = !cached_flag || cached_flag[0] != '0';
        const char *arena_cache_flag = os_getenv("RECOMP_DEKO3D_ARENA_CONSTANT_CACHE");
        use_arena_constant_cache = !arena_cache_flag || arena_cache_flag[0] != '0';
#ifdef RECOMP_D3D9_DEKO3D_JIT
        const char *state_flag = os_getenv("RECOMP_DEKO3D_STATE_SHADERS");
        state_shaders = !state_flag || state_flag[0] != '0';
        const char *merge_flag = os_getenv("RECOMP_DEKO3D_MERGE_CONSTANTS");
        if (merge_flag && std::strcmp(merge_flag, "0"))
            merge_constants = parse_registers(merge_flag);
        if (merge_constants.size() * merged_draws_limit > merged_vectors)
            merge_constants.clear();
#endif
        const char *stage_flag = os_getenv("RECOMP_DEKO3D_STAGE_TIMING");
        stage_timing = metrics && stage_flag && stage_flag[0] == '1';
        const char *capture_flag = os_getenv("RECOMP_DEKO3D_CAPTURE");
        capture = capture_flag && capture_flag[0] == '1';
        auto load_target_frame = [&](std::uint64_t fallback) {
            std::uint64_t result = fallback;
            if (const char *root = os_getenv("RECOMP_RESOURCES_DIR")) {
                const auto path = std::string(root) + "/deko-capture-frame.txt";
                if (auto *file = std::fopen(path.c_str(), "r")) {
                    unsigned long long target = 0;
                    if (std::fscanf(file, "%llu", &target) == 1 && target > 0 && target <= 10000000)
                        result = target;
                    std::fclose(file);
                }
            }
            return result;
        };
        if (capture) {
            capture_frame = 0;
            capture_session = os_monotonic_ns();
            capture_target = load_target_frame(0);
            std::fprintf(stderr, "[deko3d-capture] target=%llu\n",
                         (unsigned long long)capture_target);
        }
        const char *trace_flag = os_getenv("RECOMP_DEKO3D_DRAW_TRACE");
        draw_trace = trace_flag && trace_flag[0] == '1';
        if (draw_trace) {
            present_count = 0;
            draw_trace_logged = 0;
            draw_trace_target = load_target_frame(150);
            std::fprintf(stderr, "[deko3d-trace] target_frame=%llu\n",
                         (unsigned long long)draw_trace_target);
            std::fflush(stderr);
        }
        const char *flush_flag = os_getenv("RECOMP_DEKO3D_CONSERVATIVE_FLUSH");
        conservative_shader_flush = flush_flag && flush_flag[0] == '1';
        const char *barrier_flag = os_getenv("RECOMP_DEKO3D_FULL_TEXTURE_BARRIER");
        full_texture_barrier = barrier_flag && barrier_flag[0] == '1';
        const char *bisect_flag = os_getenv("RECOMP_DEKO3D_BISECT");
        bisect_mode = bisect_flag && bisect_flag[0] == '2'   ? 2u
                      : bisect_flag && bisect_flag[0] == '1' ? 1u
                                                             : 0u;
        if (bisect_mode) {
            std::fprintf(stderr, "[deko3d-bisect] enabled mode=%u threshold_draws=64\n",
                         bisect_mode);
            std::fflush(stderr);
        }
#ifdef RECOMP_D3D9_DEKO3D_JIT
        const char *jit_flag = os_getenv("RECOMP_DEKO3D_JIT");
        if (jit_flag && jit_flag[0] == '1' && !jit)
            jit = std::make_unique<ShaderJit>();
        if (jit_flag && jit_flag[0] == '1') {
            const char *resources = os_getenv("RECOMP_RESOURCES_DIR");
            if (!resources || !os_directory_contains(resources, "deko-cache")) {
                std::fprintf(stderr, "[deko3d] JIT enabled but deko-cache directory missing; "
                                     "using fallback for cache misses\n");
                std::fflush(stderr);
            }
        }
#endif
        DkImageFormat cf, df;
        if (!w || !h || !image_format(color, cf) || (depth && !image_format(depth, df))) {
            error = "unsupported deko3d backbuffer format";
            return false;
        }
        width = w;
        height = h;
        backbuffer_format = color;
        DkDeviceMaker dm;
        dkDeviceMakerDefaults(&dm);
        dm.cbDebug = deko_debug;
        device = dkDeviceCreate(&dm);
        if (!device) {
            error = "dkDeviceCreate failed";
            return false;
        }
        if (metrics)
            timing_memory = block(device, 32 + (timing_pass_limit + 1) * 16,
                                  DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached |
                                      DkMemBlockFlags_ZeroFillInit);
        DkQueueMaker qm;
        dkQueueMakerDefaults(&qm, device);
        qm.flags = DkQueueFlags_Graphics;
        queue = dkQueueCreate(&qm);
        if (!queue) {
            error = "dkQueueCreate failed";
            return false;
        }
        for (unsigned n = 0; n < 2; ++n) {
            command_blocks[n] = block(device, command_size,
                                      DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
            data_blocks[n] =
                block(device, data_size,
                      (cached_uploads ? DkMemBlockFlags_CpuCached : DkMemBlockFlags_CpuUncached) |
                          DkMemBlockFlags_GpuCached);
        }
        std::fprintf(stderr, "[deko3d] upload_cpu_cached=%d\n", int(cached_uploads));
        command_memory = command_blocks[0];
        data = data_blocks[0];
        if (!command_memory || !data || !command_blocks[1] || !data_blocks[1]) {
            error = "deko3d batch allocation failed";
            return false;
        }
        data_gpu_base = dkMemBlockGetGpuAddr(data);
        data_cpu_base = static_cast<std::uint8_t *>(dkMemBlockGetCpuAddr(data));
        const auto vsize = aligned(sizeof(shaders::vsh), DK_SHADER_CODE_ALIGNMENT);
        const auto fsize = aligned(sizeof(shaders::fsh), DK_SHADER_CODE_ALIGNMENT);
        const auto dsize = aligned(sizeof(shaders::depth_fsh), DK_SHADER_CODE_ALIGNMENT);
        const auto fast_size = aligned(sizeof(shaders::fast_fsh), DK_SHADER_CODE_ALIGNMENT);
        const auto fixed_fsize = aligned(sizeof(shaders::fixed_fsh), DK_SHADER_CODE_ALIGNMENT);
        const auto fast_vsize = aligned(sizeof(shaders::fast_vsh), DK_SHADER_CODE_ALIGNMENT);
        const auto fixed_vsize = aligned(sizeof(shaders::fixed_vsh), DK_SHADER_CODE_ALIGNMENT);
        const auto blend_vsize = aligned(sizeof(shaders::blend_vsh), DK_SHADER_CODE_ALIGNMENT);
        const auto single_fsize = aligned(sizeof(shaders::single_fsh), DK_SHADER_CODE_ALIGNMENT);
        code =
            block(device,
                  vsize + fsize + dsize + fast_size + fixed_fsize + fast_vsize + fixed_vsize +
                      blend_vsize + single_fsize + DK_SHADER_CODE_UNUSABLE_SIZE,
                  DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
        descriptors = block(device, descriptor_count * sizeof(DkImageDescriptor),
                            DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
        samplers = block(device, descriptor_count * sizeof(DkSamplerDescriptor),
                         DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
        if (!command_memory || !data || !code || !descriptors || !samplers) {
            error = "deko3d memory allocation failed";
            return false;
        }
        auto *dst = static_cast<std::uint8_t *>(dkMemBlockGetCpuAddr(code));
        std::memcpy(dst, shaders::vsh, sizeof(shaders::vsh));
        std::memcpy(dst + vsize, shaders::fsh, sizeof(shaders::fsh));
        std::memcpy(dst + vsize + fsize, shaders::depth_fsh, sizeof(shaders::depth_fsh));
        std::memcpy(dst + vsize + fsize + dsize, shaders::fast_fsh, sizeof(shaders::fast_fsh));
        std::memcpy(dst + vsize + fsize + dsize + fast_size, shaders::fixed_fsh,
                    sizeof(shaders::fixed_fsh));
        std::memcpy(dst + vsize + fsize + dsize + fast_size + fixed_fsize, shaders::fast_vsh,
                    sizeof(shaders::fast_vsh));
        std::memcpy(dst + vsize + fsize + dsize + fast_size + fixed_fsize + fast_vsize,
                    shaders::fixed_vsh, sizeof(shaders::fixed_vsh));
        std::memcpy(dst + vsize + fsize + dsize + fast_size + fixed_fsize + fast_vsize +
                        fixed_vsize,
                    shaders::blend_vsh, sizeof(shaders::blend_vsh));
        const auto single_offset = vsize + fsize + dsize + fast_size + fixed_fsize + fast_vsize +
                                   fixed_vsize + blend_vsize;
        std::memcpy(dst + single_offset, shaders::single_fsh, sizeof(shaders::single_fsh));
        DkShaderMaker sm;
        dkShaderMakerDefaults(&sm, code, 0);
        dkShaderInitialize(&vertex, &sm);
        dkShaderMakerDefaults(&sm, code, vsize);
        dkShaderInitialize(&fragment, &sm);
        dkShaderMakerDefaults(&sm, code, vsize + fsize);
        dkShaderInitialize(&depth_fragment, &sm);
        dkShaderMakerDefaults(&sm, code, vsize + fsize + dsize);
        dkShaderInitialize(&fast_fragment, &sm);
        dkShaderMakerDefaults(&sm, code, vsize + fsize + dsize + fast_size);
        dkShaderInitialize(&fixed_fragment, &sm);
        dkShaderMakerDefaults(&sm, code, vsize + fsize + dsize + fast_size + fixed_fsize);
        dkShaderInitialize(&fast_vertex, &sm);
        dkShaderMakerDefaults(&sm, code,
                              vsize + fsize + dsize + fast_size + fixed_fsize + fast_vsize);
        dkShaderInitialize(&fixed_vertex_shader, &sm);
        dkShaderMakerDefaults(
            &sm, code, vsize + fsize + dsize + fast_size + fixed_fsize + fast_vsize + fixed_vsize);
        dkShaderInitialize(&blend_vertex_shader, &sm);
        dkShaderMakerDefaults(&sm, code, single_offset);
        dkShaderInitialize(&single_fragment, &sm);
        const char *push_flag = os_getenv("RECOMP_DEKO3D_PUSH_CONSTANTS");
        if (!push_flag || push_flag[0] != '0')
            pushed_memory = block(device, pushed_registers * 16,
                                  DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
        std::fprintf(stderr, "[deko3d] push_constants=%d\n", pushed_memory ? 1 : 0);
        DkCmdBufMaker cm;
        dkCmdBufMakerDefaults(&cm, device);
        cm.userData = this;
        cm.cbAddMem = add_command_memory;
        commands = dkCmdBufCreate(&cm);
        if (!commands) {
            error = "dkCmdBufCreate failed";
            return false;
        }
        dkCmdBufAddMemory(commands, command_memory, 0, command_size);
        const char *direct_flag = os_getenv("RECOMP_DEKO3D_DIRECT_PRESENT");
        direct_present = direct_flag && direct_flag[0] == '1' &&
                         (color == 21 || color == 22 || color == 32 || color == 33);
        if (!direct_present) {
            backbuffer = std::make_unique<Image>();
            if (!make_image(*backbuffer, cf, DkImageType_2D, w, h, 1, 1, true)) {
                error = "backbuffer allocation failed";
                return false;
            }
        }
        std::fprintf(stderr, "[deko3d] direct_present=%d\n", int(direct_present));
        if (depth) {
            depthbuffer = std::make_unique<Image>();
            if (!make_image(*depthbuffer, df, DkImageType_2D, w, h, 1, 1, true)) {
                error = "depth allocation failed";
                return false;
            }
        }
        DkImageLayoutMaker im;
        dkImageLayoutMakerDefaults(&im, device);
        im.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent |
                   DkImageFlags_Usage2DEngine | DkImageFlags_HwCompression;
        im.format = DkImageFormat_RGBA8_Unorm;
        im.dimensions[0] = w;
        im.dimensions[1] = h;
        DkImageLayout layout;
        dkImageLayoutInitialize(&layout, &im);
        auto size = dkImageLayoutGetSize(&layout);
        if (!size || size > UINT32_MAX / 3) {
            error = "invalid swapchain size";
            return false;
        }
        auto stride = aligned(std::uint32_t(size), dkImageLayoutGetAlignment(&layout));
        swap_memory = block(device, stride * 3, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
        if (!swap_memory) {
            error = "swapchain allocation failed";
            return false;
        }
        const DkImage *list[3];
        for (unsigned i = 0; i < 3; ++i) {
            dkImageInitialize(&swap_images[i], &layout, swap_memory, i * stride);
            list[i] = &swap_images[i];
        }
        NWindow *window = nwindowGetDefault();
        if (!nwindowIsValid(window)) {
            error = "deko3d native window is invalid";
            return false;
        }
        // deko3d 0.5 aborts on swapchain initialization failure. Detect a
        // conflicting producer before entering that API.
        if (window->slots_configured) {
            error = "deko3d native window already has buffers";
            return false;
        }
        const Result dimensions = nwindowSetDimensions(window, w, h);
        if (R_FAILED(dimensions)) {
            error =
                "deko3d native window dimensions failed: " + std::to_string(unsigned(dimensions));
            return false;
        }
        std::fprintf(stderr, "[deko3d] creating swapchain %ux%u slots=%llu connected=%d\n", w, h,
                     (unsigned long long)window->slots_configured, int(window->is_connected));
        std::fflush(stderr);
        DkSwapchainMaker sw;
        dkSwapchainMakerDefaults(&sw, device, window, list, 3);
        swapchain = dkSwapchainCreate(&sw);
        if (!swapchain) {
            error = "dkSwapchainCreate failed";
            return false;
        }
        std::fprintf(stderr, "[deko3d] swapchain created\n");
        std::fflush(stderr);
        const char *check = os_getenv("RECOMP_DEKO3D_PIPELINE_CHECK");
        if (check && check[0] == '1')
            check_pipeline();
        const char *uncapped = os_getenv("RECOMP_RENDER_UNCAPPED");
        if (uncapped && uncapped[0] == '1')
            dkSwapchainSetSwapInterval(swapchain, 0);
        // Per-draw watchdog phase tracking uses atomic stores and a clock read.
        // Keep it independent of the inexpensive frame counters for normal play.
        const char *watchdog_flag = os_getenv("RECOMP_DEKO3D_WATCHDOG");
        if (watchdog_flag && watchdog_flag[0] == '1' && !watchdog) {
            const char *resources = os_getenv("RECOMP_RESOURCES_DIR");
            if (resources && resources[0]) {
                progress_paths[0] = std::string(resources) + "/deko-progress-0.txt";
                progress_paths[1] = std::string(resources) + "/deko-progress-1.txt";
            }
            watchdog_present_ns.store(os_monotonic_ns());
            watchdog_phase.store("between-render-calls");
            watchdog_stop.store(false);
            watchdog = os_thread_create(watch_gpu, this, 0);
            if (!watchdog) {
                std::fprintf(stderr, "[deko3d] GPU watchdog thread creation failed\n");
                std::fflush(stderr);
            }
        }
        error.clear();
        return true;
    }

    std::shared_ptr<ResidentBuffer> allocate_resident_buffer(std::size_t size) {
        auto buffer = std::make_shared<ResidentBuffer>();
        if (size < resident_buffer_min) {
            const auto slice = aligned(std::uint32_t(size), resident_slice_alignment);
            std::shared_ptr<ResidentPage> selected;
            for (auto it = resident_pages.begin(); it != resident_pages.end();) {
                auto page = it->lock();
                if (!page) {
                    it = resident_pages.erase(it);
                    continue;
                }
                if (page->allocate(slice, buffer->offset)) {
                    selected = std::move(page);
                    break;
                }
                ++it;
            }
            if (!selected && resident_page_size <= resident_buffer_limit - resident_bytes) {
                auto page = std::make_shared<ResidentPage>();
                page->memory = block(device, resident_page_size,
                                     DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
                if (page->memory) {
                    page->total = &resident_bytes;
                    resident_bytes += resident_page_size;
                    page->allocate(slice, buffer->offset);
                    resident_pages.push_back(page);
                    selected = std::move(page);
                }
            }
            if (!selected)
                return {};
            buffer->memory = selected->memory;
            buffer->slice_size = slice;
            buffer->page = std::move(selected);
        } else {
            const auto allocation = aligned(std::uint32_t(size), DK_MEMBLOCK_ALIGNMENT);
            if (allocation > resident_buffer_limit - resident_bytes)
                return {};
            buffer->memory =
                block(device, allocation, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
            if (!buffer->memory)
                return {};
            buffer->total = &resident_bytes;
            buffer->size = allocation;
            resident_bytes += allocation;
        }
        buffer->gpu_address = dkMemBlockGetGpuAddr(buffer->memory) + buffer->offset;
        return buffer;
    }

    bool upload_resource(std::uint32_t id, const d3d9_gl::NativeResourceSnapshot &snapshot,
                         DkGpuAddr &gpu_address, std::string &error) {
        if (!snapshot) {
            error = "missing D3D9 buffer snapshot";
            return false;
        }
        // Dynamic buffers remain in the per-batch upload arena. Smaller
        // static buffers share GPU pages with independently pinned slices.
        const auto size = snapshot.bytes->size();
        if (!(snapshot.resource.usage & 0x200u) && size >= resident_pooled_min &&
            size <= resident_buffer_limit) {
            auto *resident = resident_buffers.find(id);
            if (resident && resident->generation != snapshot.generation) {
                resident_buffers.erase(id);
                resident = nullptr;
            }
            if (metrics && resident)
                ++metric_resident_hits;
            if (!resident) {
                if (auto buffer = allocate_resident_buffer(size)) {
                    auto *dst = static_cast<std::uint8_t *>(dkMemBlockGetCpuAddr(buffer->memory));
                    std::memcpy(dst + buffer->offset, snapshot.bytes->data(), size);
                    cpu_l2_dirty = true;
                    if (metrics) {
                        metric_bytes += size;
                        ++metric_resident_uploads;
                    }
                    resident = resident_buffers.insert(
                        id, ResidentEntry{snapshot.generation, std::move(buffer)});
                }
            }
            if (resident) {
                pin_buffer(resident->buffer);
                gpu_address = resident->buffer->gpu_address;
                return true;
            }
            if (metrics)
                ++metric_resident_fallbacks;
        }
        const auto key = upload_key(id, snapshot.generation);
        if (const auto *uploaded = uploads.find(key)) {
            gpu_address = address(*uploaded);
            return true;
        }
        std::uint32_t offset = 0;
        if (!upload(snapshot.bytes->data(), snapshot.bytes->size(), 16, offset)) {
            error = "deko3d upload arena exhausted";
            return false;
        }
        uploads.insert(key, offset);
        gpu_address = address(offset);
        return true;
    }

    bool upload_resource_window(std::uint32_t id, const d3d9_gl::NativeResourceSnapshot &snapshot,
                                BufferWindow window, DkGpuAddr &gpu_address, std::string &error) {
        if (!snapshot || window.offset > snapshot.bytes->size() || !window.size ||
            window.size > snapshot.bytes->size() - window.offset) {
            error = "invalid D3D9 buffer window";
            return false;
        }
        if (!(snapshot.resource.usage & dynamic_buffer_usage) ||
            window.size > snapshot.bytes->size() / 4 || window.size > data_size) {
            if (!upload_resource(id, snapshot, gpu_address, error))
                return false;
            gpu_address += window.offset;
            return true;
        }
        if (auto hit = window_uploads.find(id, snapshot.generation, window.offset, window.size,
                                           snapshot.bytes)) {
            gpu_address = address(*hit);
            if (metrics)
                ++metric_window_hits;
            return true;
        }
        if (const auto *full = uploads.find(upload_key(id, snapshot.generation))) {
            gpu_address = address(*full) + window.offset;
            return true;
        }
        std::uint32_t offset = 0;
        if (!upload(snapshot.bytes->data() + window.offset, window.size, 16, offset)) {
            error = "deko3d buffer window arena exhausted";
            return false;
        }
        window_uploads.insert(id, snapshot.generation, window.offset, window.size, snapshot.bytes,
                              offset);
        gpu_address = address(offset);
        if (metrics) {
            ++metric_window_uploads;
            metric_window_bytes += window.size;
        }
        return true;
    }

    Image *resource_image(const d3d9_gl::CpuShadowResources &resources, std::uint32_t id,
                          std::string &error) {
        using namespace d3d9_gl;
        NativeResourceDescriptor desc;
        if (!resources.descriptor(id, desc)) {
            error = "missing D3D9 image";
            return nullptr;
        }
        const auto generation = resources.generation(id);
        auto found = images.find(id);
        if (found != images.end() && found->second->generation == generation) {
            found->second->last_used_ns = frame_ns;
            return found->second.get();
        }
        DkImageFormat format;
        if (!image_format(desc.format, format)) {
            error = "unsupported D3D9 image format " + std::to_string(desc.format);
            return nullptr;
        }
        DkImageType type = desc.kind == NativeResourceKind::cube     ? DkImageType_Cubemap
                           : desc.kind == NativeResourceKind::volume ? DkImageType_3D
                                                                     : DkImageType_2D;
        std::unique_ptr<Image> owned;
        Image *result;
        if (found != images.end()) {
            result = found->second.get();
        } else {
            owned = std::make_unique<Image>();
            result = owned.get();
        }
        struct UploadGuard {
            Impl &owner;
            bool committed = false;
            ~UploadGuard() {
                if (!committed)
                    owner.reset_batch();
            }
        } guard{*this};
        if (owned &&
            !make_image(*result, format, type, desc.width, desc.height, desc.depth, desc.levels,
                        (desc.usage & 3u) != 0 || desc.kind == NativeResourceKind::surface, true)) {
            error = "D3D9 image allocation failed";
            return nullptr;
        }
        if (desc.format == 22 || desc.format == 33)
            result->view.swizzle[3] = DkImageSwizzle_One;
        if (desc.format == 28) {
            result->view.swizzle[0] = result->view.swizzle[1] = result->view.swizzle[2] =
                DkImageSwizzle_Zero;
            result->view.swizzle[3] = DkImageSwizzle_Red;
        }
        if (desc.format == 50 || desc.format == 51 || desc.format == 81) {
            result->view.swizzle[1] = result->view.swizzle[2] = DkImageSwizzle_Red;
            result->view.swizzle[3] = desc.format == 51 ? DkImageSwizzle_Green : DkImageSwizzle_One;
        }
        if (desc.format == 60) {
            result->view.swizzle[2] = DkImageSwizzle_One;
            result->view.swizzle[3] = DkImageSwizzle_One;
        }
        if (desc.format == 111 || desc.format == 114) {
            result->view.swizzle[1] = result->view.swizzle[2] = result->view.swizzle[3] =
                DkImageSwizzle_One;
        }
        if (desc.format == 34 || desc.format == 112 || desc.format == 115) {
            result->view.swizzle[2] = result->view.swizzle[3] = DkImageSwizzle_One;
        }
        const auto faces = type == DkImageType_Cubemap ? 6u : 1u;
        bool updating_existing = false;
        bool bisect_did_upload = false;
        std::uint32_t bisect_last_w = desc.width, bisect_last_h = desc.height,
                      bisect_last_d = desc.depth;
        result->uploaded.resize(std::size_t(faces) * desc.levels);
        result->source_format = desc.format;
        for (std::uint32_t face = 0; face < faces; ++face) {
            for (std::uint32_t level = 0; level < desc.levels; ++level) {
                auto snap = resources.texture_snapshot(id, face, level);
                if (!snap)
                    continue;
                auto &uploaded = result->uploaded[std::size_t(face) * desc.levels + level];
                if (uploaded.bytes.lock() == snap.bytes)
                    continue;
                if (!owned && !updating_existing) {
                    image_barrier();
                    pending = true;
                    updating_existing = true;
                }
                bisect_did_upload = true;
                bisect_last_w = snap.subresource.width;
                bisect_last_h = snap.subresource.height;
                bisect_last_d = snap.subresource.depth;
                TextureUpload plan;
                const auto &sub = snap.subresource;
                const bool expand_bump = desc.format == 61 || desc.format == 62;
                const bool unpack_color = packed_color_upload(desc.format);
                if (!describe_deko_upload(desc.format, sub.width, sub.height, sub.row_pitch,
                                          plan)) {
                    error = "unsupported D3D9 texture upload";
                    return nullptr;
                }
                DkImageView view = result->view;
                view.mipLevelOffset = std::uint8_t(level);
                view.mipLevelCount = 1;
                if (type == DkImageType_Cubemap) {
                    view.type = DkImageType_2DArray;
                    view.layerOffset = std::uint16_t(face);
                    view.layerCount = 1;
                }
                const std::size_t row_bytes =
                    expand_bump ? std::size_t(sub.width) * 8 : plan.row_bytes;
                if (!sub.depth || !row_bytes || row_bytes > data_size ||
                    snap.bytes->size() < plan.source_bytes ||
                    (sub.depth > 1 && sub.slice_pitch > (snap.bytes->size() - plan.source_bytes) /
                                                            (sub.depth - 1))) {
                    error = "invalid D3D9 texture upload size";
                    return nullptr;
                }
                auto upload_region = [&](std::size_t first_row, std::size_t rows,
                                         std::uint32_t first_z, std::uint32_t depth) {
                    const auto slice = row_bytes * rows;
                    std::uint32_t offset;
                    if (!reserve(slice * depth, 256, offset)) {
                        rotate_batch();
                        if (!reserve(slice * depth, 256, offset))
                            return false;
                    }
                    auto *dst = data_cpu_base + offset;
                    if (!expand_bump && !unpack_color && sub.row_pitch == plan.row_bytes) {
                        const auto *source = snap.bytes->data() +
                                             first_z * std::size_t(sub.slice_pitch) +
                                             first_row * sub.row_pitch;
                        if (depth == 1 || sub.slice_pitch == slice) {
                            std::memcpy(dst, source, slice * depth);
                        } else {
                            for (std::uint32_t z = 0; z < depth; ++z)
                                std::memcpy(dst + z * slice,
                                            source + z * std::size_t(sub.slice_pitch), slice);
                        }
                    } else {
                        for (std::uint32_t z = 0; z < depth; ++z)
                            for (std::size_t y = 0; y < rows; ++y) {
                                auto *target = dst + z * slice + y * row_bytes;
                                const auto *source = snap.bytes->data() +
                                                     (first_z + z) * std::size_t(sub.slice_pitch) +
                                                     (first_row + y) * sub.row_pitch;
                                if (expand_bump)
                                    expand_bump_row(desc.format, source, target, sub.width);
                                else if (unpack_color)
                                    unpack_color_row(desc.format, source, target, sub.width);
                                else
                                    std::memcpy(target, source, plan.row_bytes);
                            }
                    }
                    const auto row_scale = plan.compressed ? 4u : 1u;
                    const auto y = std::uint32_t(first_row * row_scale);
                    const auto height = std::min<std::size_t>(sub.height - y, rows * row_scale);
                    DkImageRect rect{0, y, first_z, sub.width, std::uint32_t(height), depth};
                    DkCopyBuf src{address(offset), 0, 0};
                    cpu_l2_dirty = true;
                    invalidate_cpu_writes();
                    dkCmdBufCopyBufferToImage(commands, &src, &view, &rect, 0);
                    pending = true;
                    copy_pending = true;
                    return true;
                };
                const bool fits = plan.rows <= data_size / row_bytes &&
                                  sub.depth <= data_size / (row_bytes * plan.rows);
                if (fits) {
                    if (!upload_region(0, plan.rows, 0, sub.depth)) {
                        error = "D3D9 texture upload arena exhausted";
                        return nullptr;
                    }
                } else {
                    const auto chunk_rows = std::max<std::size_t>(1, (data_size / 4) / row_bytes);
                    for (std::uint32_t z = 0; z < sub.depth; ++z)
                        for (std::size_t row = 0; row < plan.rows; row += chunk_rows)
                            if (!upload_region(row, std::min(chunk_rows, plan.rows - row), z, 1)) {
                                error = "D3D9 texture upload arena exhausted";
                                return nullptr;
                            }
                }
                uploaded = {snap.bytes, sub};
            }
        }
        result->generation = generation;
        result->last_used_ns = frame_ns;
        // Render targets, depth buffers and generated mips exist only on the GPU.
        result->restorable = desc.kind != NativeResourceKind::surface && !(desc.usage & 0x403u);
        // The transfer must complete before this image is sampled.
        mark_image_rendered(result);
        if (owned) {
            images.emplace(id, std::move(owned));
            // A previously unresolved target may now have an entry in images.
            if (resolved_targets.valid) {
                for (const auto &binding : resolved_targets.colors)
                    if (binding.view && binding.resource == id)
                        resolved_targets.valid = false;
                if (resolved_targets.depth.view && resolved_targets.depth.resource == id)
                    resolved_targets.valid = false;
            }
        }
        guard.committed = true;
        if (bisect_did_upload && bisect_world_active) {
            BisectOp op;
            op.kind = "tex-upload";
            op.frame = present_count + 1;
            op.frame_draw = frame_draws;
            op.batch_slot = batch_slot;
            op.batch_draws = draws;
            op.batch_bytes = data_offset;
            op.batch_subs = batch_submissions;
            op.upload_delta =
                data_offset >= bisect_bytes_mark ? data_offset - bisect_bytes_mark : 0;
            op.tex_copy_res = id;
            op.tex_copy_w = bisect_last_w;
            op.tex_copy_h = bisect_last_h;
            op.tex_copy_d = bisect_last_d;
            op.tex_copy_fmt = desc.format;
            op.cmd_overflow_count = std::uint32_t(command_overflow[batch_slot].size());
            record_bisect_op(op);
            if (bisect_mode == 1)
                bisect_fence(op);
        }
        return result;
    }

    bool targets(const d3d9_gl::NativeD3d9Device &native, std::array<DkImageView, 4> &colors,
                 std::array<const DkImageView *, 4> &ptrs, DkImageView &depth, bool &has_depth,
                 bool &has_stencil, DkImageFormat &depth_image_format, std::uint32_t &w,
                 std::uint32_t &h, std::string &error) {
        const auto &state = native.state().snapshot();
        const auto &resources = native.resources();
        auto &cached = resolved_targets;
        const auto same_binding = [](const auto &a, const auto &b) {
            return a.view == b.view && a.resource == b.resource && a.face == b.face &&
                   a.level == b.level && a.volume == b.volume;
        };
        bool same = cached.valid && cached.owner == &resources &&
                    cached.revision == resources.texture_revision();
        if (same && (cached.device != &native.state() ||
                     cached.binding_revision != state.target_binding_revision)) {
            same = same_binding(cached.depth, state.depth_stencil);
            for (unsigned i = 0; same && i < colors.size(); ++i)
                same = same_binding(cached.colors[i], state.render_targets[i]);
        }
        if (same) {
            cached.device = &native.state();
            cached.binding_revision = state.target_binding_revision;
            w = cached.width;
            h = cached.height;
            has_depth = cached.has_depth;
            has_stencil = cached.has_stencil;
            depth_image_format = cached.depth_format;
            depth = cached.depth_view;
            for (unsigned i = 0; i < colors.size(); ++i) {
                ptrs[i] = cached.present[i] ? &cached.views[i] : nullptr;
            }
            return true;
        }
        cached.valid = false;
        cached.bound = false;
        cached.color_images = {};
        cached.depth_image = nullptr;
        w = width;
        h = height;
        has_depth = false;
        has_stencil = false;
        depth_image_format = DkImageFormat_None;
        for (unsigned i = 0; i < 4; ++i) {
            const auto &binding = state.render_targets[i];
            if (i && !binding.view) {
                ptrs[i] = nullptr;
                continue;
            }
            if (binding.view) {
                d3d9_gl::NativeResourceDescriptor desc;
                if (!native.resources().descriptor(binding.resource, desc)) {
                    error = "missing deko3d render target descriptor";
                    return false;
                }
                if (!i) {
                    w = std::max(1u, desc.width >> binding.level);
                    h = std::max(1u, desc.height >> binding.level);
                } else if (w != std::max(1u, desc.width >> binding.level) ||
                           h != std::max(1u, desc.height >> binding.level)) {
                    error = "deko3d render target dimensions do not match";
                    return false;
                }
                if (desc.format == d3d9_gl::null_render_target_format) {
                    ptrs[i] = nullptr;
                    continue;
                }
            }
            if (binding.view) {
                Image *image = resource_image(native.resources(), binding.resource, error);
                if (!image)
                    return false;
                cached.color_images[i] = image;
                colors[i] = image->view;
                if (image->type == DkImageType_Cubemap)
                    colors[i].type = DkImageType_2DArray;
                colors[i].mipLevelOffset = std::uint8_t(binding.level);
                colors[i].mipLevelCount = 1;
                colors[i].layerOffset = std::uint16_t(binding.face);
                colors[i].layerCount = 1;
            } else if (!backbuffer_view(colors[i], error))
                return false;
            ptrs[i] = &colors[i];
        }
        unsigned color_count = unsigned(ptrs.size());
        while (color_count && !ptrs[color_count - 1])
            --color_count;
        for (unsigned i = 0; i < color_count; ++i) {
            if (ptrs[i])
                continue;
            if (empty_width != w || empty_height != h) {
                reset_batch();
                for (auto &target : empty_targets)
                    target.reset();
                empty_width = w;
                empty_height = h;
            }
            if (!empty_targets[i]) {
                auto target = std::make_unique<Image>();
                if (!make_image(*target, DkImageFormat_RGBA8_Unorm, DkImageType_2D, w, h, 1, 1,
                                true)) {
                    error = "deko3d empty render target allocation failed";
                    return false;
                }
                empty_targets[i] = std::move(target);
            }
        }
        const auto &binding = state.depth_stencil;
        Image *image = binding.view == d3d9_gl::native_implicit_depth_descriptor_id
                           ? depthbuffer.get()
                       : binding.view ? resource_image(native.resources(), binding.resource, error)
                                      : nullptr;
        if (image) {
            if (binding.view && binding.view != d3d9_gl::native_implicit_depth_descriptor_id)
                cached.depth_image = image;
            depth = image->view;
            has_depth = true;
            has_stencil = image->format == DkImageFormat_Z24S8;
            depth_image_format = image->format;
            if (binding.view && binding.view != d3d9_gl::native_implicit_depth_descriptor_id) {
                if (image->type == DkImageType_Cubemap)
                    depth.type = DkImageType_2DArray;
                depth.mipLevelOffset = std::uint8_t(binding.level);
                depth.mipLevelCount = 1;
                depth.layerOffset = std::uint16_t(binding.face);
                depth.layerCount = 1;
            }
        } else if (binding.view && binding.view != d3d9_gl::native_implicit_depth_descriptor_id)
            return false;
        cached.owner = &resources;
        cached.device = &native.state();
        cached.revision = resources.texture_revision();
        cached.binding_revision = state.target_binding_revision;
        cached.colors = state.render_targets;
        cached.depth = state.depth_stencil;
        for (unsigned i = 0; i < colors.size(); ++i) {
            if (cached.colors[i].view && !cached.color_images[i]) {
                const auto it = images.find(cached.colors[i].resource);
                if (it != images.end())
                    cached.color_images[i] = it->second.get();
            }
            cached.present[i] = ptrs[i] != nullptr;
            if (ptrs[i]) {
                cached.views[i] = colors[i];
                ptrs[i] = &cached.views[i];
            }
        }
        if (cached.depth.view && !cached.depth_image) {
            const auto it = images.find(cached.depth.resource);
            if (it != images.end())
                cached.depth_image = it->second.get();
        }
        cached.depth_view = depth;
        cached.depth_format = depth_image_format;
        cached.width = w;
        cached.height = h;
        cached.has_depth = has_depth;
        cached.has_stencil = has_stencil;
        cached.valid = true;
        return true;
    }

#ifdef RECOMP_D3D9_DEKO3D_JIT
    void make_jit_room(std::size_t size, const ShaderProgram *protect = nullptr) {
        while (jit_count >= jit_shader_limit || jit_bytes + size > jit_code_limit) {
            auto victim = jit_gpu.end();
            for (auto it = jit_gpu.begin(); it != jit_gpu.end(); ++it) {
                if (!it->second->allocation_size || std::get<0>(it->first) == protect)
                    continue;
                if (victim == jit_gpu.end() || it->second->last_used < victim->second->last_used)
                    victim = it;
            }
            if (victim == jit_gpu.end())
                break;
            pixel_variants.reset();
            auto &gpu = *victim->second;
            for (auto &last : last_jit)
                if (last.gpu == &gpu)
                    last = {};
            for (auto &bound : bound_shaders)
                if (bound == &gpu.shader)
                    bound = nullptr;
            jit_bytes -= gpu.allocation_size;
            --jit_count;
            retired_jit_bytes[batch_slot] += gpu.allocation_size;
            retired_jit[batch_slot].push_back(std::move(victim->second));
            jit_gpu.erase(victim);
            if (retired_jit_bytes[batch_slot] >= jit_code_limit)
                rotate_batch();
        }
    }

    const DkShader *jit_shader(const ShaderProgram &program, bool pixel,
                               const ShaderProgram *protect = nullptr, bool samplers_2d = false,
                               bool simple_output = false, const PixelState *state = nullptr,
                               bool merged = false) {
        if (!jit)
            return nullptr;
        auto &last =
            last_jit[merged  ? 6
                     : state ? 5
                     : pixel ? (simple_output ? (samplers_2d ? 4 : 3) : (samplers_2d ? 2 : 1))
                             : 0];
        const auto state_key = state    ? pixel_state_key(*state) | 0x80000000u
                               : merged ? 0x40000000u
                                        : 0u;
        if (last.program != &program || last.state != state_key) {
            const auto key = std::make_tuple(&program, samplers_2d, simple_output, state_key);
            auto found = jit_gpu.find(key);
            if (found == jit_gpu.end())
                found = jit_gpu.emplace(key, std::make_unique<JitGpu>()).first;
            last = {&program, found->second.get(), state_key};
        }
        auto &gpu = *last.gpu;
        if (gpu.failed)
            return nullptr;
        if (gpu.allocation_size) {
            gpu.last_used = ++jit_clock;
            return &gpu.shader;
        }
        if (gpu.pending && gpu.polled_frame == jit_frame)
            return nullptr;
        std::vector<std::uint8_t> bytes;
        std::string error;
        auto status = jit->request(program, pixel, bytes, error, samplers_2d, simple_output, state,
                                   merged ? &merge_constants : nullptr);
        gpu.polled_frame = jit_frame;
        gpu.pending = status == ShaderJit::Status::pending;
        if (gpu.pending)
            return nullptr;
        if (status == ShaderJit::Status::unsupported) {
            gpu.failed = true;
            return nullptr;
        }
        gpu.failed = true;
        if (status == ShaderJit::Status::ready && shader_cache::valid_dksh(bytes)) {
            const auto allocation_size = aligned(
                std::uint32_t(bytes.size()) + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT);
            make_jit_room(allocation_size, protect);
            gpu.memory = block(device, allocation_size,
                               DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached |
                                   DkMemBlockFlags_Code);
            if (gpu.memory) {
                std::memcpy(dkMemBlockGetCpuAddr(gpu.memory), bytes.data(), bytes.size());
                shader_data_dirty = true;
                cpu_l2_dirty = true;
                DkShaderMaker maker;
                dkShaderMakerDefaults(&maker, gpu.memory, 0);
                dkShaderInitialize(&gpu.shader, &maker);
                gpu.failed =
                    !dkShaderIsValid(&gpu.shader) ||
                    dkShaderGetStage(&gpu.shader) != (pixel ? DkStage_Fragment : DkStage_Vertex);
                if (!gpu.failed) {
                    gpu.allocation_size = allocation_size;
                    gpu.last_used = ++jit_clock;
                    jit_bytes += allocation_size;
                    ++jit_count;
                } else {
                    dkMemBlockDestroy(gpu.memory);
                    gpu.memory = nullptr;
                }
            }
        }
        if (gpu.failed) {
            std::fprintf(stderr, "[deko3d-jit] fallback: %.512s\n",
                         error.empty() ? "invalid DKSH or allocation failed" : error.c_str());
            return nullptr;
        }
        return &gpu.shader;
    }
#endif

#ifdef RECOMP_D3D9_DEKO3D_JIT
    const MergedProgram *merged_program(const d3d9_gl::NativeDeviceState &native) {
        const auto &s = native.snapshot();
        if (merge_constants.empty() || !jit || !s.vertex_shader || bisect_mode || trace_active() ||
            std::any_of(s.streams.begin(), s.streams.end(),
                        [](const auto &stream) { return stream.frequency > 1; }))
            return nullptr;
        std::string error;
        const auto *vp = program(native, false, error);
        if (!vp || vp->fast_vertex.mode)
            return nullptr;
        if (last_merged.first != vp) {
            auto found = merged_programs.find(vp);
            if (found == merged_programs.end()) {
                MergedProgram entry;
                auto source = specialize(*vp, false, nullptr, nullptr, nullptr);
                if (specialize_vertex_merged(source, merge_constants, entry.registers))
                    for (std::size_t n = 0; n < entry.registers.size(); ++n) {
                        const auto &values = vp->ir.float_definitions;
                        if (const auto value = values.find(entry.registers[n]);
                            value != values.end())
                            entry.defined.emplace_back(n * 4, value->second);
                    }
                else
                    entry.registers.clear();
                found = merged_programs.emplace(vp, std::move(entry)).first;
            }
            last_merged = {vp, &found->second};
        }
        if (last_merged.second->registers.empty() ||
            !jit_shader(*vp, false, nullptr, false, false, nullptr, true))
            return nullptr;
        return last_merged.second;
    }

    // Shader compiled for exactly this alpha test, target count and set of
    // texture kinds. Returns null when the generic variants must be used.
    JitGpu *state_shader(const d3d9_gl::NativeDeviceState &native, const ShaderProgram &program,
                         const ShaderProgram *protect, std::uint64_t kinds, PixelState state) {
        const auto samplers = pixel_samplers(program);
        for (unsigned remaining = program.ir.sampled_slots; remaining; remaining &= remaining - 1) {
            const auto n = std::countr_zero(remaining);
            const auto kind = unsigned(kinds >> (3 * n)) & 7u;
            const auto declared = (samplers.cube >> n) & 1u     ? 1u
                                  : (samplers.volume >> n) & 1u ? 2u
                                                                : 0u;
            if (kind == 3 && !declared)
                state.shadow_slots |= std::uint16_t(1u << n);
            else if (kind != declared)
                return nullptr;
        }
        if (jit_shader(program, true, protect, false, false, &state))
            return last_jit[5].gpu;
        const auto found = jit_gpu.find(
            std::make_tuple(&program, false, false, pixel_state_key(state) | 0x80000000u));
        if (found != jit_gpu.end() && !found->second->reported && state_misses_logged < 128) {
            found->second->reported = true;
            ++state_misses_logged;
            std::fprintf(stderr,
                         "[deko3d-variant] missing ps=%016llx alpha=%u outputs=%u shadow=%x\n",
                         (unsigned long long)trace_hash_bytecode(native.shader_bytecode_view(true)),
                         state.alpha_func, state.outputs, state.shadow_slots);
        }
        return nullptr;
    }
#endif

    const ShaderProgram *program(const d3d9_gl::NativeDeviceState &state, bool pixel,
                                 std::string &error) {
        if (shader_owner != &state || shader_revision != state.shader_revision()) {
            bound_programs.clear();
            last_program = {};
            shader_owner = &state;
            shader_revision = state.shader_revision();
        }
        const auto binding = std::make_pair(pixel, state.get_shader(pixel));
        auto &last = last_program[pixel];
        if (last.program && last.handle == binding.second)
            return last.program;
        const auto bound = bound_programs.find(binding);
        if (bound != bound_programs.end()) {
            last = {binding.second, bound->second};
            return bound->second;
        }
        const auto *bytecode = state.shader_bytecode_view(pixel);
        if (!bytecode) {
            error = "missing D3D9 shader bytecode";
            return nullptr;
        }
        auto key = *bytecode;
        key.insert(key.begin(), pixel ? 1u : 0u);
        auto it = shaders.find(key);
        if (it == shaders.end()) {
            ShaderProgram compiled;
            if (!compile_shader(bytecode->data(), bytecode->size(), pixel, compiled, error))
                return nullptr;
            it = shaders.emplace(std::move(key), std::move(compiled)).first;
        }
        bound_programs.emplace(binding, &it->second);
        last = {binding.second, &it->second};
        return &it->second;
    }

    void constants(const d3d9_gl::NativeDeviceSnapshot &s, const ShaderProgram &p, bool pixel,
                   bool fixed, const d3d9_gl::RasterPlan &raster, unsigned float_count,
                   Constants &out) {
        if (!fixed) {
            auto copy_floats = [&](const auto &source) {
                const auto count = std::min<std::size_t>(float_count * 4, source.size());
                if (p.ir.relative_constants) {
                    std::copy_n(source.begin(), count, out.floats.begin());
                } else {
                    if (!sparse_constants(p, float_count))
                        std::fill_n(out.floats.begin(), count, 0.f);
                    for (const auto reg : p.float_registers)
                        if (std::size_t(reg) * 4 + 4 <= count)
                            std::copy_n(source.begin() + reg * 4, 4, out.floats.begin() + reg * 4);
                }
            };
            if (pixel)
                copy_floats(s.pixel_float_constants);
            else
                copy_floats(s.vertex_float_constants);
            const auto &ints = pixel ? s.pixel_int_constants : s.vertex_int_constants;
            const auto &bools = pixel ? s.pixel_bool_constants : s.vertex_bool_constants;
            std::copy(ints.begin(), ints.end(), out.ints.begin());
            std::copy(bools.begin(), bools.end(), out.bools.begin());
            for (const auto &d : p.ir.float_definitions)
                std::copy(d.second.begin(), d.second.end(), out.floats.begin() + d.first * 4);
            for (const auto &d : p.ir.int_definitions)
                std::copy(d.second.begin(), d.second.end(), out.ints.begin() + d.first * 4);
            for (const auto &d : p.ir.bool_definitions)
                out.bools[d.first] = d.second;
        }
        out.params[0] = -1.f / raster.width;
        out.params[1] = 1.f / raster.height;
        out.params[2] = float(p.instruction_count());
        out.params[3] = float(raster.target_height);
        out.params[4] = float(raster.draw.alpha_test);
        out.params[5] = float(raster.draw.alpha_func - 0x0200u + 1u);
        out.params[6] = float(raster.draw.alpha_ref);
        out.params[17] = float(p.ir.major);
        out.params[18] = float(p.ir.minor);
        if (pixel) {
            out.params[7] = s.render_states[28] ? 1.f : 0.f;
            constexpr unsigned shifts[] = {16, 8, 0, 24};
            for (unsigned n = 0; n < 4; ++n)
                out.params[8 + n] = float((s.render_states[34] >> shifts[n]) & 255u) / 255.f;
            out.params[12] = float(s.render_states[35]);
            for (unsigned n = 0; n < 3; ++n)
                std::memcpy(&out.params[13 + n], &s.render_states[36 + n], sizeof(float));
            out.params[16] = s.render_states[194] ? 1.f : 0.f;
        }
    }

    Constants &prepare_constants(const d3d9_gl::NativeDeviceSnapshot &s, const ShaderProgram &p,
                                 bool pixel, bool fixed, const d3d9_gl::RasterPlan &raster,
                                 unsigned float_count, bool &rebuilt) {
        auto &cache = draw_constants[pixel ? 1 : 0];
        const std::array<std::uint32_t, 7> key{raster.width,           raster.height,
                                               raster.target_height,   raster.draw.alpha_test,
                                               raster.draw.alpha_func, raster.draw.alpha_ref,
                                               raster.target_width};
        std::array<std::uint32_t, 7> pixel_states{};
        if (pixel && !fixed) {
            constexpr unsigned states[] = {28, 34, 35, 36, 37, 38, 194};
            for (unsigned n = 0; n < std::size(states); ++n)
                pixel_states[n] = s.render_states[states[n]];
        }
        const auto revision = fixed ? s.fixed_revision : s.constant_revision[pixel ? 1 : 0];
        const auto transform_revision = fixed ? s.transform_revision : 0;
        const auto raster_revision = fixed ? s.raster_revision : 0;
        const auto *program_key = fixed ? nullptr : &p;
        // A D3D9 constant update may touch registers this shader never reads.
        // Keep the prepared block when all statically referenced inputs agree.
        if (!fixed && !p.ir.relative_constants && cache.device == &s &&
            cache.program == program_key && cache.revision != revision &&
            cache.pixel_states == pixel_states && cache.transform_revision == transform_revision &&
            cache.raster_revision == raster_revision && cache.raster == key &&
            cache.float_count == float_count) {
            const auto &ints = pixel ? s.pixel_int_constants : s.vertex_int_constants;
            const auto &bools = pixel ? s.pixel_bool_constants : s.vertex_bool_constants;
            const auto *floats =
                pixel ? s.pixel_float_constants.data() : s.vertex_float_constants.data();
            const auto float_size =
                pixel ? s.pixel_float_constants.size() : s.vertex_float_constants.size();
            const bool same = cache.source_ints == ints && cache.source_bools == bools &&
                              shader_float_inputs_match(p.float_registers, p.ir.float_definitions,
                                                        cache.value.floats.data(), floats,
                                                        float_size, float_count);
            if (same)
                cache.revision = revision;
        }
        rebuilt = cache.device != &s || cache.program != program_key ||
                  cache.revision != revision || cache.pixel_states != pixel_states ||
                  cache.transform_revision != transform_revision ||
                  cache.raster_revision != raster_revision || cache.raster != key ||
                  cache.float_count != float_count;
        if (rebuilt) {
            if (fixed) {
                std::fill_n(cache.value.floats.begin(),
                            std::min<std::size_t>(float_count * 4, cache.value.floats.size()), 0.f);
                cache.value.ints = {};
                cache.value.bools = {};
            }
            cache.value.params = {};
            cache.value.bias = {};
            constants(s, p, pixel, fixed, raster, float_count, cache.value);
            if (!fixed && !p.ir.relative_constants) {
                cache.source_ints = pixel ? s.pixel_int_constants : s.vertex_int_constants;
                cache.source_bools = pixel ? s.pixel_bool_constants : s.vertex_bool_constants;
            }
            cache.float_hash = 0;
            if (!fixed && !p.ir.relative_constants && float_count > 64) {
                std::uint64_t hash = 14695981039346656037ull ^ float_count;
                auto add_register = [&](std::uint32_t reg) {
                    if (reg >= float_count || reg >= cache.value.floats.size() / 4)
                        return;
                    hash = (hash ^ reg) * 1099511628211ull;
                    for (unsigned n = 0; n < 2; ++n) {
                        std::uint64_t word;
                        std::memcpy(&word, cache.value.floats.data() + reg * 4 + n * 2,
                                    sizeof(word));
                        hash = (hash ^ word) * 1099511628211ull;
                    }
                };
                for (const auto reg : p.float_registers)
                    add_register(reg);
                for (const auto &definition : p.ir.float_definitions)
                    add_register(definition.first);
                hash ^= hash >> 32;
                cache.float_hash = hash ? hash : 1;
            }
            ++cache.float_version;
            cache.device = &s;
            cache.program = program_key;
            cache.revision = revision;
            cache.pixel_states = pixel_states;
            cache.transform_revision = transform_revision;
            cache.raster_revision = raster_revision;
            cache.raster = key;
            cache.float_count = float_count;
        }
        return cache.value;
    }

    bool bind_textures(const d3d9_gl::NativeD3d9Device &native, const ShaderProgram &p, bool pixel,
                       Constants &c, std::string &error) {
        using namespace d3d9_gl;
        const auto &snapshot = native.state().snapshot();
        const auto &resources = native.resources();
        const unsigned mask = p.ir.sampled_slots & (pixel ? 0xffffu : 0x0fu);
        auto &prepared = prepared_textures[pixel ? 1 : 0];
        if (prepared.device == &snapshot && prepared.resources == &resources &&
            prepared.destination == &c && prepared.revision == resources.texture_revision() &&
            prepared.mask == mask &&
            (prepared.sampling == snapshot.sampling_revision ||
             prepared.sampling_key.matches(snapshot, pixel, mask))) {
            prepared.sampling = snapshot.sampling_revision;
            if (metrics)
                ++metric_texture_hits;
            // The destination is the stage's persistent constant block. Its
            // handles and flags stay valid until this binding is rebuilt.
            // Only rescan sampled images after a new image write.
            if (prepared.checked_write_epoch != image_write_epoch) {
                for (unsigned remaining = mask; remaining; remaining &= remaining - 1) {
                    const auto n = std::countr_zero(remaining);
                    auto *image = prepared.images[n];
                    if (image && image->rendered) {
                        texture_barrier_pending = true;
                        texture_vertex_barrier_pending |= !pixel;
                        image->rendered = false;
                    }
                }
                prepared.checked_write_epoch = image_write_epoch;
            }
            return true;
        }
        if (metrics)
            ++metric_texture_misses;
        prepared = {};
        c.handles.fill(0);
        c.flags.fill(0);
        const auto view = native.draw_view();
        for (unsigned remaining = mask; remaining; remaining &= remaining - 1) {
            const auto n = std::countr_zero(remaining);
            const auto stage = pixel ? n : 257u + n;
            auto texture = view.texture(stage);
            if (texture.status.code != NativeStatusCode::Ok) {
                error = "invalid texture binding";
                return false;
            }
            if (!texture.value) {
                c.flags[n] = 4;
                continue;
            }
            const auto slot = pixel ? n : 17u + n;
            auto &cached = texture_bindings[slot];
            const auto revision = resources.texture_revision();
            const auto &states = snapshot.sampler_states[slot];
            const auto matches = [&](const TextureBindingCache &binding) {
                return binding.image && binding.owner == &resources &&
                       binding.resource == texture.value && binding.states == states &&
                       binding.valid_states == snapshot.sampler_state_valid[slot];
            };
            bool same_binding = matches(cached);
            auto &history = texture_history_slot(texture.value, states);
            if (!same_binding && history.discards == image_discards && matches(history.binding)) {
                cached = history.binding;
                cached.image->last_used_ns = frame_ns;
                same_binding = true;
            }
            auto use_cached = [&]() {
                if (cached.image->rendered) {
                    texture_barrier_pending = true;
                    texture_vertex_barrier_pending |= !pixel;
                    cached.image->rendered = false;
                }
                c.handles[n] = cached.handle;
                c.flags[n] = cached.flags;
            };
            if (same_binding && cached.revision == revision) {
                use_cached();
                continue;
            }
            std::uint32_t texture_lod = 0;
            if (!resources.get_texture_lod(texture.value, texture_lod)) {
                error = "invalid deko3d texture LOD";
                return false;
            }
            const auto generation = resources.generation(texture.value);
            if (same_binding && cached.generation == generation && cached.lod == texture_lod) {
                cached.revision = revision;
                history = {cached, image_discards};
                use_cached();
                continue;
            }
            NativeResourceDescriptor desc;
            if (!resources.descriptor(texture.value, desc)) {
                error = "missing texture descriptor";
                return false;
            }
            Image *image = resource_image(resources, texture.value, error);
            if (!image)
                return false;
            if (image->rendered) {
                texture_barrier_pending = true;
                texture_vertex_barrier_pending |= !pixel;
                image->rendered = false;
            }
            std::array<std::uint32_t, 12> state{};
            for (unsigned k = 1; k <= 11; ++k) {
                auto v = view.sampler_state(stage, k);
                if (v.status.code != NativeStatusCode::Ok) {
                    error = "invalid sampler state";
                    return false;
                }
                state[k] = v.value;
            }
            if (!desc.levels) {
                error = "invalid deko3d texture LOD";
                return false;
            }
            state[9] = std::min(desc.levels - 1, std::max(state[9], texture_lod));
            float lod_bias;
            std::memcpy(&lod_bias, &state[8], sizeof(lod_bias));
            if (!std::isfinite(lod_bias)) {
                error = "invalid deko3d sampler LOD bias";
                return false;
            }
            bool srgb = state[11] != 0;
            auto &image_id = image->descriptor[srgb ? 1 : 0];
            if (!image_id) {
                if (free_descriptors.empty() && image_count >= descriptor_count) {
                    error = "deko3d image descriptors exhausted";
                    return false;
                }
                DkImageView iv = image->view;
                if (srgb) {
                    switch (desc.format) {
                    case 21:
                    case 22:
                        iv.format = DkImageFormat_BGRA8_Unorm_sRGB;
                        break;
                    case 32:
                    case 33:
                    case 20:
                    case 24:
                    case 25:
                    case 26:
                    case 30:
                        iv.format = DkImageFormat_RGBA8_Unorm_sRGB;
                        break;
                    case 0x31545844:
                        iv.format = DkImageFormat_RGBA_BC1_sRGB;
                        break;
                    case 0x33545844:
                        iv.format = DkImageFormat_RGBA_BC2_sRGB;
                        break;
                    case 0x35545844:
                        iv.format = DkImageFormat_RGBA_BC3_sRGB;
                        break;
                    default:
                        error = "unsupported sRGB texture format";
                        return false;
                    }
                }
                auto *set = static_cast<DkImageDescriptor *>(dkMemBlockGetCpuAddr(descriptors));
                std::uint32_t index;
                if (free_descriptors.empty())
                    index = image_count++;
                else {
                    index = free_descriptors.back();
                    free_descriptors.pop_back();
                }
                dkImageDescriptorInitialize(&set[index], &iv, false, false);
                descriptors_dirty = true;
                cpu_l2_dirty = true;
                image_id = index + 1;
            }
            std::array<std::uint32_t, 12> key{};
            std::copy(state.begin() + 1, state.end(), key.begin());
            key.back() = depth_format(desc.format);
            auto it = sampler_ids.find(key);
            std::uint32_t sampler_id;
            if (it != sampler_ids.end())
                sampler_id = it->second;
            else {
                if (sampler_count >= descriptor_count) {
                    error = "deko3d sampler descriptors exhausted";
                    return false;
                }
                DkSampler s;
                dkSamplerDefaults(&s);
                constexpr DkWrapMode wrap[] = {DkWrapMode_Repeat, DkWrapMode_MirroredRepeat,
                                               DkWrapMode_ClampToEdge, DkWrapMode_ClampToBorder,
                                               DkWrapMode_MirrorClampToEdge};
                for (unsigned k = 0; k < 3; ++k) {
                    if (state[k + 1] < 1 || state[k + 1] > 5) {
                        error = "invalid sampler address mode";
                        return false;
                    }
                    s.wrapMode[k] = wrap[state[k + 1] - 1];
                }
                s.borderColor[0].value_f = float((state[4] >> 16) & 255) / 255.f;
                s.borderColor[1].value_f = float((state[4] >> 8) & 255) / 255.f;
                s.borderColor[2].value_f = float(state[4] & 255) / 255.f;
                s.borderColor[3].value_f = float(state[4] >> 24) / 255.f;
                s.magFilter = state[5] == 1 ? DkFilter_Nearest : DkFilter_Linear;
                s.minFilter = state[6] == 1 ? DkFilter_Nearest : DkFilter_Linear;
                s.mipFilter = state[7] == 0 && state[9] == 0 ? DkMipFilter_None
                              : state[7] == 0                ? DkMipFilter_Nearest
                              : state[7] == 1                ? DkMipFilter_Nearest
                                                             : DkMipFilter_Linear;
                s.lodBias = state[7] ? lod_bias : 0.f;
                s.lodClampMin = float(state[9]);
                if (!state[7])
                    s.lodClampMax = s.lodClampMin;
                if (state[5] == 3 || state[6] == 3)
                    s.maxAnisotropy = float(std::clamp(state[10], 1u, 16u));
                s.compareEnable = depth_format(desc.format);
                s.compareOp = DkCompareOp_Lequal;
                auto *set = static_cast<DkSamplerDescriptor *>(dkMemBlockGetCpuAddr(samplers));
                dkSamplerDescriptorInitialize(&set[sampler_count], &s);
                descriptors_dirty = true;
                cpu_l2_dirty = true;
                sampler_id = sampler_count++;
                sampler_ids.emplace(std::move(key), sampler_id);
            }
            c.handles[n] = dkMakeTextureHandle(image_id - 1, sampler_id);
            auto kind = desc.kind == NativeResourceKind::cube     ? 1u
                        : desc.kind == NativeResourceKind::volume ? 2u
                        : depth_format(desc.format)               ? 3u
                                                                  : 0u;
            c.flags[n] = kind;
            cached = {texture.value,
                      texture_lod,
                      c.handles[n],
                      kind,
                      generation,
                      revision,
                      &resources,
                      snapshot.sampler_states[slot],
                      snapshot.sampler_state_valid[slot],
                      image};
            history = {cached, image_discards};
        }
        prepared.device = &snapshot;
        prepared.resources = &resources;
        prepared.destination = &c;
        prepared.sampling = snapshot.sampling_revision;
        prepared.revision = resources.texture_revision();
        prepared.checked_write_epoch = image_write_epoch;
        prepared.mask = mask;
        prepared.sampling_key.capture(snapshot, pixel, mask);
#ifdef RECOMP_D3D9_DEKO3D_JIT
        prepared.samplers_2d = pixel && pixel_samplers_are_2d(mask, c.flags);
        if (pixel)
            for (unsigned remaining = mask; remaining; remaining &= remaining - 1) {
                const auto n = std::countr_zero(remaining);
                prepared.sampler_kinds |= std::uint64_t(c.flags[n] & 7u) << (3 * n);
            }
#endif
        for (unsigned remaining = mask; remaining; remaining &= remaining - 1) {
            const auto n = std::countr_zero(remaining);
            if (c.flags[n] != 4)
                prepared.images[n] = texture_bindings[pixel ? n : 17u + n].image;
        }
        return true;
    }

    d3d9_gl::RasterResult capture_cached_raster(const d3d9_gl::NativeDrawDeviceView &view,
                                                const d3d9_gl::NativeDeviceSnapshot &s,
                                                std::uint32_t primitive, std::uint32_t w,
                                                std::uint32_t h, bool blending,
                                                d3d9_gl::RasterPlan &out) {
        const auto &v = s.viewport;
        const auto &c = s.scissor;
        const bool same_target = raster_cached && primitive == raster_primitive &&
                                 w == raster_width && h == raster_height &&
                                 blending == raster_blending;
        if (same_target && raster_revision == s.raster_revision) {
            out = cached_raster;
            return {};
        }
        const bool same_view = v.x == raster_viewport.x && v.y == raster_viewport.y &&
                               v.width == raster_viewport.width &&
                               v.height == raster_viewport.height &&
                               v.min_z == raster_viewport.min_z && v.max_z == raster_viewport.max_z;
        const bool same_scissor = c.left == raster_scissor.left && c.top == raster_scissor.top &&
                                  c.right == raster_scissor.right &&
                                  c.bottom == raster_scissor.bottom;
        if (same_target && same_view && same_scissor && s.render_states == raster_states &&
            s.render_state_valid == raster_valid_states) {
            raster_revision = s.raster_revision;
            out = cached_raster;
            return {};
        }
        raster_cached = false;
        auto result = d3d9_gl::capture_raster(view, primitive, true, w, h, out,
                                              {true, true, blending, true, true, true});
        if (result.status != d3d9_gl::RasterStatus::ok)
            return result;
        raster_states = s.render_states;
        raster_valid_states = s.render_state_valid;
        raster_viewport = v;
        raster_scissor = c;
        raster_primitive = primitive;
        raster_width = w;
        raster_height = h;
        raster_blending = blending;
        cached_raster = out;
        raster_cached = true;
        raster_revision = s.raster_revision;
        return result;
    }

    void raster_state(const d3d9_gl::RasterPlan &r, bool depth, bool stencil,
                      DkImageFormat depth_image_format = DkImageFormat_None,
                      unsigned changed = all_raster_bindings) {
        const auto &s = r.draw;
        if (changed & viewport_binding) {
            DkViewport vp{float(r.x),      float(r.y), float(r.width),
                          float(r.height), r.min_z,    r.max_z};
            dkCmdBufSetViewports(commands, 0, &vp, 1);
        }
        if (changed & scissor_binding) {
            DkScissor sc{r.left, r.top, r.right - r.left, r.bottom - r.top};
            dkCmdBufSetScissors(commands, 0, &sc, 1);
        }
        if (changed & rasterizer_binding) {
            DkRasterizerState rs;
            dkRasterizerStateDefaults(&rs);
            rs.frontFace = s.front_face == 0x0900 ? DkFrontFace_CW : DkFrontFace_CCW;
            rs.cullMode = !s.cull                 ? DkFace_None
                          : s.cull_face == 0x0404 ? DkFace_Front
                                                  : DkFace_Back;
            const float bias_scale = depth ? depth_bias_scale(depth_image_format) : 0.f;
            rs.depthBiasEnableMask =
                (bias_scale != 0.f && (s.depth_bias || s.slope_scale_depth_bias))
                    ? DkPolygonFlag_Fill
                    : 0;
            dkCmdBufBindRasterizerState(commands, &rs);
            dkCmdBufSetDepthBias(commands, s.depth_bias * bias_scale, 0.f,
                                 s.slope_scale_depth_bias);
        }
        if (changed & color_binding) {
            DkColorState cs;
            dkColorStateDefaults(&cs);
            cs.blendEnableMask = s.blend ? 15 : 0;
            dkCmdBufBindColorState(commands, &cs);
        }
        if (changed & color_mask_binding) {
            DkColorWriteState cw;
            dkColorWriteStateDefaults(&cw);
            for (unsigned i = 0; i < 4; ++i)
                dkColorWriteStateSetMask(&cw, i, s.color_mask[i]);
            dkCmdBufBindColorWriteState(commands, &cw);
        }
        if (changed & blend_binding) {
            DkBlendState bs;
            dkBlendStateDefaults(&bs);
            dkBlendStateSetFactors(&bs, blend_factor(s.src_rgb), blend_factor(s.dst_rgb),
                                   blend_factor(s.src_alpha), blend_factor(s.dst_alpha));
            dkBlendStateSetOps(&bs, blend_op(s.rgb_op), blend_op(s.alpha_op));
            const DkBlendState blend_states[4] = {bs, bs, bs, bs};
            dkCmdBufBindBlendStates(commands, 0, blend_states, 4);
        }
        if (changed & blend_color_binding) {
            dkCmdBufSetBlendConst(commands, s.blend_color[0], s.blend_color[1], s.blend_color[2],
                                  s.blend_color[3]);
        }
        if (changed & depth_stencil_binding) {
            DkDepthStencilState ds;
            dkDepthStencilStateDefaults(&ds);
            ds.depthTestEnable = depth && s.depth;
            ds.depthWriteEnable = depth && s.depth && s.depth_write;
            ds.depthCompareOp = compare_op(s.depth_func);
            ds.stencilTestEnable = stencil && s.stencil;
            ds.stencilFrontCompareOp = compare_op(s.front_stencil.func);
            ds.stencilBackCompareOp = compare_op(s.back_stencil.func);
            ds.stencilFrontFailOp = stencil_op(s.front_stencil.fail);
            ds.stencilFrontDepthFailOp = stencil_op(s.front_stencil.zfail);
            ds.stencilFrontPassOp = stencil_op(s.front_stencil.pass);
            ds.stencilBackFailOp = stencil_op(s.back_stencil.fail);
            ds.stencilBackDepthFailOp = stencil_op(s.back_stencil.zfail);
            ds.stencilBackPassOp = stencil_op(s.back_stencil.pass);
            dkCmdBufBindDepthStencilState(commands, &ds);
        }
        if (changed & stencil_ref_binding) {
            dkCmdBufSetStencil(commands, DkFace_FrontAndBack, std::uint8_t(s.stencil_write_mask),
                               std::uint8_t(s.stencil_ref), std::uint8_t(s.stencil_read_mask));
        }
    }

    void check_pipeline() {
        constexpr unsigned side = 32, bytes = side * side * 4;
        Image target, texture, sampled_target;
        if (!make_image(target, DkImageFormat_RGBA8_Unorm, DkImageType_2D, side, side, 1, 1,
                        true)) {
            std::fprintf(stderr, "[deko3d-check] target allocation failed\n");
            return;
        }
        if (!make_image(texture, DkImageFormat_RGBA8_Unorm, DkImageType_2D, 4, 4, 1, 1, false)) {
            std::fprintf(stderr, "[deko3d-check] texture allocation failed\n");
            return;
        }
        if (!make_image(sampled_target, DkImageFormat_RGBA8_Unorm, DkImageType_2D, side, side, 1, 1,
                        true)) {
            std::fprintf(stderr, "[deko3d-check] sampled target allocation failed\n");
            return;
        }
        auto readback =
            block(device, bytes * 4, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
        if (!readback) {
            std::fprintf(stderr, "[deko3d-check] readback allocation failed\n");
            return;
        }
        const float vertices[][8] = {
            {-.75f, -.75f, .5f, 1, 1, 0, 0, 1},
            {.75f, -.75f, .5f, 1, 1, 0, 0, 1},
            {0, .75f, .5f, 1, 1, 0, 0, 1},
        };
        Constants vs{}, ps{};
        vs.ints[0] = 1;
        std::fill(vs.ints.begin() + 8, vs.ints.end(), -1);
        vs.ints[8] = 1;
        vs.ints[10] = 1;
        ps.params[28] = 1;
        Constants textured = ps;
        textured.params[28] = 2;
        textured.params[29] = 2;
        Constants sampled_vs = vs, sampled_ps = textured;
        sampled_vs.floats[0] = sampled_vs.floats[1] = 0.5f;
        sampled_vs.floats[3] = 1.f;
        sampled_vs.ints[10] = 16;
        sampled_ps.handles[0] = dkMakeTextureHandle(1, 0);
        // Compile real D3D9 bytecode so the check also exercises the instruction encoder.
        constexpr auto dst = [](unsigned type, unsigned index) {
            return 0x800f0000u | ((type & 7u) << 28) | ((type & 24u) << 8) | index;
        };
        constexpr auto src = [](unsigned type, unsigned index) {
            return 0x80e40000u | ((type & 7u) << 28) | ((type & 24u) << 8) | index;
        };
        constexpr std::uint32_t vs_code[] = {
            0xfffe0300, 0x0200001f, 0,          dst(1, 0),  0x0200001f, 10,         dst(1, 1),
            0x0200001f, 0,          dst(6, 0),  0x0200001f, 10,         dst(6, 1),  0x02000001,
            dst(6, 0),  src(1, 0),  0x02000001, dst(6, 1),  src(1, 1),  0x0000ffff,
        };
        constexpr std::uint32_t ps_code[] = {0xffff0300, 0x0200001f, 10,        dst(1, 0),
                                             0x02000001, dst(8, 0),  src(1, 0), 0x0000ffff};
        ShaderProgram vs_program, ps_program;
        std::string shader_error;
        if (!compile_shader(vs_code, std::size(vs_code), false, vs_program, shader_error) ||
            !compile_shader(ps_code, std::size(ps_code), true, ps_program, shader_error)) {
            std::fprintf(stderr, "[deko3d-check] shader encoding failed: %s\n",
                         shader_error.c_str());
            dkMemBlockDestroy(readback);
            return;
        }
        Constants interpreted_vs{}, interpreted_ps{};
        interpreted_vs.params[2] = float(vs_program.instruction_count());
        interpreted_ps.params[2] = float(ps_program.instruction_count());
        interpreted_ps.params[17] = 3;
        std::uint32_t texels[16];
        std::fill_n(texels, 16, 0xff00ff00u);
        std::uint32_t vertex_offset, texture_offset, vu, vs_state, pu, ps_state, tu, tex_state;
        std::uint32_t ivu, ivs_state, ipu, ips_state, ivcode, ipcode;
        std::uint32_t svu, sv_state, spu, sp_state;
        if (!upload(vertices, sizeof(vertices), 16, vertex_offset) ||
            !upload(texels, sizeof(texels), 256, texture_offset) ||
            !upload_constants(0, vs, sizeof(vs.floats), vu, vs_state) ||
            !upload_constants(1, ps, sizeof(ps.floats), pu, ps_state) ||
            !upload_constants(1, textured, sizeof(textured.floats), tu, tex_state) ||
            !upload_constants(0, interpreted_vs, sizeof(interpreted_vs.floats), ivu, ivs_state) ||
            !upload_constants(1, interpreted_ps, sizeof(interpreted_ps.floats), ipu, ips_state) ||
            !upload_constants(0, sampled_vs, sizeof(sampled_vs.floats), svu, sv_state) ||
            !upload_constants(1, sampled_ps, sizeof(sampled_ps.floats), spu, sp_state) ||
            !upload(vs_program.words.data(), vs_program.words.size() * sizeof(Word), 256, ivcode) ||
            !upload(ps_program.words.data(), ps_program.words.size() * sizeof(Word), 256, ipcode)) {
            std::fprintf(stderr, "[deko3d-check] upload failed\n");
            dkMemBlockDestroy(readback);
            return;
        }
        auto *images = static_cast<DkImageDescriptor *>(dkMemBlockGetCpuAddr(descriptors));
        auto *sampler_set = static_cast<DkSamplerDescriptor *>(dkMemBlockGetCpuAddr(samplers));
        dkImageDescriptorInitialize(images, &texture.view, false, false);
        dkImageDescriptorInitialize(images + 1, &target.view, false, false);
        DkSampler sampler;
        dkSamplerDefaults(&sampler);
        sampler.minFilter = sampler.magFilter = DkFilter_Nearest;
        sampler.mipFilter = DkMipFilter_None;
        sampler.wrapMode[0] = sampler.wrapMode[1] = DkWrapMode_ClampToEdge;
        dkSamplerDescriptorInitialize(sampler_set, &sampler);
        dkCmdBufBarrier(commands, DkBarrier_None,
                        DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache |
                            DkInvalidateFlags_Descriptors);
        DkImageRect tex_rect{0, 0, 0, 4, 4, 1};
        DkCopyBuf tex_copy{address(texture_offset), 0, 0};
        dkCmdBufCopyBufferToImage(commands, &tex_copy, &texture.view, &tex_rect, 0);
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_Image);
        const DkImageView *target_view = &target.view;
        dkCmdBufBindRenderTargets(commands, &target_view, 1, nullptr);
        DkScissor sc{0, 0, side, side};
        dkCmdBufSetScissors(commands, 0, &sc, 1);
        dkCmdBufClearColorFloat(commands, 0, DkColorMask_RGBA, 0, 0, 1, 1);
        d3d9_gl::RasterPlan raster;
        raster.width = raster.height = raster.right = raster.bottom = side;
        raster.draw.cull = false;
        raster_state(raster, false, false);
        const DkShader *stages[] = {&fast_vertex, &fast_fragment};
        dkCmdBufBindShaders(commands, DkStageFlag_Vertex | DkStageFlag_Fragment, stages, 2);
        dkCmdBufBindImageDescriptorSet(commands, dkMemBlockGetGpuAddr(descriptors), 2);
        dkCmdBufBindSamplerDescriptorSet(commands, dkMemBlockGetGpuAddr(samplers), 1);
        bind_uniform(0, DkStage_Vertex, 0, vu, sizeof(vs.floats));
        bind_uniform(1, DkStage_Fragment, 0, pu, sizeof(ps.floats));
        bind_uniform(2, DkStage_Vertex, 1, vs_state, sizeof(Constants) - sizeof(vs.floats));
        bind_uniform(3, DkStage_Fragment, 1, ps_state, sizeof(Constants) - sizeof(ps.floats));
        DkVtxAttribState attrs[16]{};
        for (auto &a : attrs) {
            a.size = DkVtxAttribSize_4x32;
            a.type = DkVtxAttribType_Float;
        }
        attrs[1].offset = 4 * sizeof(float);
        DkVtxBufferState stream{sizeof(vertices[0]), 0};
        DkBufExtents buffer{address(vertex_offset), sizeof(vertices)};
        dkCmdBufBindVtxAttribState(commands, attrs, 16);
        dkCmdBufBindVtxBufferState(commands, &stream, 1);
        dkCmdBufBindVtxBuffers(commands, 0, &buffer, 1);
        dkCmdBufDraw(commands, DkPrimitive_Triangles, 3, 1, 0, 0);
        DkImageRect rect{0, 0, 0, side, side, 1};
        DkCopyBuf copy{dkMemBlockGetGpuAddr(readback), 0, 0};
        image_barrier();
        dkCmdBufCopyImageToBuffer(commands, &target.view, &rect, &copy, 0);
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkCmdBufClearColorFloat(commands, 0, DkColorMask_RGBA, 0, 0, 1, 1);
        bind_uniform(1, DkStage_Fragment, 0, tu, sizeof(textured.floats));
        bind_uniform(3, DkStage_Fragment, 1, tex_state,
                     sizeof(Constants) - sizeof(textured.floats));
        dkCmdBufDraw(commands, DkPrimitive_Triangles, 3, 1, 0, 0);
        image_barrier();
        DkCopyBuf textured_copy{dkMemBlockGetGpuAddr(readback) + bytes, 0, 0};
        dkCmdBufCopyImageToBuffer(commands, &target.view, &rect, &textured_copy, 0);
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkCmdBufClearColorFloat(commands, 0, DkColorMask_RGBA, 0, 0, 1, 1);
        const DkShader *interpreter_stages[] = {&vertex, &fragment};
        dkCmdBufBindShaders(commands, DkStageFlag_Vertex | DkStageFlag_Fragment, interpreter_stages,
                            2);
        bind_uniform(0, DkStage_Vertex, 0, ivu, sizeof(interpreted_vs.floats));
        bind_uniform(1, DkStage_Fragment, 0, ipu, sizeof(interpreted_ps.floats));
        bind_uniform(2, DkStage_Vertex, 1, ivs_state,
                     sizeof(Constants) - sizeof(interpreted_vs.floats));
        bind_uniform(3, DkStage_Fragment, 1, ips_state,
                     sizeof(Constants) - sizeof(interpreted_ps.floats));
        bind_storage(0, DkStage_Vertex, 0, ivcode, vs_program.words.size() * sizeof(Word));
        bind_storage(2, DkStage_Fragment, 0, ipcode, ps_program.words.size() * sizeof(Word));
        dkCmdBufDraw(commands, DkPrimitive_Triangles, 3, 1, 0, 0);
        image_barrier();
        DkCopyBuf interpreted_copy{dkMemBlockGetGpuAddr(readback) + bytes * 2, 0, 0};
        dkCmdBufCopyImageToBuffer(commands, &target.view, &rect, &interpreted_copy, 0);
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkCmdBufBindShaders(commands, DkStageFlag_Vertex | DkStageFlag_Fragment, stages, 2);
        dkCmdBufClearColorFloat(commands, 0, DkColorMask_RGBA, 0, 0, 1, 1);
        bind_uniform(0, DkStage_Vertex, 0, vu, sizeof(vs.floats));
        bind_uniform(1, DkStage_Fragment, 0, tu, sizeof(textured.floats));
        bind_uniform(2, DkStage_Vertex, 1, vs_state, sizeof(Constants) - sizeof(vs.floats));
        bind_uniform(3, DkStage_Fragment, 1, tex_state,
                     sizeof(Constants) - sizeof(textured.floats));
        dkCmdBufDraw(commands, DkPrimitive_Triangles, 3, 1, 0, 0);
        texture_read_barrier(false);
        const DkImageView *sampled_view = &sampled_target.view;
        dkCmdBufBindRenderTargets(commands, &sampled_view, 1, nullptr);
        dkCmdBufClearColorFloat(commands, 0, DkColorMask_RGBA, 0, 0, 1, 1);
        bind_uniform(0, DkStage_Vertex, 0, svu, sizeof(sampled_vs.floats));
        bind_uniform(1, DkStage_Fragment, 0, spu, sizeof(sampled_ps.floats));
        bind_uniform(2, DkStage_Vertex, 1, sv_state, sizeof(Constants) - sizeof(sampled_vs.floats));
        bind_uniform(3, DkStage_Fragment, 1, sp_state,
                     sizeof(Constants) - sizeof(sampled_ps.floats));
        dkCmdBufDraw(commands, DkPrimitive_Triangles, 3, 1, 0, 0);
        image_barrier();
        DkCopyBuf sampled_copy{dkMemBlockGetGpuAddr(readback) + bytes * 3, 0, 0};
        dkCmdBufCopyImageToBuffer(commands, &sampled_target.view, &rect, &sampled_copy, 0);
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        pending = true;
        submit();
        dkQueueWaitIdle(queue);
        const auto *pixels = static_cast<const std::uint8_t *>(dkMemBlockGetCpuAddr(readback));
        auto matches = [&](unsigned x, unsigned y, unsigned r, unsigned g, unsigned b,
                           unsigned offset = 0) {
            const auto *p = pixels + offset + (y * side + x) * 4;
            return p[0] == r && p[1] == g && p[2] == b && p[3] == 255;
        };
        unsigned red = 0, blue = 0;
        for (unsigned y = 0; y < side; ++y)
            for (unsigned x = 0; x < side; ++x) {
                red += matches(x, y, 255, 0, 0);
                blue += matches(x, y, 0, 0, 255);
            }
        const bool color_pass = matches(side / 2, side / 2, 255, 0, 0) &&
                                matches(0, 0, 0, 0, 255) && red > 100 && blue > 100 &&
                                red + blue == side * side;
        const bool texture_pass =
            matches(side / 2, side / 2, 0, 255, 0, bytes) && matches(0, 0, 0, 0, 255, bytes);
        const bool interpreter_pass = matches(side / 2, side / 2, 255, 0, 0, bytes * 2) &&
                                      matches(0, 0, 0, 0, 255, bytes * 2);
        const bool render_texture_pass = matches(side / 2, side / 2, 0, 255, 0, bytes * 3) &&
                                         matches(0, 0, 0, 0, 255, bytes * 3);
        std::fprintf(stderr,
                     "[deko3d-check] %s color=%s texture=%s interpreter=%s render_texture=%s "
                     "red=%u blue=%u other=%u\n",
                     color_pass && texture_pass && interpreter_pass && render_texture_pass ? "PASS"
                                                                                           : "FAIL",
                     color_pass ? "PASS" : "FAIL", texture_pass ? "PASS" : "FAIL",
                     interpreter_pass ? "PASS" : "FAIL", render_texture_pass ? "PASS" : "FAIL", red,
                     blue, side * side - red - blue);
        dkMemBlockDestroy(readback);
        invalidate_bindings();
        raster_gpu_valid = false;
        cpu_l2_dirty = true;
    }

    bool draw(const d3d9_gl::NativeD3d9Device &native, const d3d9_gl::BoundDrawRequest &request,
              const d3d9_gl::InlineDrawRequest *up, const std::uint8_t *vertices,
              std::size_t vertex_bytes, const std::uint8_t *indices, std::size_t index_bytes,
              std::string &error, const MergedDraws *merged = nullptr) {
        using namespace d3d9_gl;
        RenderPhase phase(*this, "draw-prepare");
        if (phase.active)
            ++watchdog_draws;
        DrawTiming timing(*this);
        if (!request.primitive_count)
            return true;
        ++frame_draws;
        if (bisect_mode && !bisect_world_active && frame_draws >= 64) {
            bisect_world_active = true;
            std::fprintf(stderr,
                         "[deko3d-bisect] ARMED mode=%u frame=%llu frame_draws=%u slot=%u "
                         "batch_draws=%u batch_bytes=%u batch_subs=%u\n",
                         bisect_mode, (unsigned long long)(present_count + 1), frame_draws,
                         batch_slot, draws, data_offset, batch_submissions);
            std::fflush(stderr);
            BisectOp arm;
            arm.kind = "arm";
            arm.frame = present_count + 1;
            arm.frame_draw = frame_draws;
            arm.batch_slot = batch_slot;
            arm.batch_draws = draws;
            arm.batch_bytes = data_offset;
            arm.batch_subs = batch_submissions;
            arm.upload_delta =
                data_offset >= bisect_bytes_mark ? data_offset - bisect_bytes_mark : 0;
            arm.cmd_overflow_count = std::uint32_t(command_overflow[batch_slot].size());
            record_bisect_op(arm);
            bisect_fence(arm);
        }
        if (bisect_world_active && bisect_mode == 1 && pending) {
            BisectOp pre;
            pre.kind = "pre-draw-pending";
            pre.frame = present_count + 1;
            pre.frame_draw = frame_draws;
            pre.batch_slot = batch_slot;
            pre.batch_draws = draws;
            pre.batch_bytes = data_offset;
            pre.batch_subs = batch_submissions;
            pre.upload_delta =
                data_offset >= bisect_bytes_mark ? data_offset - bisect_bytes_mark : 0;
            pre.cmd_overflow_count = std::uint32_t(command_overflow[batch_slot].size());
            record_bisect_op(pre);
            bisect_fence(pre);
        }
        if (data_offset > data_size * 3 / 4 || batch_draws_full())
            rotate_batch();
        const auto &s = native.state().snapshot();
        auto &fixed_vertex = fixed_vertex_program;
        auto &fixed_pixel = fixed_pixel_program;
        const bool fixed_vs = !s.vertex_shader, fixed_ps = !s.pixel_shader;
        if (fixed_vs)
            fixed_vertex.inputs.clear();
        bool has_color0 = false, has_color1 = false, has_normal = false, transformed = false;
        bool has_weights = false, has_indices = false, has_position2 = false, has_normal2 = false;
        bool has_point_size = false;
        unsigned point_attribute = 0;
        unsigned index_format = 0, blend_matrices = 0;
        const unsigned blend_mode = s.render_states[151];
        std::array<unsigned, 8> tex_dimensions;
        tex_dimensions.fill(4);
        if (fixed_vs) {
            const auto &declarations = native.state().declarations();
            const auto declaration = declarations.find(s.declaration);
            if (declaration == declarations.end()) {
                error = "deko3d fixed function requires a vertex declaration";
                return false;
            }
            bool position = false;
            constexpr unsigned dimensions[] = {1, 2, 3, 4, 4, 4, 2, 4, 4, 2, 4, 2, 4, 3, 3, 2, 4};
            for (const auto &e : declaration->second) {
                int slot = -1;
                if ((e.usage == 0 || e.usage == 9) && e.usage_index == 0) {
                    slot = 0;
                    if (position) {
                        error = "multiple fixed-function positions";
                        return false;
                    }
                    position = true;
                    transformed = e.usage == 9;
                } else if (request.type == 1 && e.usage == 4 && e.usage_index == 0) {
                    if (has_point_size) {
                        error = "multiple fixed-function point sizes";
                        return false;
                    }
                    has_point_size = true;
                } else if (e.usage == 3 && e.usage_index == 0) {
                    slot = 11;
                    has_normal = true;
                } else if (e.usage == 1 && e.usage_index == 0 && blend_mode >= 1 &&
                           blend_mode <= 3) {
                    if (e.type >= std::size(dimensions) || dimensions[e.type] < blend_mode) {
                        error = "invalid fixed-function blend weights";
                        return false;
                    }
                    slot = 12;
                    has_weights = true;
                } else if (e.usage == 2 && e.usage_index == 0 && s.render_states[167] &&
                           blend_mode && blend_mode != 255) {
                    if (e.type != 4 && e.type != 5) {
                        error = "invalid fixed-function blend indices";
                        return false;
                    }
                    slot = 13;
                    has_indices = true;
                    index_format = e.type == 4 ? 2 : 1;
                } else if (e.usage == 0 && e.usage_index == 1 && blend_mode == 255) {
                    slot = 14;
                    has_position2 = true;
                } else if (e.usage == 3 && e.usage_index == 1 && blend_mode == 255) {
                    slot = 15;
                    has_normal2 = true;
                } else if (e.usage == 10 && e.usage_index < 2) {
                    slot = 1 + int(e.usage_index);
                    has_color0 |= slot == 1;
                    has_color1 |= slot == 2;
                } else if (e.usage == 5 && e.usage_index < 8) {
                    slot = 3 + int(e.usage_index);
                    if (e.type >= std::size(dimensions)) {
                        error = "unsupported fixed-function texture coordinate format";
                        return false;
                    }
                    tex_dimensions[e.usage_index] = dimensions[e.type];
                }
                if (slot >= 0)
                    fixed_vertex.inputs.push_back({e.usage, e.usage_index, std::uint32_t(slot)});
            }
            if (!position) {
                error = "fixed-function vertex position missing";
                return false;
            }
            if (has_point_size) {
                while (
                    point_attribute < 16 &&
                    std::any_of(
                        fixed_vertex.inputs.begin(), fixed_vertex.inputs.end(),
                        [&](const auto &input) { return input.register_index == point_attribute; }))
                    ++point_attribute;
                if (point_attribute == 16) {
                    error = "no free fixed-function point size attribute";
                    return false;
                }
                fixed_vertex.inputs.push_back({4, 0, point_attribute});
            }
            if (blend_mode && transformed) {
                error = "vertex blending with transformed positions";
                return false;
            }
            if (blend_mode >= 1 && blend_mode <= 3)
                blend_matrices = blend_mode + 1;
            else if (blend_mode == 256)
                blend_matrices = 1;
            else if (blend_mode == 255) {
                if (!has_position2 && !has_normal2) {
                    error = "missing tween position or normal";
                    return false;
                }
            } else if (blend_mode) {
                error = "invalid fixed-function vertex blend mode";
                return false;
            }
            if ((blend_mode >= 1 && blend_mode <= 3 && !has_weights) ||
                (blend_matrices && s.render_states[167] && !has_indices)) {
                error = "missing fixed-function blend inputs";
                return false;
            }
        }
        auto &stages = fixed_pixel_stages;
        if (fixed_ps &&
            (fixed_pixel_stage_owner != &s || fixed_pixel_stage_revision != s.fixed_revision)) {
            fixed_pixel_stage_owner = nullptr;
            fixed_pixel.ir.sampled_slots = 0;
            unsigned stage_count = 0;
            constexpr unsigned states[] = {1, 2, 3, 4, 5, 6, 26, 27, 28};
            auto valid_op = [](unsigned op) {
                return (op >= 1 && op <= 16) || (op >= 18 && op <= 21) || (op >= 24 && op <= 26);
            };
            auto valid_arg = [](unsigned arg) { return !(arg & ~0x3fu) && (arg & 15u) <= 6; };
            auto uses_texture = [](unsigned op, unsigned a, unsigned b, unsigned c) {
                if (op == 1)
                    return false;
                if (op == 2)
                    return (a & 15u) == 2;
                if (op == 3)
                    return (b & 15u) == 2;
                return op == 13 || op == 15 || op == 22 || op == 23 || (a & 15u) == 2 ||
                       (b & 15u) == 2 || ((op == 25 || op == 26) && (c & 15u) == 2);
            };
            for (; stage_count < 8; ++stage_count) {
                auto &stage = stages[stage_count];
                for (unsigned n = 0; n < std::size(states); ++n)
                    if (!native.state().get_texture_stage_state(stage_count, states[n], stage[n])) {
                        error = "invalid fixed-function texture stage";
                        return false;
                    }
                if (stage[0] == 1)
                    break;
                if ((!valid_op(stage[0]) && stage[0] != 22 && stage[0] != 23) ||
                    !valid_op(stage[3]) ||
                    !std::all_of(stage.begin() + 1, stage.begin() + 3, valid_arg) ||
                    !std::all_of(stage.begin() + 4, stage.begin() + 8, valid_arg) ||
                    (stage[8] != 1 && stage[8] != 5)) {
                    error = "unsupported fixed-function texture operation";
                    return false;
                }
                if (uses_texture(stage[0], stage[1], stage[2], stage[6]) ||
                    uses_texture(stage[3], stage[4], stage[5], stage[7]))
                    fixed_pixel.ir.sampled_slots |= std::uint16_t(1u << stage_count);
            }
            for (unsigned n = 0; n < stage_count; ++n)
                if ((stages[n][0] == 22 || stages[n][0] == 23) && n + 1 >= stage_count) {
                    error = "fixed-function bump mapping requires a following texture stage";
                    return false;
                }
            fixed_pixel_stage_count = stage_count;
            fixed_pixel_stage_revision = s.fixed_revision;
            fixed_pixel_stage_owner = &s;
        }
        const unsigned stage_count = fixed_ps ? fixed_pixel_stage_count : 0;
        timing.mark(DrawShaders);
        phase.set("draw-shaders");
        const auto *vp = fixed_vs ? &fixed_vertex : program(native.state(), false, error);
        if (!vp)
            return false;
        const auto *pp = fixed_ps ? &fixed_pixel : program(native.state(), true, error);
        if (!pp)
            return false;
        timing.mark(DrawGeometry);
        auto view = DrawDeviceView(native.state());
        BoundGeometry inline_geometry;
        const BoundGeometry *selected_geometry = &inline_geometry;
        GeometryEntry *cached_geometry = nullptr;
        auto plan = up ? prepare_inline_geometry(view, *up, vertices, vertex_bytes, indices,
                                                 index_bytes, vp->inputs.data(), vp->inputs.size(),
                                                 inline_geometry, true)
                       : bound_geometry(native, request, *vp, inline_geometry, selected_geometry,
                                        cached_geometry);
        if (plan.status != BoundGeometryStatus::ok) {
            error = "invalid deko3d geometry " + std::to_string(unsigned(plan.status));
            return false;
        }
        const BoundGeometry &geometry = *selected_geometry;
        if (merged && geometry.shader.vertices.instances != 1) {
            error = "merged draws with instances of their own";
            return false;
        }
        const auto instances = merged ? merged->count : geometry.shader.vertices.instances;
        timing.mark(DrawRaster);
        std::array<DkImageView, 4> colors;
        std::array<const DkImageView *, 4> ptrs{};
        DkImageView depth{};
        bool has_depth, has_stencil;
        DkImageFormat depth_image_format = DkImageFormat_None;
        std::uint32_t w, h;
        if (!targets(native, colors, ptrs, depth, has_depth, has_stencil, depth_image_format, w, h,
                     error))
            return false;
        if (!has_depth && std::none_of(ptrs.begin(), ptrs.end(), [](auto p) { return p; }))
            return true;
        RasterPlan raster;
        auto rs =
            capture_cached_raster(view, s, request.type, w, h, fixed_vs && !transformed, raster);
        if (rs.status != RasterStatus::ok) {
            error = "unsupported deko3d raster state " + std::to_string(rs.state) + "=" +
                    std::to_string(rs.value);
            return false;
        }
        timing.mark(DrawConstants);
        // Fixed-function shaders use their own constant layout.
        const unsigned vs_float_count =
            fixed_vs ? fixed_vertex_float_count : std::min(512u, vp->float_limit);
        const unsigned ps_float_count =
            fixed_ps ? fixed_pixel_float_count : std::min(512u, pp->float_limit);
        bool vertex_rebuilt = false, pixel_rebuilt = false;
        auto &vc =
            prepare_constants(s, *vp, false, fixed_vs, raster, vs_float_count, vertex_rebuilt);
        auto &pc = prepare_constants(s, *pp, true, fixed_ps, raster, ps_float_count, pixel_rebuilt);
        if (pixel_rebuilt)
            fixed_pixel_constants_valid = false;
        pc.params[19] = request.type == 1 && s.render_states[156] ? 1.f : 0.f;
        auto &layout = cached_geometry ? cached_geometry->layout : transient_layout;
        if (!cached_geometry)
            layout.valid = false;
        if (!prepare_vertex_layout(layout, geometry, native, up, error))
            return false;
        vc.params[31] = float(layout.packed_mask);
        if (fixed_vs) {
            std::array<unsigned, 12> key{unsigned(transformed), unsigned(has_normal),
                                         unsigned(has_color0), unsigned(has_color1)};
            std::copy(tex_dimensions.begin(), tex_dimensions.end(), key.begin() + 4);
            if (vertex_rebuilt || !fixed_vertex_constants_valid || fixed_vertex_key != key) {
                fixed_vertex_constants_valid = false;
                if (!fixed_vertex_constants(native.state(), s, transformed, has_normal, has_color0,
                                            has_color1, tex_dimensions, vc, error))
                    return false;
                ++draw_constants[0].float_version;
                fixed_vertex_key = key;
                fixed_vertex_constants_valid = true;
            }
            vc.params[20] = transformed ? 1.f : 2.f;
            vc.params[21] = has_color0 ? 1.f : 0.f;
            vc.params[22] = has_color1 ? 1.f : 0.f;
            vc.params[24] = float(raster.x);
            vc.params[25] = float(raster.y);
            vc.params[26] = float(raster.width);
            vc.params[27] = float(raster.height);
            vc.ints[44] = blend_mode == 256 ? 4 : blend_mode == 255 ? 5 : int(blend_mode);
            vc.ints[45] = index_format;
            vc.ints[46] = has_position2;
            vc.ints[47] = has_normal2;
            std::memcpy(&vc.params[28], &s.render_states[170], sizeof(float));
        }
        // D3D9 point sizes are resolved in the vertex stage. The fixed-function
        // path can use a declaration value and eye-space distance.
        float point_size = 1.f, point_min = 1.f, point_max = 64.f;
        if (request.type == 1) {
            std::memcpy(&point_size, &s.render_states[154], sizeof(float));
            std::memcpy(&point_min, &s.render_states[155], sizeof(float));
            std::memcpy(&point_max, &s.render_states[166], sizeof(float));
            if (!std::isfinite(point_size) || !std::isfinite(point_min) ||
                !std::isfinite(point_max) || point_size < 0.f || point_min < 0.f ||
                point_max < point_min || point_min > 64.f) {
                error = "invalid deko3d point size";
                return false;
            }
            point_max = std::min(point_max, 64.f);
        }
        vc.params[3] = point_size;
        vc.params[18] = point_min;
        vc.params[19] = point_max;
        if (fixed_vs) {
            const bool scale = request.type == 1 && !transformed && s.render_states[157];
            vc.params[17] =
                request.type == 1 ? float(1 + unsigned(scale) + 2 * unsigned(has_point_size)) : 0.f;
            vc.ints[48] = std::int32_t(point_attribute);
            if (scale) {
                for (unsigned n = 0; n < 3; ++n) {
                    std::memcpy(&vc.params[4 + n], &s.render_states[158 + n], sizeof(float));
                    if (!std::isfinite(vc.params[4 + n])) {
                        error = "invalid deko3d point scale";
                        return false;
                    }
                }
                vc.params[7] = float(raster.height);
            }
        }
        const bool fast_vs = !fixed_vs && vp->fast_vertex.mode != 0;
        if (fast_vs) {
            const auto &fast = vp->fast_vertex;
            vc.ints[0] = std::int32_t(fast.mode);
            vc.ints[1] = std::int32_t(fast.position);
            std::copy(fast.rows.begin(), fast.rows.end(), vc.ints.begin() + 4);
            std::copy(fast.varyings.begin(), fast.varyings.end(), vc.ints.begin() + 8);
        }
        if (fixed_ps) {
            constexpr unsigned shifts[] = {16, 8, 0, 24};
            pc.ints.fill(0);
            pc.bools.fill(0);
            for (unsigned n = 0; n < 4; ++n)
                pc.params[28 + n] = float((s.render_states[60] >> shifts[n]) & 255u) / 255.f;
            pc.params[18] = s.render_states[29] ? 1.f : 0.f;
            bool wrote_ps_floats = false;
            for (unsigned n = 0; n < stage_count; ++n) {
                const auto &stage = stages[n];
                auto *dst = pc.ints.data() + n * 8;
                for (unsigned k = 0; k < 7; ++k)
                    dst[k] = std::int32_t(stage[k]);
                dst[7] = std::int32_t(stage[7] | (stage[8] << 8));
                const unsigned transform =
                    fixed_vs && !transformed ? s.texture_stage_states[n][24] : 0;
                pc.bools[n] =
                    transform | ((fixed_pixel.ir.sampled_slots & (1u << n)) ? 0x10000u : 0u);
                if (!fixed_pixel_constants_valid) {
                    const unsigned color = s.texture_stage_states[n][32];
                    for (unsigned k = 0; k < 4; ++k)
                        pc.floats[n * 4 + k] = float((color >> shifts[k]) & 255u) / 255.f;
                    wrote_ps_floats = true;
                    if (stage[0] == 22 || stage[0] == 23) {
                        const auto &values = s.texture_stage_states[n];
                        for (unsigned k = 0; k < 4; ++k)
                            std::memcpy(&pc.floats[(8 + n * 2) * 4 + k], &values[7 + k],
                                        sizeof(float));
                        std::memcpy(&pc.floats[(9 + n * 2) * 4], &values[22], sizeof(float));
                        std::memcpy(&pc.floats[(9 + n * 2) * 4 + 1], &values[23], sizeof(float));
                    }
                }
            }
            if (wrote_ps_floats)
                ++draw_constants[1].float_version;
            fixed_pixel_constants_valid = true;
        }
        const bool fast_ps = !fixed_ps && pp->fast_pixel.mode != 0;
        if (fast_ps) {
            const auto &fast = pp->fast_pixel;
            pc.params[28] = float(fast.mode);
            pc.params[29] = float(fast.texcoord);
            pc.params[30] = float(fast.color);
            pc.params[31] = float(fast.sampler);
        }
        timing.mark(DrawTextures);
        phase.set("draw-textures");
        if (!bind_textures(native, *vp, false, vc, error) ||
            !bind_textures(native, *pp, true, pc, error))
            return false;
        if (texture_barrier_pending) {
            texture_read_barrier(texture_vertex_barrier_pending);
            if (metrics)
                ++metric_texture_barriers;
            texture_barrier_pending = false;
            texture_vertex_barrier_pending = false;
        } else if (copy_pending) {
            image_barrier();
        }
        timing.mark(DrawUpload);
        const DkShader *jit_vs = nullptr, *jit_ps = nullptr;
        bool pixel_2d = false;
        bool pixel_simple = false;
        bool pixel_state = false;
#ifdef RECOMP_D3D9_DEKO3D_JIT
        if (!fixed_vs && !fast_vs)
            jit_vs = jit_shader(*vp, false, nullptr, false, false, nullptr, merged != nullptr);
        if (!fixed_ps && !fast_ps) {
            const bool use_2d = pp->ir.sampled_slots && prepared_textures[1].samplers_2d;
            const bool simple_output =
                !raster.draw.alpha_test && !s.render_states[28] && !s.render_states[194];
            PixelState wanted;
            wanted.alpha_func = raster.draw.alpha_test
                                    ? std::uint8_t(raster.draw.alpha_func - 0x0200u + 1u)
                                    : std::uint8_t(0);
            if (wanted.alpha_func == 8 || (wanted.alpha_func == 7 && !raster.draw.alpha_ref))
                wanted.alpha_func = 0;
            wanted.outputs = std::uint8_t(ptrs.size());
            while (wanted.outputs && !ptrs[wanted.outputs - 1])
                --wanted.outputs;
            const bool use_state = state_shaders && !s.render_states[28] && !s.render_states[194] &&
                                   !(request.type == 1 && s.render_states[156]) &&
                                   !(wanted.alpha_func && raster.draw.alpha_ref >= 255);
            const auto kinds = pp->ir.sampled_slots ? prepared_textures[1].sampler_kinds : 0;
            const PixelVariantCache::Key key{
                pp,
                jit_vs ? vp : nullptr,
                jit_frame,
                use_2d,
                simple_output,
                use_state ? kinds | std::uint64_t(pixel_state_key(wanted) >> 16) << 48 | 1ull << 63
                          : 0};
            auto selected = pixel_variants.find(key);
            if (!selected) {
                PixelVariant variant{};
                auto select = [&](bool tex_2d, bool simple) {
                    const auto *shader =
                        jit_shader(*pp, true, jit_vs ? vp : nullptr, tex_2d, simple);
                    if (shader) {
                        const unsigned slot = simple ? (tex_2d ? 4u : 3u) : (tex_2d ? 2u : 1u);
                        variant = {last_jit[slot].gpu, tex_2d, simple};
                    }
                    return shader != nullptr;
                };
                if (use_state) {
                    if (auto *gpu =
                            state_shader(native.state(), *pp, jit_vs ? vp : nullptr, kinds, wanted))
                        variant = {gpu, false, false, true};
                }
                if (!variant.gpu && !(simple_output && use_2d && select(true, true)) &&
                    !(simple_output && select(false, true)) && !(use_2d && select(true, false)))
                    select(false, false);
                // Failed and pending variants are retried on the next frame.
                pixel_variants.insert(key, variant);
                selected = variant;
            }
            if (selected->gpu) {
                selected->gpu->last_used = ++jit_clock;
                jit_ps = &selected->gpu->shader;
                pixel_2d = selected->texture_2d;
                pixel_simple = selected->simple;
                pixel_state = selected->state;
            }
        }
#endif
        std::size_t needed_upload = 1024u * 1024u;
        if (!fixed_vs && !fast_vs && !jit_vs)
            needed_upload += vp->words.size() * sizeof(Word) + 256u;
        if (!fixed_ps && !fast_ps && !jit_ps)
            needed_upload += pp->words.size() * sizeof(Word) + 256u;
        if (up)
            needed_upload += std::min<std::size_t>(vertex_bytes, data_size) +
                             std::min<std::size_t>(index_bytes, data_size) + 512u;
        if (data_offset > data_size * 3 / 4 ||
            (data_offset && needed_upload > data_size - data_offset))
            rotate_batch();
        const auto merged_size = merged ? std::size_t(merged->registers) * merged->count * 16 : 0;
        std::uint32_t merged_offset = 0;
        if (merged && (!jit_vs || !upload(merged->values, merged_size, 256, merged_offset))) {
            error = "missing shader or room for merged draws";
            return false;
        }
        std::uint32_t vcode = 0, pcode = 0, vu = 0, pu = 0, vstate = 0, pstate = 0;
        const auto vs_float_size = std::size_t(vs_float_count) * 4 * sizeof(float);
        const auto ps_float_size = std::size_t(ps_float_count) * 4 * sizeof(float);
        const bool push_vertex = pushed_memory && !fixed_vs && vp->ir.relative_constants;
        if ((!fixed_vs && !fast_vs && !jit_vs && !upload_shader(*vp, vcode)) ||
            (!fixed_ps && !fast_ps && !jit_ps && !upload_shader(*pp, pcode)) ||
            !(push_vertex ? upload_state(0, vc, vstate)
                          : upload_constants(
                                0, vc, vs_float_size, vu, vstate, draw_constants[0].float_version,
                                draw_constants[0].float_hash, fixed_vs ? nullptr : vp)) ||
            !upload_constants(1, pc, ps_float_size, pu, pstate, draw_constants[1].float_version,
                              draw_constants[1].float_hash, fixed_ps ? nullptr : pp)) {
            error = "deko3d shader upload arena exhausted";
            return false;
        }
        if (blend_matrices &&
            !upload_blend_palette(native.state(), s.render_states[167] ? 256 : blend_matrices,
                                  error))
            return false;
        phase.set("draw-geometry");
        DkBufExtents buffers[16]{};
        const auto first_vertex = request.indexed ? geometry.index.first : geometry.first_vertex;
        const auto last_vertex = request.indexed
                                     ? std::uint64_t(geometry.index.last)
                                     : std::uint64_t(first_vertex) + geometry.primitive.count - 1;
        const auto rebased_vertex = std::int64_t(geometry.base_vertex) - first_vertex;
        bool compact_vertices = !up && layout.has_dynamic && last_vertex <= UINT32_MAX &&
                                rebased_vertex >= INT32_MIN && rebased_vertex <= INT32_MAX;
        std::array<BufferWindow, 16> windows{};
        bool useful_window = false;
        for (unsigned slot = 0; compact_vertices && slot < layout.source_count; ++slot) {
            const auto source = layout.sources[slot];
            const auto &binding = s.streams[source];
            const auto &descriptor = layout.descriptors[slot];
            const auto divisor = layout.streams[slot].divisor;
            const auto first = divisor ? 0u : first_vertex;
            const auto last = divisor ? (geometry.shader.vertices.instances - 1) / divisor
                                      : std::uint32_t(last_vertex);
            if (!vertex_buffer_window(descriptor.byte_size, binding.offset, binding.stride, first,
                                      last, windows[source])) {
                compact_vertices = false;
            } else if ((descriptor.usage & dynamic_buffer_usage) &&
                       windows[source].size <= descriptor.byte_size / 4) {
                useful_window = true;
            }
        }
        compact_vertices &= useful_window;
        if (compact_vertices && metrics)
            ++metric_window_draws;
        if (layout.source_count < 16) {
            const float default_attr[4] = {0, 0, 0, 1};
            if (!default_attribute_valid &&
                !upload(default_attr, sizeof(default_attr), 16, default_attribute_offset)) {
                error = "deko3d attribute arena exhausted";
                return false;
            }
            default_attribute_valid = true;
            buffers[layout.source_count] = {address(default_attribute_offset), 16};
        }
        if (up && layout.source_count) {
            std::uint32_t offset = 0;
            if (!upload(vertices, vertex_bytes, 16, offset)) {
                error = "deko3d UP upload exhausted";
                return false;
            }
            buffers[0] = {address(offset), std::uint32_t(vertex_bytes)};
        } else if (!up) {
            for (unsigned slot = 0; slot < layout.source_count; ++slot) {
                const auto source = layout.sources[slot];
                const auto &binding = s.streams[source];
                NativeResourceSnapshot temporary;
                const auto &snap =
                    bound_buffer_snapshot(native.resources(), slot, binding.resource, temporary);
                if (!snap || binding.offset > snap.bytes->size()) {
                    error = "missing D3D9 vertex buffer snapshot";
                    return false;
                }
                DkGpuAddr gpu_address = 0;
                std::size_t bytes;
                if (compact_vertices) {
                    if (!upload_resource_window(binding.resource, snap, windows[source],
                                                gpu_address, error))
                        return false;
                    bytes = windows[source].size;
                } else {
                    if (!upload_resource(binding.resource, snap, gpu_address, error))
                        return false;
                    bytes = snap.bytes->size() - binding.offset;
                    gpu_address += binding.offset;
                }
                buffers[slot] = {gpu_address, std::uint32_t(bytes)};
            }
        }
        DkGpuAddr index_address = 0;
        if (request.indexed) {
            if (up) {
                std::uint32_t index_offset = 0;
                if (!upload(indices, index_bytes, 16, index_offset)) {
                    error = "deko3d index arena exhausted";
                    return false;
                }
                index_address = address(index_offset);
            } else {
                NativeResourceSnapshot temporary;
                const auto &snap =
                    bound_buffer_snapshot(native.resources(), 16, s.indices, temporary);
                const auto unit = geometry.index.gl_type == 0x1403 ? 2u : 4u;
                const BufferWindow window{geometry.index.byte_offset,
                                          std::size_t(geometry.primitive.count) * unit};
                if (!upload_resource_window(s.indices, snap, window, index_address, error))
                    return false;
            }
        }
        timing.mark(DrawCommands);
        phase.set("draw-commands");
        const auto invalidation = (shader_data_dirty ? DkInvalidateFlags_Shader : 0u) |
                                  (descriptors_dirty ? DkInvalidateFlags_Descriptors : 0u) |
                                  (cpu_l2_dirty ? DkInvalidateFlags_L2Cache : 0u);
        if (invalidation) {
            dkCmdBufBarrier(commands, DkBarrier_None, invalidation);
            if (metrics) {
                ++metric_flushes;
                if (shader_data_dirty)
                    ++metric_shader_flushes;
            }
            cpu_l2_dirty = false;
            pushed_count = 0;
        }
        descriptors_dirty = shader_data_dirty = false;
        if (!descriptors_valid || bound_image_count != image_count) {
            dkCmdBufBindImageDescriptorSet(commands, dkMemBlockGetGpuAddr(descriptors),
                                           image_count);
            bound_image_count = image_count;
        }
        if (!descriptors_valid || bound_sampler_count != sampler_count) {
            dkCmdBufBindSamplerDescriptorSet(commands, dkMemBlockGetGpuAddr(samplers),
                                             sampler_count);
            bound_sampler_count = sampler_count;
        }
        descriptors_valid = true;
        bind_resolved_targets();
        const bool full_raster = !raster_gpu_valid || raster_gpu_depth != has_depth ||
                                 raster_gpu_stencil != has_stencil ||
                                 (has_depth && raster_gpu_depth_format != depth_image_format);
        const unsigned raster_changes =
            full_raster ? all_raster_bindings : changed_raster_bindings(gpu_raster, raster);
        if (raster_changes) {
            raster_state(raster, has_depth, has_stencil, depth_image_format, raster_changes);
            raster_gpu_valid = true;
            raster_gpu_depth = has_depth;
            raster_gpu_stencil = has_stencil;
            raster_gpu_depth_format = depth_image_format;
            gpu_raster = raster;
            if (metrics)
                ++metric_raster_binds;
        } else if (metrics) {
            ++metric_raster_reuses;
        }
        const DkShader *shader_stages[] = {
            jit_vs     ? jit_vs
            : fixed_vs ? (blend_mode ? &blend_vertex_shader : &fixed_vertex_shader)
            : fast_vs  ? &fast_vertex
                       : &vertex,
            jit_ps             ? jit_ps
            : fixed_ps         ? (stage_count <= 1 ? &single_fragment : &fixed_fragment)
            : fast_ps          ? &fast_fragment
            : pp->writes_depth ? &depth_fragment
                               : &fragment};
        if (bound_shaders[0] != shader_stages[0] || bound_shaders[1] != shader_stages[1]) {
            dkCmdBufBindShaders(commands, DkStageFlag_Vertex | DkStageFlag_Fragment, shader_stages,
                                2);
            bound_shaders = {shader_stages[0], shader_stages[1]};
        }
        if (push_vertex) {
            push_floats(vc, vs_float_count, draw_constants[0].float_version);
            bind_uniform_at(0, DkStage_Vertex, 0, dkMemBlockGetGpuAddr(pushed_memory),
                            pushed_registers * 16);
        } else {
            bind_uniform(0, DkStage_Vertex, 0, vu, vs_float_size);
        }
        bind_uniform(1, DkStage_Fragment, 0, pu, ps_float_size);
        bind_uniform(2, DkStage_Vertex, 1, vstate, sizeof(Constants) - sizeof(vc.floats));
        bind_uniform(3, DkStage_Fragment, 1, pstate, sizeof(Constants) - sizeof(pc.floats));
        if (merged)
            bind_uniform(4, DkStage_Vertex, 2, merged_offset, merged_size);
        if (!vp->words.empty() && !fast_vs && !jit_vs)
            bind_storage(0, DkStage_Vertex, 0, vcode, vp->words.size() * sizeof(Word));
        if (blend_matrices)
            bind_storage(1, DkStage_Vertex, 1, blend_offset,
                         (s.render_states[167] ? 256 : blend_matrices) * sizeof(BlendMatrix));
        if (!pp->words.empty() && !fast_ps && !jit_ps)
            bind_storage(2, DkStage_Fragment, 0, pcode, pp->words.size() * sizeof(Word));
        bind_vertices(layout, buffers);
        auto prim = static_cast<DkPrimitive>(geometry.primitive.mode);
        if (request.indexed) {
            const auto format =
                geometry.index.gl_type == 0x1403 ? DkIdxFormat_Uint16 : DkIdxFormat_Uint32;
            const auto addr = index_address;
            if (bound_index_address != addr || bound_index_format != format) {
                dkCmdBufBindIdxBuffer(commands, format, addr);
                bound_index_address = addr;
                bound_index_format = format;
            }
            dkCmdBufDrawIndexed(
                commands, prim, geometry.primitive.count, instances, 0,
                compact_vertices ? std::int32_t(rebased_vertex) : geometry.base_vertex, 0);
        } else
            dkCmdBufDraw(commands, prim, geometry.primitive.count, instances,
                         compact_vertices ? 0 : geometry.first_vertex, 0);
        timing.mark(DrawTail);
        pending = true;
        ++draws;
        ++metric_draws;
        const unsigned vs_mode = fixed_vs ? 0u : fast_vs ? 1u : jit_vs ? 3u : 2u;
        const unsigned ps_mode = fixed_ps ? 0u : fast_ps ? 1u : jit_ps ? 3u : 2u;
        if (metrics) {
            ++metric_vertex[vs_mode];
            ++metric_pixel[ps_mode];
            metric_pixel_2d += pixel_2d;
            metric_pixel_simple += pixel_simple;
            metric_pixel_state += pixel_state;
        }
        if (bisect_mode) {
            const std::uint64_t vs_hash =
                fixed_vs ? 0 : trace_hash_bytecode(native.state().shader_bytecode_view(false));
            const std::uint64_t ps_hash =
                fixed_ps ? 0 : trace_hash_bytecode(native.state().shader_bytecode_view(true));
            if (vs_mode == 2)
                note_bisect_interp(false, vs_hash, vp->instruction_count());
            if (ps_mode == 2)
                note_bisect_interp(true, ps_hash, pp->instruction_count());
            BisectOp op;
            op.kind = up ? "draw-up" : "draw";
            op.frame = present_count + 1;
            op.frame_draw = frame_draws;
            op.batch_slot = batch_slot;
            op.batch_draws = draws;
            op.batch_bytes = data_offset;
            op.batch_subs = batch_submissions;
            op.vs_hash = vs_hash;
            op.ps_hash = ps_hash;
            op.vs_mode = vs_mode;
            op.ps_mode = ps_mode;
            op.vs_insts = std::uint32_t(vp->instruction_count());
            op.ps_insts = std::uint32_t(pp->instruction_count());
            op.prim = geometry.primitive.mode;
            op.count = geometry.primitive.count;
            op.instances = geometry.shader.vertices.instances;
            op.base_vertex = geometry.base_vertex;
            op.first_vertex = geometry.first_vertex;
            op.indexed = request.indexed ? 1u : 0u;
            op.idx_bits = request.indexed ? (geometry.index.gl_type == 0x1403 ? 16u : 32u) : 0u;
            op.streams = layout.stream_count;
            op.blend_mats = blend_matrices;
            op.rt0_res = s.render_targets[0].resource;
            op.rt0_w = w;
            op.rt0_h = h;
            if (s.render_targets[0].view) {
                if (auto it = images.find(s.render_targets[0].resource); it != images.end())
                    op.rt0_fmt = std::uint32_t(it->second->format);
            } else {
                op.rt0_fmt = std::uint32_t(
                    direct_present ? DkImageFormat_RGBA8_Unorm
                                   : (backbuffer ? backbuffer->format : DkImageFormat_None));
            }
            for (unsigned n = 0; n < 4; ++n)
                if (ptrs[n])
                    op.mrt_mask |= 1u << n;
            op.depth_res = s.depth_stencil.resource;
            op.depth_fmt = std::uint32_t(depth_image_format);
            op.flags = (raster.draw.blend ? 1u : 0u) | (has_depth && raster.draw.depth ? 2u : 0u) |
                       (has_depth && raster.draw.depth && raster.draw.depth_write ? 4u : 0u) |
                       (has_stencil && raster.draw.stencil ? 8u : 0u) |
                       (raster.draw.cull ? 16u : 0u) | (raster.draw.alpha_test ? 32u : 0u) |
                       (s.render_states[28] ? 64u : 0u) | (copy_pending ? 128u : 0u) |
                       (texture_barrier_pending ? 256u : 0u);
            op.upload_delta =
                data_offset >= bisect_bytes_mark ? data_offset - bisect_bytes_mark : 0;
            unsigned tslot = 0;
            for (unsigned n = 0; n < 16 && tslot < 4; ++n) {
                if (!pp->ir.samples(n))
                    continue;
                const auto &tb = texture_bindings[n];
                op.tex_res[tslot] = tb.resource;
                op.tex_fmt[tslot] = tb.image ? std::uint32_t(tb.image->format) : 0u;
                ++tslot;
            }
            op.tex_count = tslot;
            op.cmd_overflow_count = std::uint32_t(command_overflow[batch_slot].size());
            op.vp_w = raster.width;
            op.vp_h = raster.height;
            op.sc_w = raster.right > raster.left ? raster.right - raster.left : 0;
            op.sc_h = raster.bottom > raster.top ? raster.bottom - raster.top : 0;
            record_bisect_op(op);
            if (bisect_world_active) {
                ++bisect_chunk_draws;
                if (bisect_mode == 1 || bisect_chunk_draws >= 128) {
                    bisect_chunk_draws = 0;
                    bisect_fence(op);
                }
            }
        }
        for (unsigned n = 0; n < s.render_targets.size(); ++n) {
            if (!s.render_targets[n].view || !raster.draw.color_mask[n])
                continue;
            if (resolved_targets.valid) {
                if (auto *image = resolved_targets.color_images[n])
                    mark_image_rendered(image);
            } else
                mark_rendered(s.render_targets[n].resource);
        }
        if (s.depth_stencil.view && ((raster.draw.depth && raster.draw.depth_write) ||
                                     (raster.draw.stencil && raster.draw.stencil_write_mask))) {
            if (resolved_targets.valid) {
                if (auto *image = resolved_targets.depth_image)
                    mark_image_rendered(image);
            } else
                mark_rendered(s.depth_stencil.resource);
        }
        if (trace_active())
            trace_draw_state(native, request, up, vertices, vertex_bytes, indices, index_bytes,
                             geometry, vp, pp, fixed_vs, fast_vs, jit_vs, fixed_ps, fast_ps, jit_ps,
                             raster, vc, vs_float_count, pc, ps_float_count, ptrs, has_depth,
                             depth_image_format, w, h);
        return true;
    }

    static const char *bisect_mode_name(std::uint32_t mode) {
        return mode == 0 ? "fixed" : mode == 1 ? "fast" : mode == 2 ? "interp" : "jit";
    }

    void record_bisect_op(const BisectOp &op) {
        auto &pos = bisect_ring_pos[batch_slot];
        bisect_ring[batch_slot][pos & 15u] = op;
        ++pos;
    }

    void note_bisect_interp(bool pixel, std::uint64_t hash, std::size_t insts) {
        const std::uint64_t key = hash ^ (pixel ? 0x9e3779b97f4a7c15ull : 0ull);
        for (unsigned n = 0; n < bisect_interp_count; ++n)
            if (bisect_interp_seen[n] == key)
                return;
        if (bisect_interp_count < bisect_interp_seen.size())
            bisect_interp_seen[bisect_interp_count++] = key;
        std::uint64_t hits = 0, misses = 0;
#ifdef RECOMP_D3D9_DEKO3D_JIT
        if (jit) {
            hits = jit->cache_hits();
            misses = jit->cache_misses();
        }
#endif
        std::fprintf(stderr,
                     "[deko3d-bisect] INTERP %s hash=%016llx insts=%zu jit_hits=%llu "
                     "jit_misses=%llu frame=%llu\n",
                     pixel ? "ps" : "vs", (unsigned long long)hash, insts, (unsigned long long)hits,
                     (unsigned long long)misses, (unsigned long long)(present_count + 1));
        std::fflush(stderr);
    }

    static void print_bisect_op(const char *tag, const BisectOp &op, double ms) {
        if (std::strcmp(op.kind, "tex-upload") == 0) {
            std::fprintf(stderr,
                         "[deko3d-bisect] %s ms=%.1f kind=%s frame=%llu fd=%u slot=%u "
                         "bd=%u bb=%u bs=%u ovf=%u up=%u res=%u %ux%ux%u d3dfmt=%u\n",
                         tag, ms, op.kind, (unsigned long long)op.frame, op.frame_draw,
                         op.batch_slot, op.batch_draws, op.batch_bytes, op.batch_subs,
                         op.cmd_overflow_count, op.upload_delta, op.tex_copy_res, op.tex_copy_w,
                         op.tex_copy_h, op.tex_copy_d, op.tex_copy_fmt);
            return;
        }
        std::fprintf(stderr,
                     "[deko3d-bisect] %s ms=%.1f kind=%s frame=%llu fd=%u slot=%u "
                     "bd=%u bb=%u bs=%u ovf=%u up=%u "
                     "vs=%016llx(%s,%u) ps=%016llx(%s,%u) "
                     "prim=%u cnt=%u inst=%u idx=%u/%u bv=%d fv=%u str=%u bm=%u "
                     "rt0=%u(%ux%u,fmt=%u,mrt=%x) ds=%u(fmt=%u) fl=%x vp=%ux%u sc=%ux%u "
                     "tex=%u[%u:%u,%u:%u,%u:%u,%u:%u]\n",
                     tag, ms, op.kind, (unsigned long long)op.frame, op.frame_draw, op.batch_slot,
                     op.batch_draws, op.batch_bytes, op.batch_subs, op.cmd_overflow_count,
                     op.upload_delta, (unsigned long long)op.vs_hash, bisect_mode_name(op.vs_mode),
                     op.vs_insts, (unsigned long long)op.ps_hash, bisect_mode_name(op.ps_mode),
                     op.ps_insts, op.prim, op.count, op.instances, op.indexed, op.idx_bits,
                     op.base_vertex, op.first_vertex, op.streams, op.blend_mats, op.rt0_res,
                     op.rt0_w, op.rt0_h, op.rt0_fmt, op.mrt_mask, op.depth_res, op.depth_fmt,
                     op.flags, op.vp_w, op.vp_h, op.sc_w, op.sc_h, op.tex_count, op.tex_res[0],
                     op.tex_fmt[0], op.tex_res[1], op.tex_fmt[1], op.tex_res[2], op.tex_fmt[2],
                     op.tex_res[3], op.tex_fmt[3]);
    }

    void dump_bisect_ring(unsigned slot) const {
        const std::uint32_t total = bisect_ring_pos[slot];
        const std::uint32_t count = std::min<std::uint32_t>(total, 16u);
        for (std::uint32_t n = 0; n < count; ++n) {
            const auto &op = bisect_ring[slot][(total - count + n) & 15u];
            char tag[24];
            std::snprintf(tag, sizeof(tag), "RING[%u/%u]", n + 1, count);
            print_bisect_op(tag, op, -1.0);
        }
    }

    void bisect_fence(const BisectOp &op) {
        if (pending)
            submit();
        const auto start = os_monotonic_ns();
        dkQueueSignalFence(queue, &bisect_fence_obj, true);
        dkQueueFlush(queue);
        bisect_bytes_mark = data_offset;
        constexpr std::int64_t slice_ns = 1000000000ll;
        unsigned seconds = 0;
        {
            GpuCall call(*this, "bisect-fence");
            for (;;) {
                const auto result = dkFenceWait(&bisect_fence_obj, slice_ns);
                if (result == DkResult_Success)
                    break;
                const bool err = dkQueueIsInErrorState(queue);
                if (result != DkResult_Timeout) {
                    std::fprintf(stderr, "[deko3d-bisect] FENCE-ERROR result=%d err_state=%d\n",
                                 int(result), int(err));
                    print_bisect_op("ERR", op, double(os_monotonic_ns() - start) / 1e6);
                    dump_bisect_ring(batch_slot);
                    std::fflush(stderr);
                    if (!err)
                        dkQueueWaitIdle(queue);
                    return;
                }
                ++seconds;
                if (err || seconds == 1 || seconds == 3 || seconds % 5 == 0) {
                    const double elapsed_ms = double(os_monotonic_ns() - start) / 1e6;
                    std::fprintf(stderr, "[deko3d-bisect] TIMEOUT %us err_state=%d\n", seconds,
                                 int(err));
                    print_bisect_op("HANG", op, elapsed_ms);
                    if (seconds == 1)
                        dump_bisect_ring(batch_slot);
                    std::fflush(stderr);
                }
                if (err)
                    return;
            }
        }
        const double ms = double(os_monotonic_ns() - start) / 1e6;
        if (ms > bisect_max_op_ms)
            bisect_max_op_ms = ms;
        if (seconds > 0 || (ms >= 50.0 && bisect_slow_logged < 200)) {
            ++bisect_slow_logged;
            print_bisect_op(seconds > 0 ? "LATE-OK" : "SLOW", op, ms);
            std::fflush(stderr);
        }
        if (std::strcmp(op.kind, "draw") == 0 || std::strcmp(op.kind, "draw-up") == 0) {
            ++bisect_ok_logged;
            if ((bisect_ok_logged & 255u) == 0) {
                std::fprintf(stderr,
                             "[deko3d-bisect] HEARTBEAT frame=%llu fd=%u ok=%u max_ms=%.2f "
                             "slot=%u bd=%u bb=%u\n",
                             (unsigned long long)op.frame, op.frame_draw, bisect_ok_logged,
                             bisect_max_op_ms, batch_slot, draws, data_offset);
                std::fflush(stderr);
            }
        }
    }

    static std::uint64_t trace_hash_bytecode(const std::vector<std::uint32_t> *bc) {
        if (!bc || bc->empty())
            return 0;
        std::uint64_t hash = 14695981039346656037ull;
        for (std::uint32_t word : *bc) {
            hash ^= word;
            hash *= 1099511628211ull;
        }
        return hash;
    }

    static unsigned trace_format_bpp(DkImageFormat format) {
        switch (format) {
        case DkImageFormat_R8_Unorm:
            return 1;
        case DkImageFormat_RGB565_Unorm:
        case DkImageFormat_BGR565_Unorm:
        case DkImageFormat_RG8_Unorm:
        case DkImageFormat_RG8_Snorm:
        case DkImageFormat_R16_Unorm:
        case DkImageFormat_R16_Float:
            return 2;
        case DkImageFormat_BGRA8_Unorm:
        case DkImageFormat_RGBA8_Unorm:
        case DkImageFormat_RGBA8_Snorm:
        case DkImageFormat_RG16_Unorm:
        case DkImageFormat_RGB10A2_Unorm:
        case DkImageFormat_RG16_Float:
        case DkImageFormat_R32_Float:
            return 4;
        case DkImageFormat_RGBA16_Unorm:
        case DkImageFormat_RGBA16_Float:
        case DkImageFormat_RG32_Float:
            return 8;
        case DkImageFormat_RGBA32_Float:
            return 16;
        default:
            return 0;
        }
    }

    bool trace_active() const {
        return draw_trace && (present_count + 1) == draw_trace_target && draw_trace_logged < 80;
    }

    void trace_read_target(const DkImageView &view, DkImageFormat fmt, std::uint32_t w,
                           std::uint32_t h) {
        const unsigned bpp = trace_format_bpp(fmt);
        if (!bpp || !w || !h) {
            std::fprintf(stderr, "  readback=skip(fmt=%u,%ux%u)\n", unsigned(fmt), w, h);
            return;
        }
        const std::uint64_t bytes64 = std::uint64_t(w) * h * bpp;
        if (!bytes64 || bytes64 > 16u * 1024u * 1024u) {
            std::fprintf(stderr, "  readback=skip(bytes=%llu)\n", (unsigned long long)bytes64);
            return;
        }
        const auto bytes = std::uint32_t(bytes64);
        auto readback = block(device, aligned(bytes, 256),
                              DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
        if (!readback) {
            std::fprintf(stderr, "  readback=alloc_failed\n");
            return;
        }
        DkImageRect rect{0, 0, 0, w, h, 1};
        DkCopyBuf dst{dkMemBlockGetGpuAddr(readback), 0, 0};
        image_barrier();
        dkCmdBufCopyImageToBuffer(commands, &view, &rect, &dst, 0);
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        pending = true;
        submit();
        dkQueueWaitIdle(queue);
        const auto *px = static_cast<const std::uint8_t *>(dkMemBlockGetCpuAddr(readback));
        const bool is_bgra = fmt == DkImageFormat_BGRA8_Unorm;
        const bool is_rgba = fmt == DkImageFormat_RGBA8_Unorm;
        std::uint64_t nz_any = 0, nz_rgb = 0, nz_a = 0;
        std::uint32_t min_x = w, min_y = h, max_x = 0, max_y = 0;
        for (std::uint32_t y = 0; y < h; ++y) {
            for (std::uint32_t x = 0; x < w; ++x) {
                const auto *p = px + (std::size_t(y) * w + x) * bpp;
                bool any = false;
                for (unsigned k = 0; k < bpp; ++k)
                    any |= p[k] != 0;
                if (any) {
                    ++nz_any;
                    if (x < min_x)
                        min_x = x;
                    if (y < min_y)
                        min_y = y;
                    if (x > max_x)
                        max_x = x;
                    if (y > max_y)
                        max_y = y;
                }
                if (is_bgra || is_rgba) {
                    if (p[0] || p[1] || p[2])
                        ++nz_rgb;
                    if (p[3])
                        ++nz_a;
                }
            }
        }
        auto fmt_px = [&](std::uint32_t x, std::uint32_t y) {
            const auto *p = px + (std::size_t(y) * w + x) * bpp;
            if (is_bgra || is_rgba) {
                const unsigned r = is_bgra ? p[2] : p[0], g = p[1], b = is_bgra ? p[0] : p[2],
                               a = p[3];
                return (r << 24) | (g << 16) | (b << 8) | a;
            }
            unsigned v = 0;
            for (unsigned k = 0; k < std::min(bpp, 4u); ++k)
                v = (v << 8) | p[k];
            return v;
        };
        if (nz_any)
            std::fprintf(stderr,
                         "  readback=%ux%u fmt=%u nz_any=%llu nz_rgb=%llu nz_a=%llu "
                         "bbox=(%u,%u)-(%u,%u) tl=%08x c=%08x re=%08x be=%08x br=%08x\n",
                         w, h, unsigned(fmt), (unsigned long long)nz_any,
                         (unsigned long long)nz_rgb, (unsigned long long)nz_a, min_x, min_y, max_x,
                         max_y, fmt_px(0, 0), fmt_px(w / 2, h / 2), fmt_px(w - 1, h / 2),
                         fmt_px(w / 2, h - 1), fmt_px(w - 1, h - 1));
        else
            std::fprintf(stderr, "  readback=%ux%u fmt=%u nz_any=0 (empty)\n", w, h, unsigned(fmt));
        dkMemBlockDestroy(readback);
        invalidate_bindings();
        raster_gpu_valid = false;
        cpu_l2_dirty = true;
    }

    void trace_draw_state(const d3d9_gl::NativeD3d9Device &native,
                          const d3d9_gl::BoundDrawRequest &request,
                          const d3d9_gl::InlineDrawRequest *up, const std::uint8_t *vertices,
                          std::size_t vertex_bytes, const std::uint8_t *indices,
                          std::size_t index_bytes, const d3d9_gl::BoundGeometry &geometry,
                          const ShaderProgram *vp, const ShaderProgram *pp, bool fixed_vs,
                          bool fast_vs, const DkShader *jit_vs, bool fixed_ps, bool fast_ps,
                          const DkShader *jit_ps, const d3d9_gl::RasterPlan &raster,
                          const Constants &vc, unsigned vs_float_count, const Constants &pc,
                          unsigned ps_float_count, const std::array<const DkImageView *, 4> &ptrs,
                          bool has_depth, DkImageFormat depth_image_format, std::uint32_t w,
                          std::uint32_t h) {
        const auto &s = native.state().snapshot();
        const auto &rd = raster.draw;
        const auto rt0 = s.render_targets[0];
        DkImageFormat rt0_fmt = DkImageFormat_None;
        if (rt0.view) {
            if (auto it = images.find(rt0.resource); it != images.end())
                rt0_fmt = it->second->format;
        } else {
            rt0_fmt = direct_present ? DkImageFormat_RGBA8_Unorm
                                     : (backbuffer ? backbuffer->format : DkImageFormat_None);
        }
        const auto vs_hash =
            fixed_vs ? 0ull : trace_hash_bytecode(native.state().shader_bytecode_view(false));
        const auto ps_hash =
            fixed_ps ? 0ull : trace_hash_bytecode(native.state().shader_bytecode_view(true));
        const char *vs_kind = fixed_vs ? "fixed" : fast_vs ? "fast" : jit_vs ? "jit" : "interp";
        const char *ps_kind = fixed_ps ? "fixed" : fast_ps ? "fast" : jit_ps ? "jit" : "interp";
        std::fprintf(
            stderr,
            "[deko3d-trace] f=%llu #%llu draw prim=%u count=%u idx=%d up=%d base=%d inst=%u "
            "rt0=%ux%u fmt=%u res=%u back=%d depth=%d:%u\n",
            (unsigned long long)(present_count + 1), (unsigned long long)draw_trace_logged++,
            request.type, geometry.primitive.count, int(request.indexed), int(up != nullptr),
            request.indexed ? geometry.base_vertex : int(geometry.first_vertex),
            geometry.shader.vertices.instances, w, h, unsigned(rt0_fmt), rt0.resource,
            int(!rt0.view), int(has_depth), unsigned(depth_image_format));
        std::fprintf(stderr,
                     "  vp=(%u,%u,%u,%u,%.3f,%.3f) sc=(%u,%u,%u,%u) cull=%d:%x:%x "
                     "z=%d:%d:%x blend=%d:%x/%x:%x/%x:%x/%x mask=%x%x%x%x atest=%d:%x:%u\n",
                     raster.x, raster.y, raster.width, raster.height, double(raster.min_z),
                     double(raster.max_z), raster.left, raster.top, raster.right - raster.left,
                     raster.bottom - raster.top, int(rd.cull), rd.front_face, rd.cull_face,
                     int(rd.depth), int(rd.depth_write), rd.depth_func, int(rd.blend), rd.src_rgb,
                     rd.dst_rgb, rd.src_alpha, rd.dst_alpha, rd.rgb_op, rd.alpha_op,
                     rd.color_mask[0], rd.color_mask[1], rd.color_mask[2], rd.color_mask[3],
                     int(rd.alpha_test), rd.alpha_func, rd.alpha_ref);
        std::fprintf(stderr,
                     "  vs=%s hash=%016llx insns=%u fcnt=%u p01=(%.6f,%.6f) "
                     "ps=%s hash=%016llx insns=%u fcnt=%u fast_mode=%u sampled=%x p4x=%.1f\n",
                     vs_kind, (unsigned long long)vs_hash, vp->instruction_count(), vs_float_count,
                     double(vc.params[0]), double(vc.params[1]), ps_kind,
                     (unsigned long long)ps_hash, pp->instruction_count(), ps_float_count,
                     pp->fast_pixel.mode, unsigned(pp->ir.sampled_slots), double(pc.params[16]));
        for (unsigned n = 0; n < 16; ++n) {
            if (!pp->ir.samples(n))
                continue;
            const auto &b = texture_bindings[n];
            if ((pc.flags[n] & 4u) || !b.resource) {
                std::fprintf(stderr, "  t%u=null(flags=%u)\n", n, pc.flags[n]);
                continue;
            }
            d3d9_gl::NativeResourceDescriptor desc{};
            native.resources().descriptor(b.resource, desc);
            const auto tsnap = native.resources().texture_snapshot(b.resource, 0, 0);
            int snap_nz = -1;
            if (tsnap && tsnap.bytes && !tsnap.bytes->empty()) {
                snap_nz = 0;
                const std::size_t limit = std::min<std::size_t>(tsnap.bytes->size(), 65536u);
                for (std::size_t k = 0; k < limit; ++k) {
                    if ((*tsnap.bytes)[k]) {
                        snap_nz = 1;
                        break;
                    }
                }
            }
            std::fprintf(stderr,
                         "  t%u=res%u %ux%ux%u d3dfmt=%u lvl=%u flags=%u srgb=%u addr=%u/%u "
                         "snap=%zu(nz=%d)\n",
                         n, b.resource, desc.width, desc.height, desc.depth, desc.format, b.lod,
                         pc.flags[n], b.states[11], b.states[1], b.states[2],
                         tsnap && tsnap.bytes ? tsnap.bytes->size() : std::size_t(0), snap_nz);
        }
        for (unsigned i = 0; i < geometry.shader.vertices.count; ++i) {
            if (geometry.shader.locations[i] != 0)
                continue;
            const auto &a = geometry.shader.vertices.attributes[i];
            if (a.format.gl_type != 0x1406)
                break;
            const std::uint8_t *vsrc = nullptr;
            std::size_t vsize = 0;
            std::uint32_t stride = 0;
            if (up) {
                vsrc = vertices;
                vsize = vertex_bytes;
                stride = up->stride;
            } else {
                const auto &sb = s.streams[a.stream];
                auto snap = native.resources().buffer_snapshot(sb.resource);
                if (snap.bytes && snap.bytes->size() > sb.offset) {
                    vsrc = snap.bytes->data() + sb.offset;
                    vsize = snap.bytes->size() - sb.offset;
                    stride = sb.stride;
                }
            }
            const auto base = up ? 0u : s.streams[a.stream].offset;
            const std::size_t attr_off = a.offset >= base ? a.offset - base : 0;
            const unsigned comps = std::min(unsigned(a.format.components), 4u);
            if (vsrc && stride && comps >= 1 && comps <= 4) {
                std::uint32_t idx_vals[3] = {geometry.first_vertex, geometry.first_vertex + 1,
                                             geometry.first_vertex + 2};
                if (request.indexed) {
                    const std::uint8_t *isrc = nullptr;
                    std::size_t isize = 0;
                    if (up) {
                        isrc = indices;
                        isize = index_bytes;
                    } else {
                        auto isnap = native.resources().buffer_snapshot(s.indices);
                        if (isnap.bytes && isnap.bytes->size() > geometry.index.byte_offset) {
                            isrc = isnap.bytes->data() + geometry.index.byte_offset;
                            isize = isnap.bytes->size() - geometry.index.byte_offset;
                        }
                    }
                    const bool u16 = geometry.index.gl_type == 0x1403;
                    const std::size_t isz = u16 ? 2 : 4;
                    for (unsigned k = 0; k < 3; ++k) {
                        if (isrc && (k + 1) * isz <= isize) {
                            if (u16) {
                                std::uint16_t v16;
                                std::memcpy(&v16, isrc + k * 2, 2);
                                idx_vals[k] = std::uint32_t(int(v16) + geometry.base_vertex);
                            } else {
                                std::uint32_t v32;
                                std::memcpy(&v32, isrc + k * 4, 4);
                                idx_vals[k] = std::uint32_t(int(v32) + geometry.base_vertex);
                            }
                        }
                    }
                }
                std::fprintf(stderr, "  pos0(stride=%u,off=%zu,c=%u):", stride, attr_off, comps);
                for (unsigned k = 0; k < 3; ++k) {
                    const std::size_t off = std::size_t(idx_vals[k]) * stride + attr_off;
                    if (off + comps * 4 <= vsize) {
                        float f[4]{};
                        std::memcpy(f, vsrc + off, comps * 4);
                        std::fprintf(stderr, " v%u=(%.3f,%.3f,%.3f,%.3f)", idx_vals[k],
                                     double(f[0]), double(f[1]), double(f[2]), double(f[3]));
                    }
                }
                std::fprintf(stderr, "\n");
            }
            break;
        }
        if (vs_float_count) {
            const unsigned nshow = std::min(vs_float_count, 4u);
            std::fprintf(stderr, "  vc0..%u:", nshow - 1);
            for (unsigned k = 0; k < nshow; ++k)
                std::fprintf(stderr, " (%.3f,%.3f,%.3f,%.3f)", double(vc.floats[k * 4]),
                             double(vc.floats[k * 4 + 1]), double(vc.floats[k * 4 + 2]),
                             double(vc.floats[k * 4 + 3]));
            std::fprintf(stderr, "\n");
        }
        if (ptrs[0])
            trace_read_target(*ptrs[0], rt0_fmt, w, h);
        std::fflush(stderr);
    }
};

Renderer::Renderer(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Renderer::~Renderer() = default;
std::unique_ptr<Renderer> Renderer::create(std::uint32_t width, std::uint32_t height,
                                           std::uint32_t color, std::uint32_t depth,
                                           std::string &error) {
    auto impl = std::make_unique<Impl>();
    if (!impl->init(width, height, color, depth, error))
        return {};
    return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
}

bool Renderer::draw(const d3d9_gl::NativeD3d9Device &device,
                    const d3d9_gl::BoundDrawRequest &request, std::string &error) {
    return impl_->draw(device, request, nullptr, nullptr, 0, nullptr, 0, error);
}
const std::vector<std::uint16_t> *
Renderer::merged_registers(const d3d9_gl::NativeD3d9Device &device) {
#ifdef RECOMP_D3D9_DEKO3D_JIT
    const auto *merged = impl_->merged_program(device.state());
    return merged ? &merged->registers : nullptr;
#else
    return nullptr;
#endif
}
bool Renderer::draw_merged(const d3d9_gl::NativeD3d9Device &device,
                           const d3d9_gl::BoundDrawRequest &request, const MergedDraws &draws,
                           std::string &error) {
#ifdef RECOMP_D3D9_DEKO3D_JIT
    const auto *merged = impl_->merged_program(device.state());
    if (!merged)
        return false;
    MergedDraws now = draws;
    now.registers = std::uint32_t(merged->registers.size());
    std::vector<float> values;
    if (!merged->defined.empty()) {
        const auto each = merged->registers.size() * 4;
        values.assign(draws.values, draws.values + each * draws.count);
        for (std::size_t n = 0; n < draws.count; ++n)
            for (const auto &[place, value] : merged->defined)
                std::copy(value.begin(), value.end(), values.begin() + n * each + place);
        now.values = values.data();
    }
    return impl_->draw(device, request, nullptr, nullptr, 0, nullptr, 0, error, &now);
#else
    return false;
#endif
}
bool Renderer::draw_inline(const d3d9_gl::NativeD3d9Device &device,
                           const d3d9_gl::InlineDrawRequest &request, const std::uint8_t *vertices,
                           std::size_t vertex_bytes, const std::uint8_t *indices,
                           std::size_t index_bytes, std::string &error) {
    d3d9_gl::BoundDrawRequest bound{
        request.type,       request.primitive_count, request.indexed, 0, 0,
        request.min_vertex, request.num_vertices};
    return impl_->draw(device, bound, &request, vertices, vertex_bytes, indices, index_bytes,
                       error);
}
bool Renderer::clear(const d3d9_gl::NativeD3d9Device &device, std::uint32_t flags,
                     std::uint32_t color, float z, std::uint32_t stencil, const Rect *rects,
                     std::size_t count, std::string &error) {
    Impl::RenderPhase phase(*impl_, "clear");
    if (impl_->batch_draws_full())
        impl_->rotate_batch();
    std::array<DkImageView, 4> colors;
    std::array<const DkImageView *, 4> ptrs{};
    DkImageView depth{};
    bool has_depth, has_stencil;
    DkImageFormat depth_image_format = DkImageFormat_None;
    std::uint32_t width, height;
    if (!impl_->targets(device, colors, ptrs, depth, has_depth, has_stencil, depth_image_format,
                        width, height, error))
        return false;
    if ((flags & 6u) && !has_depth) {
        error = "depth clear without depth target";
        return false;
    }
    if ((flags & 4u) && !has_stencil) {
        error = "stencil clear without stencil target";
        return false;
    }
    if (!has_depth && std::none_of(ptrs.begin(), ptrs.end(), [](auto p) { return p; }))
        return true;
    impl_->raster_gpu_valid = false;
    if (impl_->copy_pending)
        impl_->image_barrier();
    const auto vp = device.state().get_viewport();
    impl_->bind_resolved_targets();
    const float rgba[] = {float((color >> 16) & 255) / 255.f, float((color >> 8) & 255) / 255.f,
                          float(color & 255) / 255.f, float(color >> 24) / 255.f};
    for (std::size_t n = 0; n < (count ? count : 1); ++n) {
        std::int64_t left = vp.x, top = vp.y, right = left + vp.width, bottom = top + vp.height;
        if (count) {
            left = std::max<std::int64_t>(left, rects[n].left);
            top = std::max<std::int64_t>(top, rects[n].top);
            right = std::min<std::int64_t>(right, rects[n].right);
            bottom = std::min<std::int64_t>(bottom, rects[n].bottom);
        }
        left = std::clamp<std::int64_t>(left, 0, width);
        top = std::clamp<std::int64_t>(top, 0, height);
        right = std::clamp<std::int64_t>(right, 0, width);
        bottom = std::clamp<std::int64_t>(bottom, 0, height);
        if (right <= left || bottom <= top)
            continue;
        DkScissor sc{std::uint32_t(left), std::uint32_t(top), std::uint32_t(right - left),
                     std::uint32_t(bottom - top)};
        dkCmdBufSetScissors(impl_->commands, 0, &sc, 1);
        if (flags & 1u)
            for (unsigned i = 0; i < 4; ++i)
                if (ptrs[i])
                    dkCmdBufClearColor(impl_->commands, i, DkColorMask_RGBA, rgba);
        if (flags & 6u)
            dkCmdBufClearDepthStencil(impl_->commands, (flags & 2u) != 0, z, (flags & 4u) ? 255 : 0,
                                      std::uint8_t(stencil));
    }
    impl_->pending = true;
    ++impl_->draws;
    if (impl_->bisect_mode) {
        Impl::BisectOp op;
        op.kind = "clear";
        op.frame = impl_->present_count + 1;
        op.frame_draw = impl_->frame_draws;
        op.batch_slot = impl_->batch_slot;
        op.batch_draws = impl_->draws;
        op.batch_bytes = impl_->data_offset;
        op.batch_subs = impl_->batch_submissions;
        op.rt0_w = width;
        op.rt0_h = height;
        op.depth_fmt = std::uint32_t(depth_image_format);
        op.flags = flags;
        op.cmd_overflow_count = std::uint32_t(impl_->command_overflow[impl_->batch_slot].size());
        impl_->record_bisect_op(op);
        if (impl_->bisect_world_active && impl_->bisect_mode == 1)
            impl_->bisect_fence(op);
    }
    const auto &state = device.state().snapshot();
    if (flags & 1u)
        for (const auto &t : state.render_targets)
            if (t.view)
                impl_->mark_rendered(t.resource);
    if ((flags & 6u) && state.depth_stencil.view)
        impl_->mark_rendered(state.depth_stencil.resource);
    if (impl_->trace_active()) {
        const auto rt0 = state.render_targets[0];
        DkImageFormat rt0_fmt = DkImageFormat_None;
        if (rt0.view) {
            if (auto it = impl_->images.find(rt0.resource); it != impl_->images.end())
                rt0_fmt = it->second->format;
        } else {
            rt0_fmt = impl_->direct_present
                          ? DkImageFormat_RGBA8_Unorm
                          : (impl_->backbuffer ? impl_->backbuffer->format : DkImageFormat_None);
        }
        std::fprintf(stderr,
                     "[deko3d-trace] f=%llu #%llu clear flags=%x color=%08x z=%.3f st=%u rects=%zu "
                     "rt0=%ux%u fmt=%u res=%u back=%d vp=(%d,%d,%u,%u)\n",
                     (unsigned long long)(impl_->present_count + 1),
                     (unsigned long long)impl_->draw_trace_logged++, flags, color, double(z),
                     stencil, count, width, height, unsigned(rt0_fmt), rt0.resource, int(!rt0.view),
                     int(vp.x), int(vp.y), unsigned(vp.width), unsigned(vp.height));
        if (ptrs[0])
            impl_->trace_read_target(*ptrs[0], rt0_fmt, width, height);
        std::fflush(stderr);
    }
    return true;
}
bool Renderer::present(std::string &error) {
    auto &i = *impl_;
    const auto present_start = i.metrics ? os_monotonic_ns() : 0;
#ifdef RECOMP_D3D9_DEKO3D_JIT
    ++i.jit_frame;
#endif
    Impl::RenderPhase phase(i, "present");
    if (i.batch_submissions >= 128)
        i.rotate_batch();
    i.trim_images();
    i.finish_texture_check();
    i.start_texture_check();
    if (dkQueueIsInErrorState(i.queue)) {
        error = "deko3d queue entered an error state";
        return false;
    }
    if (i.timing_waiting) {
        const auto result = dkFenceWait(&i.timing_fence, 0);
        if (result == DkResult_Success) {
            const auto *reports =
                static_cast<const volatile std::uint64_t *>(dkMemBlockGetCpuAddr(i.timing_memory));
            const auto begin = reports[1], end = reports[3];
            if (end > begin)
                i.timing_ns = dkTimestampToNs(end - begin);
            const auto *passes = reports + 4;
            for (unsigned n = 0; n < i.timing_pass_count; ++n) {
                const auto from = passes[n * 2 + 1], to = passes[n * 2 + 3];
                i.timing_pass_ns[n] = to > from ? dkTimestampToNs(to - from) : 0;
                i.timing_pass_fragments[n] = passes[n * 2 + 2] - passes[n * 2];
            }
            i.timing_waiting = false;
        } else if (result != DkResult_Timeout) {
            i.timing_waiting = false;
            i.timing_failed = true;
        }
    }
    int slot = i.direct_slot;
    if (i.direct_present) {
        DkImageView view;
        if (!i.backbuffer_view(view, error))
            return false;
        slot = i.direct_slot;
    } else {
        const auto acquire_start = i.metrics ? os_monotonic_ns() : 0;
        {
            Impl::GpuCall call(i, "acquire-image");
            SchedRenderWait release;
            slot = dkQueueAcquireImage(i.queue, i.swapchain);
        }
        if (acquire_start)
            i.metric_acquire_ns += os_monotonic_ns() - acquire_start;
    }
    if (slot < 0 || slot >= 3) {
        error = "deko3d swapchain acquire failed";
        return false;
    }
    DkImageView dst;
    dkImageViewDefaults(&dst, &i.swap_images[slot]);
    DkImageRect rect{0, 0, 0, i.width, i.height, 1};
    const bool finish_timing = i.timing_recording;
    if (finish_timing) {
        dkCmdBufReportCounter(i.commands, DkCounter_Timestamp,
                              dkMemBlockGetGpuAddr(i.timing_memory) + 16);
        dkCmdBufReportCounter(i.commands, DkCounter_FragmentShaderInvocations,
                              dkMemBlockGetGpuAddr(i.timing_memory) + 32 +
                                  i.timing_pass_count * 16);
        i.timing_draws = i.frame_draws;
        i.timing_recording = false;
    }
    if (!i.direct_present) {
        i.image_barrier();
        dkCmdBufBlitImage(i.commands, &i.backbuffer->view, &rect, &dst, &rect,
                          DkBlitFlag_FilterNearest, 0);
        i.copy_pending = true;
        i.pending = true;
    }
    i.draw_cursor(dst);
    i.submit();
    if (i.bisect_world_active && i.bisect_mode == 1) {
        Impl::BisectOp op;
        op.kind = "present-blit";
        op.frame = i.present_count + 1;
        op.frame_draw = i.frame_draws;
        op.batch_slot = i.batch_slot;
        op.batch_draws = i.draws;
        op.batch_bytes = i.data_offset;
        op.batch_subs = i.batch_submissions;
        op.rt0_w = i.width;
        op.rt0_h = i.height;
        op.cmd_overflow_count = std::uint32_t(i.command_overflow[i.batch_slot].size());
        i.record_bisect_op(op);
        i.bisect_fence(op);
    }
    if (finish_timing) {
        dkQueueSignalFence(i.queue, &i.timing_fence, true);
        i.timing_waiting = true;
    }
    i.capture_images(dst);
    ++i.present_count;
    i.frame_draws = 0;
    i.bisect_chunk_draws = 0;
    {
        Impl::GpuCall call(i, "present-image");
        SchedRenderWait release;
        dkQueuePresentImage(i.queue, i.swapchain, slot);
    }
    if (i.direct_present) {
        i.direct_slot = -1;
        i.targets_valid = false;
        i.resolved_targets.valid = false;
    }
    if (phase.active) {
        i.watchdog_present_ns.store(os_monotonic_ns());
        ++i.watchdog_frames;
    }
    if (present_start)
        i.metric_present_ns += os_monotonic_ns() - present_start;
    if (i.metrics) {
        const auto now = os_monotonic_ns();
        if (!i.metric_start)
            i.metric_start = now;
        if (++i.metric_frames >= 120 || now - i.metric_start >= 5000000000ull) {
            const auto elapsed = now - i.metric_start;
            std::uint64_t jit_cache_hits = 0, jit_cache_misses = 0;
#ifdef RECOMP_D3D9_DEKO3D_JIT
            if (i.jit) {
                jit_cache_hits = i.jit->cache_hits();
                jit_cache_misses = i.jit->cache_misses();
            }
#endif
            std::fprintf(
                stderr,
                "[deko3d] frames=%llu wall_ms=%.3f gpu_sample_ms=%.3f draws=%llu upload_bytes=%llu "
                "batch_waits=%llu target_binds=%llu vertex_binds=%llu cache_flushes=%llu "
                "raster_binds/reuses=%llu/%llu "
                "shader_flushes=%llu "
                "constant_hits/misses=%llu/%llu "
                "texture_barriers=%llu texture_cache_hits/misses=%llu/%llu "
                "draw_cpu_sample_us=%.3f draw_cpu_samples=%llu present_cpu_ms=%.3f "
                "batch_wait_ms=%.3f acquire_ms=%.3f "
                "index_hits=%llu index_scans=%llu geometry_hits=%llu geometry_misses=%llu "
                "query_issues/polls/pending/flushes=%llu/%llu/%llu/%llu query_pages=%zu "
                "jit_cache_hits_total=%llu "
                "jit_cache_misses_total=%llu "
                "shaders=%zu images=%zu descriptors=%u samplers=%u resident_buffers=%zu "
                "resident_bytes=%zu resident_hits/uploads/fallbacks=%llu/%llu/%llu "
                "window_hits/uploads/bytes/draws=%llu/%llu/%llu/%llu "
                "sparse_uniform_written/reserved=%llu/%llu "
                "push_draws/ranges/bytes=%llu/%llu/%llu cpu_clean_bytes=%llu "
                "vs_fixed/fast/interp/jit=%llu/%llu/%llu/%llu "
                "ps_fixed/fast/interp/jit=%llu/%llu/%llu/%llu ps_2d=%llu ps_simple=%llu "
                "ps_state=%llu\n",
                (unsigned long long)i.metric_frames, double(elapsed) / (1e6 * i.metric_frames),
                i.timing_ns ? double(i.timing_ns) / 1e6 : -1.0, (unsigned long long)i.metric_draws,
                (unsigned long long)i.metric_bytes, (unsigned long long)i.metric_waits,
                (unsigned long long)i.metric_target_binds,
                (unsigned long long)i.metric_vertex_binds, (unsigned long long)i.metric_flushes,
                (unsigned long long)i.metric_raster_binds,
                (unsigned long long)i.metric_raster_reuses,
                (unsigned long long)i.metric_shader_flushes,
                (unsigned long long)i.metric_constant_hits,
                (unsigned long long)i.metric_constant_misses,
                (unsigned long long)i.metric_texture_barriers,
                (unsigned long long)i.metric_texture_hits,
                (unsigned long long)i.metric_texture_misses,
                i.metric_draw_samples ? double(i.metric_draw_ns) / (1000. * i.metric_draw_samples)
                                      : -1.,
                (unsigned long long)i.metric_draw_samples, double(i.metric_present_ns) / 1e6,
                double(i.metric_wait_ns) / 1e6, double(i.metric_acquire_ns) / 1e6,
                (unsigned long long)i.metric_index_hits, (unsigned long long)i.metric_index_scans,
                (unsigned long long)i.metric_geometry_hits,
                (unsigned long long)i.metric_geometry_misses,
                (unsigned long long)i.metric_query_issues, (unsigned long long)i.metric_query_polls,
                (unsigned long long)i.metric_query_pending,
                (unsigned long long)i.metric_query_flushes, i.query_pages.size(),
                (unsigned long long)jit_cache_hits, (unsigned long long)jit_cache_misses,
                i.shaders.size(), i.images.size(), i.image_count, i.sampler_count,
                i.resident_buffers.size(), i.resident_bytes,
                (unsigned long long)i.metric_resident_hits,
                (unsigned long long)i.metric_resident_uploads,
                (unsigned long long)i.metric_resident_fallbacks,
                (unsigned long long)i.metric_window_hits,
                (unsigned long long)i.metric_window_uploads,
                (unsigned long long)i.metric_window_bytes,
                (unsigned long long)i.metric_window_draws,
                (unsigned long long)i.metric_sparse_bytes,
                (unsigned long long)i.metric_sparse_reserved,
                (unsigned long long)i.metric_push_draws, (unsigned long long)i.metric_push_ranges,
                (unsigned long long)i.metric_push_bytes, (unsigned long long)i.metric_clean_bytes,
                (unsigned long long)i.metric_vertex[0], (unsigned long long)i.metric_vertex[1],
                (unsigned long long)i.metric_vertex[2], (unsigned long long)i.metric_vertex[3],
                (unsigned long long)i.metric_pixel[0], (unsigned long long)i.metric_pixel[1],
                (unsigned long long)i.metric_pixel[2], (unsigned long long)i.metric_pixel[3],
                (unsigned long long)i.metric_pixel_2d, (unsigned long long)i.metric_pixel_simple,
                (unsigned long long)i.metric_pixel_state);
            if (i.stage_timing && i.metric_draw_samples) {
                const auto us = [&](Impl::DrawStage stage) {
                    return double(i.metric_draw_stage_ns[stage]) / (1000. * i.metric_draw_samples);
                };
                std::fprintf(stderr,
                             "[deko3d-stages] samples=%llu prepare_us=%.2f shaders_us=%.2f "
                             "geometry_us=%.2f raster_us=%.2f constants_us=%.2f textures_us=%.2f "
                             "upload_us=%.2f commands_us=%.2f tail_us=%.2f\n",
                             (unsigned long long)i.metric_draw_samples, us(Impl::DrawPrepare),
                             us(Impl::DrawShaders), us(Impl::DrawGeometry), us(Impl::DrawRaster),
                             us(Impl::DrawConstants), us(Impl::DrawTextures), us(Impl::DrawUpload),
                             us(Impl::DrawCommands), us(Impl::DrawTail));
            }
            std::size_t image_bytes = 0;
            for (const auto &[id, image] : i.images)
                image_bytes += image->allocation_size;
            std::fprintf(stderr,
                         "[deko3d-memory] heap_free_mib=%zu images_mib=%zu image_pages=%zu "
                         "retired_mib=%zu evicted_total=%zu\n",
                         i.heap_free >> 20, image_bytes >> 20, i.image_pages.size(),
                         (i.retired_image_bytes[0] + i.retired_image_bytes[1]) >> 20,
                         i.evicted_images);
            std::fflush(stderr);
            i.metric_start = now;
            i.metric_frames = i.metric_draws = i.metric_bytes = i.metric_waits = 0;
            i.metric_target_binds = i.metric_vertex_binds = i.metric_flushes = 0;
            i.metric_raster_binds = i.metric_raster_reuses = 0;
            i.metric_shader_flushes = 0;
            i.metric_constant_hits = i.metric_constant_misses = 0;
            i.metric_sparse_bytes = i.metric_sparse_reserved = 0;
            i.metric_push_draws = i.metric_push_ranges = i.metric_push_bytes = 0;
            i.metric_clean_bytes = 0;
            i.metric_texture_barriers = 0;
            i.metric_texture_hits = i.metric_texture_misses = 0;
            i.metric_resident_hits = i.metric_resident_uploads = i.metric_resident_fallbacks = 0;
            i.metric_window_hits = i.metric_window_uploads = i.metric_window_bytes =
                i.metric_window_draws = 0;
            i.metric_index_hits = i.metric_index_scans = 0;
            i.metric_geometry_hits = i.metric_geometry_misses = 0;
            i.metric_query_issues = i.metric_query_polls = i.metric_query_pending =
                i.metric_query_flushes = 0;
            i.metric_draw_samples = i.metric_draw_ns = 0;
            i.metric_present_ns = 0;
            i.metric_draw_stage_ns = {};
            i.metric_wait_ns = i.metric_acquire_ns = 0;
            i.metric_vertex = {};
            i.metric_pixel = {};
            i.metric_pixel_2d = 0;
            i.metric_pixel_simple = 0;
            i.metric_pixel_state = 0;
            if (i.timing_ns && i.timing_pass_count) {
                std::string line;
                char part[96];
                for (unsigned n = 0; n < i.timing_pass_count; ++n) {
                    const auto &pass = i.timing_passes[n];
                    const auto next = n + 1 < i.timing_pass_count
                                          ? i.timing_passes[n + 1].first_draw
                                          : i.timing_draws;
                    std::snprintf(part, sizeof(part), " %ux%u/f%u/c%u/d%u=%.2fms/%.2fM", pass.width,
                                  pass.height, pass.format, pass.colors, next - pass.first_draw,
                                  double(i.timing_pass_ns[n]) / 1e6,
                                  double(i.timing_pass_fragments[n]) / 1e6);
                    line += part;
                }
                std::fprintf(stderr, "[deko3d-passes]%s\n", line.c_str());
            }
            i.timing_ns = 0;
            if (i.timing_memory && !i.timing_waiting && !i.timing_failed) {
                i.timing_pass_count = 0;
                dkCmdBufReportCounter(i.commands, DkCounter_Timestamp,
                                      dkMemBlockGetGpuAddr(i.timing_memory));
                i.pending = true;
                i.timing_recording = true;
            }
        }
    }
    return true;
}

namespace {
bool image_rect(const Rect *rect, std::uint32_t w, std::uint32_t h, DkImageRect &out) {
    if (!rect) {
        out = {0, 0, 0, w, h, 1};
        return true;
    }
    if (rect->left < 0 || rect->top < 0 || rect->right <= rect->left || rect->bottom <= rect->top ||
        std::uint32_t(rect->right) > w || std::uint32_t(rect->bottom) > h)
        return false;
    out = {std::uint32_t(rect->left),
           std::uint32_t(rect->top),
           0,
           std::uint32_t(rect->right - rect->left),
           std::uint32_t(rect->bottom - rect->top),
           1};
    return true;
}
} // namespace

bool Renderer::color_fill(const d3d9_gl::CpuShadowResources &resources,
                          const d3d9_gl::D3d9ColorView *target, const Rect *rect,
                          std::uint32_t color, std::string &error) {
    auto &i = *impl_;
    DkImageView view;
    std::uint32_t w, h;
    DkImageRect r;
    if (target && target->format == d3d9_gl::null_render_target_format) {
        w = std::max(1u, target->width >> target->level);
        h = std::max(1u, target->height >> target->level);
        if (!image_rect(rect, w, h, r)) {
            error = "invalid deko3d ColorFill rectangle";
            return false;
        }
        return true;
    }
    if (!i.color_view(resources, target, view, w, h, error))
        return false;
    if (!image_rect(rect, w, h, r)) {
        error = "invalid deko3d ColorFill rectangle";
        return false;
    }
    i.raster_gpu_valid = false;
    i.targets_valid = false;
    if (i.copy_pending)
        i.image_barrier();
    const DkImageView *ptr = &view;
    dkCmdBufBindRenderTargets(i.commands, &ptr, 1, nullptr);
    DkScissor sc{r.x, r.y, r.width, r.height};
    dkCmdBufSetScissors(i.commands, 0, &sc, 1);
    const float rgba[] = {float((color >> 16) & 255) / 255.f, float((color >> 8) & 255) / 255.f,
                          float(color & 255) / 255.f, float(color >> 24) / 255.f};
    dkCmdBufClearColor(i.commands, 0, DkColorMask_RGBA, rgba);
    i.pending = true;
    if (target)
        i.mark_rendered(target->resource_id);
    return true;
}

bool Renderer::stretch_rect(const d3d9_gl::CpuShadowResources &resources,
                            const d3d9_gl::D3d9ColorView *source, const Rect *source_rect,
                            const d3d9_gl::D3d9ColorView *target, const Rect *target_rect,
                            std::uint32_t filter, std::string &error) {
    auto &i = *impl_;
    DkImageView src, dst;
    std::uint32_t sw, sh, dw, dh;
    DkImageRect sr, dr;
    if (filter > 2) {
        error = "invalid deko3d StretchRect filter";
        return false;
    }
    if (!i.color_view(resources, source, src, sw, sh, error) ||
        !i.color_view(resources, target, dst, dw, dh, error))
        return false;
    if (!image_rect(source_rect, sw, sh, sr) || !image_rect(target_rect, dw, dh, dr)) {
        error = "invalid deko3d StretchRect rectangle";
        return false;
    }
    i.image_barrier();
    dkCmdBufBlitImage(i.commands, &src, &sr, &dst, &dr,
                      filter == 2 ? DkBlitFlag_FilterLinear : DkBlitFlag_FilterNearest, 0);
    i.copy_pending = true;
    i.pending = true;
    if (target)
        i.mark_rendered(target->resource_id);
    return true;
}

bool Renderer::issue_query(std::uint32_t handle, std::uint32_t kind, std::uint32_t flags,
                           std::string &error) {
    return impl_->issue_query(handle, kind, flags, error);
}

bool Renderer::query_data(std::uint32_t handle, std::uint32_t kind, bool flush, bool &ready,
                          std::uint32_t &value, std::string &error) {
    auto &i = *impl_;
    i.collect_queries();
    if (i.metrics)
        ++i.metric_query_polls;
    ready = false;
    value = 0;
    auto it = i.queries.find(handle);
    if (it == i.queries.end()) {
        ready = true;
        value = kind == 8 ? 1 : 0;
        return true;
    }
    auto &run = *it->second;
    if (run.recording) {
        if (i.metrics)
            ++i.metric_query_pending;
        return true;
    }
    if (run.ready) {
        ready = true;
        value = run.value;
        return true;
    }
    if (flush) {
        if (i.metrics)
            ++i.metric_query_flushes;
        if (i.pending)
            i.submit();
        dkQueueFlush(i.queue);
    }
    if (!run.ended || run.serial >= i.submission_serial) {
        if (i.metrics)
            ++i.metric_query_pending;
        return true;
    }
    const auto result = dkFenceWait(&run.fence, 0);
    if (result == DkResult_Timeout) {
        if (i.metrics)
            ++i.metric_query_pending;
        return true;
    }
    if (result != DkResult_Success) {
        error = "deko3d query fence failed";
        return false;
    }
    ready = true;
    if (kind == 8) {
        value = 1;
    } else {
        const auto *reports =
            static_cast<const volatile std::uint64_t *>(dkMemBlockGetCpuAddr(run.page->memory)) +
            run.slot * (Impl::query_slot_size / sizeof(std::uint64_t));
        const auto begin = reports[0], end = reports[2];
        const auto samples = end - begin;
        value = samples > UINT32_MAX ? UINT32_MAX : std::uint32_t(samples);
        run.release_slot();
    }
    run.ready = true;
    run.value = value;
    return true;
}

void Renderer::release_query(std::uint32_t handle) {
    impl_->retire_query(handle);
    impl_->collect_queries();
}

bool Renderer::read_color(const d3d9_gl::CpuShadowResources &resources,
                          const d3d9_gl::D3d9ColorView *source, std::uint32_t &width,
                          std::uint32_t &height, std::uint32_t &format,
                          std::vector<std::uint8_t> &pixels, std::string &error) {
    auto &i = *impl_;
    DkImageView view;
    format = source ? source->format : i.backbuffer_format;
    const auto layout = d3d9_gl::color_target_format(format);
    if (!layout) {
        error = "unsupported deko3d color readback format";
        return false;
    }
    if (!i.color_view(resources, source, view, width, height, error))
        return false;
    const auto bytes = std::uint64_t(width) * height * layout.bytes;
    if (!bytes || bytes > 256ull * 1024 * 1024) {
        error = "deko3d readback exceeds staging size";
        return false;
    }
    auto memory = block(i.device, std::uint32_t(bytes),
                        DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
    if (!memory) {
        error = "deko3d readback allocation failed";
        return false;
    }
    DkImageRect rect{0, 0, 0, width, height, 1};
    DkCopyBuf dst{dkMemBlockGetGpuAddr(memory), 0, 0};
    i.image_barrier();
    dkCmdBufCopyImageToBuffer(i.commands, &view, &rect, &dst, 0);
    dkCmdBufBarrier(i.commands, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    i.pending = true;
    i.submit();
    {
        Impl::GpuCall call(i, "readback-wait-idle");
        dkQueueWaitIdle(i.queue);
    }
    const auto *data = static_cast<const std::uint8_t *>(dkMemBlockGetCpuAddr(memory));
    pixels.resize(bytes);
    std::memcpy(pixels.data(), data, bytes);
    dkMemBlockDestroy(memory);
    if (!source && i.direct_present && (format == 21 || format == 22))
        for (std::size_t p = 0; p < pixels.size(); p += 4)
            std::swap(pixels[p], pixels[p + 2]);
    if (format == 22 || (!source && i.direct_present && format == 33))
        for (std::size_t p = 3; p < pixels.size(); p += 4)
            pixels[p] = 255;
    return true;
}

void Renderer::release(std::uint32_t resource) {
    auto &i = *impl_;
    ++i.geometry_epoch;
    auto &generation =
        i.index_generations[(resource ^ (resource >> 8)) & (i.index_generations.size() - 1)];
    if (generation.id == resource)
        generation = {};
    for (auto &cached : i.bound_buffer_snapshots)
        if (cached.id == resource)
            cached = {};
    for (auto &binding : i.texture_bindings)
        if (binding.resource == resource)
            binding = {};
    i.resident_buffers.erase(resource);
    ++i.upload_releases[resource & (i.upload_releases.size() - 1)];
    auto found = i.images.find(resource);
    if (found == i.images.end())
        return;
    i.discard_image(found);
}
} // namespace d3d9_deko
