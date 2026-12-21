#pragma once
#include "d3dx9_effect_cache.h"
#include "../platform/os.h"
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>

class EffectCompileDiskCache {
    static constexpr size_t max_file = 1u << 20;
    static constexpr unsigned slots = 128;
    static constexpr unsigned ways = 4;
    static constexpr std::string_view magic = "RKFXO001";
    static constexpr size_t header_size = 8 + 6 * 4;
    std::string dir_, identity_;

    static uint64_t hash(const void *data, size_t size, uint64_t h = 14695981039346656037ull) {
        const auto *p = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < size; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
        return h;
    }
    static void append(std::vector<uint8_t> &out, const void *data, size_t size) {
        if (size) {
            const auto *p = static_cast<const uint8_t *>(data);
            out.insert(out.end(), p, p + size);
        }
    }
    static void append_int(std::vector<uint8_t> &out, uint64_t value, unsigned size) {
        for (unsigned i = 0; i < size; ++i)
            out.push_back(uint8_t(value >> (i * 8)));
    }
    static uint64_t read_int(const uint8_t *p, unsigned size) {
        uint64_t value = 0;
        for (unsigned i = 0; i < size; ++i)
            value |= uint64_t(p[i]) << (i * 8);
        return value;
    }
    static bool read_all(int fd, uint8_t *p, size_t n) {
        while (n) {
            const int64_t got = os_fd_read(fd, p, n);
            if (got <= 0 || uint64_t(got) > n)
                return false;
            p += size_t(got);
            n -= size_t(got);
        }
        return true;
    }
    static bool write_all(int fd, const uint8_t *p, size_t n) {
        while (n) {
            const int64_t wrote = os_fd_write(fd, p, n);
            if (wrote <= 0 || uint64_t(wrote) > n)
                return false;
            p += size_t(wrote);
            n -= size_t(wrote);
        }
        return true;
    }
    bool eligible(const EffectCompileKey &key) const {
        return !identity_.empty() && identity_.size() <= 256 && !dir_.empty() &&
               key.source.size() <= max_file - header_size - 8 - identity_.size();
    }

    unsigned bucket_for(const EffectCompileKey &key) const {
        uint64_t h = hash(identity_.data(), identity_.size());
        h = hash(key.source.data(), key.source.size(), h);
        const uint8_t flags[] = {uint8_t(key.flags), uint8_t(key.flags >> 8),
                                 uint8_t(key.flags >> 16), uint8_t(key.flags >> 24)};
        h = hash(flags, sizeof flags, h);
        const uint8_t native = key.native;
        h = hash(&native, sizeof native, h);
        return unsigned(h % slots);
    }
    std::string path_for(unsigned bucket, unsigned way) const {
        char name[32];
        if (way == 0)
            std::snprintf(name, sizeof name, "/recomp-fxo-v1-%03u.bin", bucket);
        else
            std::snprintf(name, sizeof name, "/recomp-fxo-v1-%03u-%u.bin", bucket, way);
        return dir_ + name;
    }

