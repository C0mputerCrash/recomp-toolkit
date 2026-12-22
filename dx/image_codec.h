#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Pixels are 8-bit B, G, R, A, top row first.
namespace recomp::image_codec {

bool decode_jpeg(const uint8_t *data, size_t size, uint32_t &width, uint32_t &height,
                 std::vector<uint8_t> &bgra);
bool encode_jpeg(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, int quality,
                 std::vector<uint8_t> &out);
bool encode_png(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, bool alpha,
                std::vector<uint8_t> &out);
bool encode_bmp(const std::vector<uint8_t> &bgra, uint32_t width, uint32_t height, bool alpha,
                bool file_header, std::vector<uint8_t> &out);

} // namespace recomp::image_codec
