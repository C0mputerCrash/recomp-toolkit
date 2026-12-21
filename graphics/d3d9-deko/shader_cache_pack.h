#pragma once

#include "shader_cache.h"

#include <algorithm>
#include <limits>

namespace d3d9_deko {
namespace shader_cache {

// D9PK v1: little-endian header (magic, version, count, reserved), followed
// by sorted (source hash, offset, size) records and complete D9K entries.
class Pack {
    struct Record {
        std::uint64_t key;
        std::uint32_t offset, size;
    };
    std::vector<std::uint8_t> data_;
    std::vector<Record> records_;

    static std::uint32_t u32(const std::uint8_t *p) {
        return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 |
               std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
    }

    static std::uint64_t u64(const std::uint8_t *p) {
        return std::uint64_t(u32(p)) | std::uint64_t(u32(p + 4)) << 32;
    }

public:
    static constexpr std::size_t max_pack_size = 32 * 1024 * 1024;
    static constexpr std::size_t max_records = 65536;

    bool parse(std::vector<std::uint8_t> data) {
        data_.clear();
        records_.clear();
        if (data.size() < 16 || data.size() > max_pack_size ||
            u32(data.data()) != 0x4b503944u || u32(data.data() + 4) != 1 ||
            u32(data.data() + 12) != 0)
            return false;
        const auto count = u32(data.data() + 8);
        if (count > max_records || count > (data.size() - 16) / 16)
            return false;
        std::size_t next = 16 + std::size_t(count) * 16;
        std::vector<Record> records;
        records.reserve(count);
        for (std::size_t n = 0; n < count; ++n) {
            const auto *p = data.data() + 16 + n * 16;
            Record r{u64(p), u32(p + 8), u32(p + 12)};
            if ((!records.empty() && r.key <= records.back().key) ||
                r.offset != next || r.size < 24 || r.size > 2 * max_size + 24 ||
                r.size > data.size() - next)
                return false;
            next += r.size;
            records.push_back(r);
        }
        if (next != data.size())
            return false;
        data_ = std::move(data);
        records_ = std::move(records);
        return true;
    }

    bool open(const std::string &path) {
        data_.clear();
        records_.clear();
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input)
            return false;
        const auto size = input.tellg();
        if (size < 16 || size > std::streamoff(max_pack_size))
            return false;
        std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
        input.seekg(0);
        if (!input.read(reinterpret_cast<char *>(data.data()), data.size()))
            return false;
        return parse(std::move(data));
    }

    bool load(const std::string &source, std::vector<std::uint8_t> &bytes) const {
        bytes.clear();
        if (source.size() > max_size)
            return false;
        const auto key = source_hash(source);
        const auto it = std::lower_bound(records_.begin(), records_.end(), key,
            [](const Record &r, std::uint64_t k) { return r.key < k; });
        if (it == records_.end() || it->key != key)
            return false;
        const auto *p = data_.data() + it->offset;
        const auto source_size = u32(p + 8), code_size = u32(p + 12);
        if (u32(p) != magic || u32(p + 4) != version || source_size != source.size() ||
            code_size < 24 || code_size > max_size ||
            std::uint64_t(24) + source_size + code_size != it->size ||
            std::memcmp(p + 24, source.data(), source_size))
            return false;
        const auto *code = p + 24 + source_size;
        const auto hash = hash_bytes(code, code_size);
        if (u32(p + 16) != std::uint32_t(hash) || u32(p + 20) != std::uint32_t(hash >> 32))
            return false;
        std::vector<std::uint8_t> result(code, code + code_size);
        if (!valid_dksh(result))
            return false;
        bytes = std::move(result);
        return true;
    }
};

} // namespace shader_cache
} // namespace d3d9_deko