    std::optional<EffectCompileResult> find_at(const EffectCompileKey &key, const std::string &path,
                                               bool *valid = nullptr,
                                               bool diagnose = false) const {
        const auto miss = [&](const char *reason) -> std::optional<EffectCompileResult> {
            if (diagnose)
                std::fprintf(stderr, "[d3dx-fxo-slot] path=%s reason=%s\n", path.c_str(), reason);
            return std::nullopt;
        };
        if (valid)
            *valid = false;
        OsStat st{};
        if (os_lstat(path.c_str(), &st))
            return miss("lstat failed");
        if (!st.is_regular || st.is_symlink || st.size < header_size + 8 || st.size > max_file)
            return miss("invalid file type or size");
        const int fd = os_fd_open(path.c_str(), OS_O_RDONLY);
        if (fd < 0)
            return miss("open failed");
        if (os_fd_stat(fd, &st) || !st.is_regular || st.size < header_size + 8 ||
            st.size > max_file) {
            os_fd_close(fd);
            return miss("fstat failed or invalid file type/size");
        }
        std::vector<uint8_t> file(size_t(st.size));
        uint8_t extra;
        const bool ok = read_all(fd, file.data(), file.size()) && os_fd_read(fd, &extra, 1) == 0;
        os_fd_close(fd);
        if (!ok)
            return miss("read failed or file changed size");
        if (std::memcmp(file.data(), magic.data(), magic.size()))
            return miss("invalid magic");
        if (hash(file.data(), file.size() - 8) != read_int(file.data() + file.size() - 8, 8))
            return miss("checksum mismatch");
        const auto *p = file.data() + magic.size();
        const uint64_t flags = read_int(p, 4), backend = read_int(p + 4, 4);
        const uint64_t identity = read_int(p + 8, 4), source = read_int(p + 12, 4);
        const uint64_t bytes = read_int(p + 16, 4), diagnostics = read_int(p + 20, 4);
        if (!bytes || identity + source + bytes + diagnostics != file.size() - header_size - 8)
            return miss("invalid header lengths");
        if (valid)
            *valid = true;
        p = file.data() + header_size;
        if (diagnose)
            std::fprintf(stderr,
                         "[d3dx-fxo-slot] candidate=%s flags=%08x native=%u identity_bytes=%zu "
                         "source=%016llx source_bytes=%zu bytecode_bytes=%zu\n",
                         path.c_str(), unsigned(flags), unsigned(backend), size_t(identity),
                         (unsigned long long)hash(p + identity, size_t(source)), size_t(source),
                         size_t(bytes));
        if (flags != key.flags)
            return miss("flags mismatch");
        if (backend != uint64_t(key.native))
            return miss("backend mismatch");
        if (std::string_view(reinterpret_cast<const char *>(p), size_t(identity)) != identity_)
            return miss("producer identity mismatch");
        p += identity;
        if (std::string_view(reinterpret_cast<const char *>(p), size_t(source)) != key.source)
            return miss("source mismatch");
        p += source;
        return EffectCompileResult{
            {p, p + bytes},
            std::string(reinterpret_cast<const char *>(p + bytes), size_t(diagnostics))};
    }

  public:
    EffectCompileDiskCache(std::string dir, std::string identity)
        : dir_(std::move(dir)), identity_(std::move(identity)) {}

    std::string slot_path(const EffectCompileKey &key, unsigned way = 0) const {
        return path_for(bucket_for(key), way);
    }

    std::string pack_path() const {
        return dir_ + "/replay.rkfxpack";
    }

    const std::string &identity() const {
        return identity_;
    }

    std::optional<EffectCompileResult> find(const EffectCompileKey &key,
                                            bool diagnose_miss = false) const {
        if (!eligible(key))
            return std::nullopt;
        const unsigned bucket = bucket_for(key);
        for (unsigned way = 0; way < ways; ++way)
            if (auto hit = find_at(key, path_for(bucket, way)))
                return hit;
        if (diagnose_miss)
            for (unsigned way = 0; way < ways; ++way)
                find_at(key, path_for(bucket, way), nullptr, true);
        return std::nullopt;
    }

