#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// In-process cache hint only. Callers must compare the complete data on a hit.
// Independent accumulators avoid a serial multiply for every eight bytes.
inline std::uint64_t constant_data_hash(const void *data, std::size_t size) {
    const auto *bytes = static_cast<const std::uint8_t *>(data);
    std::uint64_t a = 14695981039346656037ull ^ size;
    std::uint64_t b = 1099511628211ull, c = 0x9e3779b97f4a7c15ull, d = 0xd6e8feb86659fd93ull;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::size_t pos = 0;
    for (; size - pos >= 32; pos += 32) {
        std::uint64_t words[4];
        std::memcpy(words, bytes + pos, sizeof(words));
        a = (a ^ words[0]) * prime;
        b = (b ^ words[1]) * prime;
        c = (c ^ words[2]) * prime;
        d = (d ^ words[3]) * prime;
    }
    std::uint64_t hash = a ^ (b << 13 | b >> 51) ^ (c << 29 | c >> 35) ^ (d << 47 | d >> 17);
    for (; size - pos >= sizeof(std::uint64_t); pos += sizeof(std::uint64_t)) {
        std::uint64_t word;
        std::memcpy(&word, bytes + pos, sizeof(word));
        hash = (hash ^ word) * prime;
    }
    for (; pos < size; ++pos)
        hash = (hash ^ bytes[pos]) * prime;
    hash ^= hash >> 33;
    hash *= 0xff51afd7ed558ccdull;
    return hash ^ (hash >> 33);
}
