#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace d3d9_deko {
namespace shader_cache {

constexpr std::uint32_t magic = 0x314b3944u;
constexpr std::uint32_t version = 1;
constexpr std::size_t max_size = 1024 * 1024;
constexpr char compiler_id[] = "136f8d12c10b740be28acc9656db4eb352244e9f";

inline std::uint64_t hash_bytes(const void *data, std::size_t size,
                                std::uint64_t hash = 14695981039346656037ull) {
    auto bytes = static_cast<const std::uint8_t *>(data);
    for (std::size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 1099511628211ull;
    return hash;
}

inline std::uint64_t source_hash(const std::string &source) {
    auto hash = hash_bytes(compiler_id, sizeof(compiler_id) - 1);
    return hash_bytes(source.data(), source.size(), hash);
}

inline std::string filename(const std::string &source) {
    const auto hash = source_hash(source);
    char name[24];
    std::snprintf(name, sizeof(name), "%016llx.d9k", (unsigned long long)hash);
    return name;
}

inline bool valid_dksh(const std::vector<std::uint8_t> &bytes) {
    if (bytes.size() < 24 || bytes.size() > max_size)
        return false;
    std::array<std::uint32_t, 6> header{};
    std::memcpy(header.data(), bytes.data(), sizeof(header));
    return header[0] == 0x48534b44u && header[1] == sizeof(header) && header[4] == sizeof(header) &&
           header[5] == 1 && header[2] >= 256 && (header[2] & 255u) == 0 && header[3] != 0 &&
           header[2] <= bytes.size() && header[3] <= bytes.size() - header[2];
}

inline bool load(const std::string &directory, const std::string &source,
                 std::vector<std::uint8_t> &bytes) {
    bytes.clear();
    if (directory.empty() || source.size() > max_size)
        return false;
    std::ifstream input(directory + "/" + filename(source), std::ios::binary);
    std::array<std::uint32_t, 6> header{};
    if (!input.read(reinterpret_cast<char *>(header.data()), sizeof(header)) ||
        header[0] != magic || header[1] != version || header[2] != source.size() ||
        header[3] < 24 || header[3] > max_size)
        return false;
    std::string stored(source.size(), '\0');
    if (!input.read(stored.data(), stored.size()) || stored != source)
        return false;
    std::vector<std::uint8_t> result(header[3]);
    if (!input.read(reinterpret_cast<char *>(result.data()), result.size()) ||
        input.peek() != std::char_traits<char>::eof() || !valid_dksh(result))
        return false;
    const auto hash = hash_bytes(result.data(), result.size());
    if (header[4] != std::uint32_t(hash) || header[5] != std::uint32_t(hash >> 32))
        return false;
    bytes = std::move(result);
    return true;
}

inline bool save(const std::string &directory, const std::string &source,
                 const std::vector<std::uint8_t> &bytes) {
    if (source.size() > max_size || !valid_dksh(bytes))
        return false;
    const auto hash = hash_bytes(bytes.data(), bytes.size());
    const std::array<std::uint32_t, 6> header{magic,
                                              version,
                                              std::uint32_t(source.size()),
                                              std::uint32_t(bytes.size()),
                                              std::uint32_t(hash),
                                              std::uint32_t(hash >> 32)};
    std::ofstream output(directory + "/" + filename(source), std::ios::binary);
    output.write(reinterpret_cast<const char *>(header.data()), sizeof(header));
    output.write(source.data(), source.size());
    output.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    return bool(output);
}

} // namespace shader_cache
} // namespace d3d9_deko