    bool store(const EffectCompileKey &key, const void *bytes, size_t size,
               const char *messages) const {
        if (!eligible(key) || !bytes || !size)
            return false;
        const size_t available = max_file - header_size - 8 - identity_.size() - key.source.size();
        if (size > available)
            return false;
        const std::string_view diagnostics = messages ? messages : "";
        if (diagnostics.size() > available - size)
            return false;
        std::vector<uint8_t> file;
        file.reserve(header_size + 8 + identity_.size() + key.source.size() + size +
                     diagnostics.size());
        append(file, magic.data(), magic.size());
        append_int(file, key.flags, 4);
        append_int(file, key.native, 4);
        append_int(file, identity_.size(), 4);
        append_int(file, key.source.size(), 4);
        append_int(file, size, 4);
        append_int(file, diagnostics.size(), 4);
        append(file, identity_.data(), identity_.size());
        append(file, key.source.data(), key.source.size());
        append(file, bytes, size);
        append(file, diagnostics.data(), diagnostics.size());
        append_int(file, hash(file.data(), file.size()), 8);
        const unsigned bucket = bucket_for(key);
        std::string path, vacant;
        for (unsigned way = 0; way < ways; ++way) {
            const std::string candidate = path_for(bucket, way);
            bool valid = false;
            if (find_at(key, candidate, &valid)) {
                path = candidate;
                break;
            }
            if (vacant.empty() && !valid)
                vacant = candidate;
        }
        if (path.empty())
            path = vacant.empty() ? path_for(bucket, 0) : vacant;
        std::string temporary = path + ".tmp-XXXXXX";
        const int fd = os_mkstemp(temporary.data());
        if (fd < 0)
            return false;
        const bool wrote = write_all(fd, file.data(), file.size()) && os_fd_fsync(fd) == 0;
        const bool closed = os_fd_close(fd) == 0;
        if (wrote && closed && os_rename(temporary.c_str(), path.c_str()) == 0)
            return true;
        os_unlink(temporary.c_str());
        return false;
    }
};

// A pack contains complete, checksummed RKFXO001 records. Views refer to
// data_ and remain valid until this object is destroyed.
class NativeFxoPack {
    struct Record {
        std::string_view source, bytes, diagnostics;
        uint32_t flags;
    };
    std::vector<uint8_t> data_;
    std::unordered_multimap<size_t, Record> records_;

    static uint32_t u32(const uint8_t *p) {
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }

    static uint64_t hash(const uint8_t *p, size_t n) {
        uint64_t h = 14695981039346656037ull;
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 1099511628211ull;
        }
        return h;
    }

  public:
    NativeFxoPack() = default;
    NativeFxoPack(const NativeFxoPack &) = delete;
    NativeFxoPack &operator=(const NativeFxoPack &) = delete;

    bool open(const std::string &path, std::string_view identity) {
        records_.clear();
        data_.clear();
        OsStat st{};
        if (identity.empty() || identity.size() > 256 || os_lstat(path.c_str(), &st) ||
            !st.is_regular || st.is_symlink || st.size < 16 || st.size > (32u << 20))
            return false;
        const int fd = os_fd_open(path.c_str(), OS_O_RDONLY);
        if (fd < 0)
            return false;
        bool ok = !os_fd_stat(fd, &st) && st.is_regular && st.size >= 16 && st.size <= (32u << 20);
        if (ok) {
            data_.resize(size_t(st.size));
            size_t pos = 0;
            while (pos < data_.size()) {
                const int64_t n = os_fd_read(fd, data_.data() + pos, data_.size() - pos);
                if (n <= 0 || uint64_t(n) > data_.size() - pos) {
                    ok = false;
                    break;
                }
                pos += size_t(n);
            }
            uint8_t extra;
            if (ok && os_fd_read(fd, &extra, 1) != 0)
                ok = false;
        }
        os_fd_close(fd);
        auto reject = [&] {
            records_.clear();
            data_.clear();
            return false;
        };
        if (!ok || std::memcmp(data_.data(), "RKFXPK01", 8) || u32(data_.data() + 12))
            return reject();
        const uint32_t count = u32(data_.data() + 8);
        if (count > 512)
            return reject();
        size_t pos = 16;
        for (uint32_t i = 0; i < count; ++i) {
            if (data_.size() - pos < 4)
                return reject();
            const size_t size = u32(data_.data() + pos);
            pos += 4;
            if (size < 40 || size > (1u << 20) || size > data_.size() - pos)
                return reject();
            const uint8_t *p = data_.data() + pos;
            if (std::memcmp(p, "RKFXO001", 8) || u32(p + 12) != 1 ||
                hash(p, size - 8) != (uint64_t(u32(p + size - 8)) |
                                       uint64_t(u32(p + size - 4)) << 32))
                return reject();
            const uint32_t flags = u32(p + 8), ids = u32(p + 16), src = u32(p + 20);
            const uint32_t bytes = u32(p + 24), diag = u32(p + 28);
            if (!bytes || uint64_t(40) + ids + src + bytes + diag != size)
                return reject();
            const char *q = reinterpret_cast<const char *>(p + 32);
            if (std::string_view(q, ids) != identity)
                return reject();
            q += ids;
            Record r{{q, src}, {q + src, bytes}, {q + src + bytes, diag}, flags};
            const size_t key = std::hash<std::string_view>{}(r.source);
            const auto range = records_.equal_range(key);
            for (auto it = range.first; it != range.second; ++it)
                if (it->second.flags == flags && it->second.source == r.source)
                    return reject();
            records_.emplace(key, r);
            pos += size;
        }
        return pos == data_.size() ? true : reject();
    }

    std::optional<EffectCompileResult> find(std::string_view source, uint32_t flags) const {
        const auto range = records_.equal_range(std::hash<std::string_view>{}(source));
        for (auto it = range.first; it != range.second; ++it) {
            const auto &r = it->second;
            if (r.flags == flags && r.source == source)
                return EffectCompileResult{{r.bytes.begin(), r.bytes.end()}, std::string(r.diagnostics)};
        }
        return std::nullopt;
    }

    size_t size() const { return records_.size(); }
};

