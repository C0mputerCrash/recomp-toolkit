#include "image_codec.h"

#include "../third_party/miniz/miniz.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstring>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#include "../third_party/stb/stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace recomp::image_codec {

namespace {

constexpr uint32_t kMaxDimension = 16384u;

constexpr std::array<uint8_t, 64> kZigzag = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

constexpr std::array<uint8_t, 64> kLumaQuant = {
    16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};

constexpr std::array<uint8_t, 64> kChromaQuant = {
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
    99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

constexpr std::array<uint8_t, 16> kLumaDcCounts = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr std::array<uint8_t, 16> kLumaAcCounts = {0, 2, 1, 3, 3, 2, 4, 3,
                                                   5, 5, 4, 4, 0, 0, 1, 125};
constexpr std::array<uint8_t, 16> kChromaDcCounts = {0, 3, 1, 1, 1, 1, 1, 1,
                                                     1, 1, 1, 0, 0, 0, 0, 0};
constexpr std::array<uint8_t, 16> kChromaAcCounts = {0, 2, 1, 2, 4, 4, 3, 4,
                                                     7, 5, 4, 4, 0, 1, 2, 119};
constexpr std::array<uint8_t, 12> kDcValues = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr std::array<uint8_t, 162> kLumaAcValues = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61,
    0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52,
    0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25,
    0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64,
    0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83,
    0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
    0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3,
    0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8,
    0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
constexpr std::array<uint8_t, 162> kChromaAcValues = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61,
    0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33,
    0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18,
    0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63,
    0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
    0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97,
    0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca,
    0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7,
    0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

struct Codes {
    std::array<uint16_t, 256> code{};
    std::array<uint8_t, 256> length{};
};

template <size_t N>
Codes huffman_codes(const std::array<uint8_t, 16> &counts, const std::array<uint8_t, N> &values) {
    Codes codes;
    uint32_t code = 0;
    size_t next = 0;
    for (uint32_t bits = 1; bits <= 16; ++bits, code <<= 1)
        for (uint32_t n = 0; n < counts[bits - 1]; ++n, ++code, ++next) {
            codes.code[values[next]] = uint16_t(code);
            codes.length[values[next]] = uint8_t(bits);
        }
    return codes;
}

struct BitWriter {
    std::vector<uint8_t> &out;
    uint32_t bits = 0;
    uint32_t count = 0;

    void put(uint32_t value, uint32_t length) {
        bits = (bits << length) | (value & ((1u << length) - 1u));
        count += length;
        while (count >= 8) {
            const uint8_t byte = uint8_t(bits >> (count - 8));
            out.push_back(byte);
            if (byte == 0xffu)
                out.push_back(0);
            count -= 8;
        }
    }
    void flush() {
        if (count)
            put(0x7fu, 8 - count);
    }
};

struct Component {
    std::array<float, 64> divisors{};
    Codes dc, ac;
    int previous = 0;
};

std::array<uint8_t, 64> scaled_quant(const std::array<uint8_t, 64> &base, int quality) {
    const int percent = quality < 50 ? 5000 / quality : 200 - 2 * quality;
    std::array<uint8_t, 64> table{};
    for (size_t i = 0; i < 64; ++i)
        table[i] = uint8_t(std::clamp((int(base[i]) * percent + 50) / 100, 1, 255));
    return table;
}

const std::array<float, 64> &cosines() {
    static const std::array<float, 64> table = [] {
        std::array<float, 64> t{};
        for (int u = 0; u < 8; ++u)
            for (int x = 0; x < 8; ++x)
                t[size_t(u * 8 + x)] =
                    float(0.5 * (u ? 1.0 : std::sqrt(0.5)) *
                          std::cos((2.0 * x + 1.0) * u * 3.14159265358979323846 / 16.0));
        return t;
    }();
    return table;
}

void put_amplitude(BitWriter &bits, const Codes &codes, uint32_t run, int value) {
    uint32_t magnitude = uint32_t(value < 0 ? -value : value);
    uint32_t size = 0;
    while (magnitude >> size)
        ++size;
    const uint32_t symbol = (run << 4) | size;
    bits.put(codes.code[symbol], codes.length[symbol]);
    if (size)
        bits.put(uint32_t(value < 0 ? value - 1 : value), size);
}

void encode_block(BitWriter &bits, Component &component, const std::array<float, 64> &samples) {
    const auto &cosine = cosines();
    std::array<float, 64> rows{};
    for (size_t y = 0; y < 8; ++y)
        for (size_t u = 0; u < 8; ++u) {
            float sum = 0;
            for (size_t x = 0; x < 8; ++x)
                sum += samples[y * 8 + x] * cosine[u * 8 + x];
            rows[y * 8 + u] = sum;
        }
    std::array<int, 64> values{};
    for (size_t v = 0; v < 8; ++v)
        for (size_t u = 0; u < 8; ++u) {
            float sum = 0;
            for (size_t y = 0; y < 8; ++y)
                sum += rows[y * 8 + u] * cosine[v * 8 + y];
            const size_t at = v * 8 + u;
            values[at] = std::clamp(int(std::lround(sum / component.divisors[at])), -1023, 1023);
        }
    put_amplitude(bits, component.dc, 0, values[0] - component.previous);
    component.previous = values[0];
    uint32_t run = 0;
    for (size_t i = 1; i < 64; ++i) {
        const int value = values[kZigzag[i]];
        if (!value) {
            ++run;
            continue;
        }
        for (; run > 15; run -= 16)
            bits.put(component.ac.code[0xf0], component.ac.length[0xf0]);
        put_amplitude(bits, component.ac, run, value);
        run = 0;
    }
    if (run)
        bits.put(component.ac.code[0], component.ac.length[0]);
}

void put_be16(std::vector<uint8_t> &out, uint32_t value) {
    out.push_back(uint8_t(value >> 8));
    out.push_back(uint8_t(value));
}
void put_le16(std::vector<uint8_t> &out, uint32_t value) {
    out.push_back(uint8_t(value));
    out.push_back(uint8_t(value >> 8));
}
void put_le32(std::vector<uint8_t> &out, uint32_t value) {
    put_le16(out, value & 0xffffu);
    put_le16(out, value >> 16);
}

bool valid_image(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height) {
    return width && height && width <= kMaxDimension && height <= kMaxDimension &&
           bgra.size() >= size_t(width) * height * 4u;
}

} // namespace

bool decode_jpeg(const uint8_t *data, size_t size, uint32_t &width, uint32_t &height,
                 std::vector<uint8_t> &bgra) {
    int w = 0, h = 0, channels = 0;
    if (size > size_t(INT_MAX) || !stbi_info_from_memory(data, int(size), &w, &h, &channels) ||
        w <= 0 || h <= 0 || uint32_t(w) > kMaxDimension || uint32_t(h) > kMaxDimension)
        return false;
    stbi_uc *pixels = stbi_load_from_memory(data, int(size), &w, &h, &channels, 4);
    if (!pixels)
        return false;
    width = uint32_t(w);
    height = uint32_t(h);
    bgra.assign(pixels, pixels + size_t(width) * height * 4u);
    stbi_image_free(pixels);
    for (size_t i = 0; i < bgra.size(); i += 4)
        std::swap(bgra[i], bgra[i + 2]);
    return true;
}

bool encode_jpeg(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, int quality,
                 std::vector<uint8_t> &out) {
    if (!valid_image(bgra, width, height))
        return false;
    quality = std::clamp(quality, 1, 100);
    const std::array<std::array<uint8_t, 64>, 2> quant = {scaled_quant(kLumaQuant, quality),
                                                          scaled_quant(kChromaQuant, quality)};
    std::array<Component, 3> components;
    for (size_t c = 0; c < 3; ++c) {
        for (size_t i = 0; i < 64; ++i)
            components[c].divisors[i] = float(quant[c ? 1 : 0][i]);
        components[c].dc =
            c ? huffman_codes(kChromaDcCounts, kDcValues) : huffman_codes(kLumaDcCounts, kDcValues);
        components[c].ac = c ? huffman_codes(kChromaAcCounts, kChromaAcValues)
                             : huffman_codes(kLumaAcCounts, kLumaAcValues);
    }

    out.clear();
    out.reserve(size_t(width) * height / 4u + 1024u);
    const auto append = [&](const auto &bytes) {
        out.insert(out.end(), std::begin(bytes), std::end(bytes));
    };
    append(std::array<uint8_t, 20>{0xff, 0xd8, 0xff, 0xe0, 0, 16, 'J', 'F', 'I', 'F',
                                   0,    1,    1,    1,    0, 72, 0,   72,  0,   0});
    for (uint8_t t = 0; t < 2; ++t) {
        append(std::array<uint8_t, 5>{0xff, 0xdb, 0, 67, t});
        for (const uint8_t at : kZigzag)
            out.push_back(quant[t][at]);
    }
    append(std::array<uint8_t, 5>{0xff, 0xc0, 0, 17, 8});
    put_be16(out, height);
    put_be16(out, width);
    append(std::array<uint8_t, 10>{3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1});
    const auto huffman_table = [&](uint8_t id, const auto &counts, const auto &values) {
        out.push_back(0xff);
        out.push_back(0xc4);
        put_be16(out, uint32_t(19 + values.size()));
        out.push_back(id);
        append(counts);
        append(values);
    };
    huffman_table(0x00, kLumaDcCounts, kDcValues);
    huffman_table(0x10, kLumaAcCounts, kLumaAcValues);
    huffman_table(0x01, kChromaDcCounts, kDcValues);
    huffman_table(0x11, kChromaAcCounts, kChromaAcValues);
    append(std::array<uint8_t, 14>{0xff, 0xda, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 63, 0});

    BitWriter bits{out};
    std::array<std::array<float, 256>, 3> planes{};
    std::array<float, 64> block{};
    for (uint32_t top = 0; top < height; top += 16)
        for (uint32_t left = 0; left < width; left += 16) {
            for (uint32_t y = 0; y < 16; ++y)
                for (uint32_t x = 0; x < 16; ++x) {
                    const uint8_t *p =
                        bgra.data() + (size_t(std::min(top + y, height - 1)) * width +
                                       std::min(left + x, width - 1)) *
                                          4u;
                    const float b = p[0], g = p[1], r = p[2];
                    const size_t at = y * 16 + x;
                    planes[0][at] = 0.299f * r + 0.587f * g + 0.114f * b - 128.0f;
                    planes[1][at] = -0.168736f * r - 0.331264f * g + 0.5f * b;
                    planes[2][at] = 0.5f * r - 0.418688f * g - 0.081312f * b;
                }
            for (size_t part = 0; part < 4; ++part) {
                const size_t origin = (part >> 1) * 128 + (part & 1) * 8;
                for (size_t y = 0; y < 8; ++y)
                    for (size_t x = 0; x < 8; ++x)
                        block[y * 8 + x] = planes[0][origin + y * 16 + x];
                encode_block(bits, components[0], block);
            }
            for (size_t c = 1; c < 3; ++c) {
                for (size_t y = 0; y < 8; ++y)
                    for (size_t x = 0; x < 8; ++x) {
                        const size_t at = y * 32 + x * 2;
                        block[y * 8 + x] = (planes[c][at] + planes[c][at + 1] + planes[c][at + 16] +
                                            planes[c][at + 17]) *
                                           0.25f;
                    }
                encode_block(bits, components[c], block);
            }
        }
    bits.flush();
    out.push_back(0xff);
    out.push_back(0xd9);
    return true;
}

bool encode_png(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, bool alpha,
                std::vector<uint8_t> &out) {
    if (!valid_image(bgra, width, height))
        return false;
    const size_t channels = alpha ? 4u : 3u;
    const size_t count = size_t(width) * height;
    std::vector<uint8_t> pixels(count * channels);
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *from = bgra.data() + i * 4u;
        uint8_t *to = pixels.data() + i * channels;
        to[0] = from[2];
        to[1] = from[1];
        to[2] = from[0];
        if (alpha)
            to[3] = from[3];
    }
    size_t size = 0;
    void *encoded = tdefl_write_image_to_png_file_in_memory(pixels.data(), int(width), int(height),
                                                            int(channels), &size);
    if (!encoded)
        return false;
    const auto *bytes = static_cast<const uint8_t *>(encoded);
    out.assign(bytes, bytes + size);
    mz_free(encoded);
    return true;
}

bool encode_bmp(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, bool alpha,
                bool file_header, std::vector<uint8_t> &out) {
    if (!valid_image(bgra, width, height))
        return false;
    const size_t channels = alpha ? 4u : 3u;
    const size_t pitch = (width * channels + 3u) & ~size_t(3u);
    const size_t image = pitch * height;
    out.clear();
    out.reserve(54u + image);
    if (file_header) {
        out.push_back('B');
        out.push_back('M');
        put_le32(out, uint32_t(54u + image));
        put_le32(out, 0);
        put_le32(out, 54);
    }
    put_le32(out, 40);
    put_le32(out, width);
    put_le32(out, height);
    put_le16(out, 1);
    put_le16(out, uint32_t(channels * 8u));
    put_le32(out, 0);
    put_le32(out, uint32_t(image));
    for (int i = 0; i < 4; ++i)
        put_le32(out, 0);
    const size_t base = out.size();
    out.resize(base + image);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *from = bgra.data() + size_t(height - 1 - y) * width * 4u;
        uint8_t *to = out.data() + base + y * pitch;
        for (uint32_t x = 0; x < width; ++x)
            std::memcpy(to + x * channels, from + x * 4u, channels);
    }
    return true;
}

} // namespace recomp::image_codec