// Replay directories are read-only for the duration of a run. Keep verified
// results in RAM so repeated effects avoid SD opens and checksum scans. The
// disk cache still verifies the complete key and checksum on the first read.
class NativeFxoReplayCache {
    const EffectCompileDiskCache &disk_;
    NativeFxoPack pack_;
    EffectCompileCache memory_;
    std::mutex mutex_;
    uint64_t hits_ = 0, reads_ = 0, pack_hits_ = 0;

  public:
    explicit NativeFxoReplayCache(const EffectCompileDiskCache &disk,
                                  size_t max_bytes = 8u << 20, size_t max_entries = 128,
                                  bool enable_pack = true)
        : disk_(disk), memory_(max_bytes, max_entries) {
        if (enable_pack)
            pack_.open(disk.pack_path(), disk.identity());
    }

    std::optional<EffectCompileResult> find(std::string_view source, uint32_t flags,
                                            bool diagnose_miss = false) {
        const EffectCompileKey key{source, flags, true};
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto hit = pack_.find(source, flags)) {
            ++pack_hits_;
            return hit;
        }
        if (const auto *hit = memory_.find(key)) {
            ++hits_;
            return *hit;
        }
        ++reads_;
        auto result = disk_.find(key, diagnose_miss);
        if (result && result->diagnostics.find('\0') == std::string::npos)
            memory_.insert(key, result->bytes.data(), result->bytes.size(),
                           result->diagnostics.c_str());
        return result;
    }

    struct Stats {
        uint64_t hits, reads, pack_hits;
        size_t entries, bytes, pack_entries;
    };
    Stats stats() {
        std::lock_guard<std::mutex> lock(mutex_);
        return {hits_, reads_, pack_hits_, memory_.size(), memory_.bytes(), pack_.size()};
    }
};

inline bool native_fxo_replay_enabled(bool requested, bool force_vkd3d, bool recovery_enabled) {
    return requested && !force_vkd3d && recovery_enabled;
}

inline std::optional<EffectCompileResult> find_native_fxo_replay(const EffectCompileDiskCache &disk,
                                                                 std::string_view source,
                                                                 uint32_t flags,
                                                                 bool diagnose_miss = false) {
    return disk.find({source, flags, true}, diagnose_miss);
}
