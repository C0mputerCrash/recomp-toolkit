#pragma once
#include "../platform/os.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct FxoSourceRecord {
    uint32_t flags = 0;
    std::string source;
};

class FxoSourceCapture {
    static constexpr unsigned max_captures = 64;
    static constexpr size_t max_source_bytes = 1u << 20;
    static constexpr std::string_view magic = "RKFXSRC1";

    std::string dir_;
    std::mutex mu_;
    unsigned count_ = 0;
    std::set<std::pair<uint64_t, uint32_t>> seen_;

    static void append_u32(std::vector<uint8_t> &out, uint32_t v) {
        for (unsigned i = 0; i < 4; ++i)
            out.push_back(uint8_t(v >> (i * 8)));
    }

    static uint32_t read_u32(const uint8_t *p) {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
               (uint32_t(p[3]) << 24);
    }

  public:
    explicit FxoSourceCapture(const char *dir) {
        if (!dir || !*dir)
            return;
        OsStat st{};
        if (os_lstat(dir, &st) == 0 && st.is_dir && !st.is_symlink)
            dir_ = dir;
    }

    bool enabled() const {
        return !dir_.empty();
    }

    std::optional<std::string> save(uint64_t source_fnv, uint32_t flags, std::string_view source) {
        if (!enabled() || source.size() > max_source_bytes)
            return std::nullopt;
        std::lock_guard<std::mutex> lock(mu_);
        if (count_ >= max_captures || !seen_.emplace(source_fnv, flags).second)
            return std::nullopt;

        char name[64];
        std::snprintf(name, sizeof name, "/fxsrc_%016llx_%08x.bin", (unsigned long long)source_fnv,
                      flags);
        std::string path = dir_ + name;

        std::vector<uint8_t> buf;
        buf.reserve(16 + source.size());
        buf.insert(buf.end(), magic.begin(), magic.end());
        append_u32(buf, flags);
        append_u32(buf, uint32_t(source.size()));
        buf.insert(buf.end(), source.begin(), source.end());

        const int fd = os_fd_open(path.c_str(), OS_O_WRONLY | OS_O_CREAT | OS_O_TRUNC);
        if (fd < 0)
            return std::nullopt;
        size_t off = 0;
        while (off < buf.size()) {
            const int64_t n = os_fd_write(fd, buf.data() + off, buf.size() - off);
            if (n <= 0) {
                os_fd_close(fd);
                return std::nullopt;
            }
            off += size_t(n);
        }
        os_fd_close(fd);
        ++count_;
        return path;
    }

    static std::optional<FxoSourceRecord> load(const std::string &path) {
        OsStat st{};
        if (os_lstat(path.c_str(), &st) != 0 || !st.is_regular || st.is_symlink || st.size < 16 ||
            st.size > 16 + max_source_bytes)
            return std::nullopt;
        const int fd = os_fd_open(path.c_str(), OS_O_RDONLY);
        if (fd < 0)
            return std::nullopt;
        std::vector<uint8_t> buf(size_t(st.size));
        size_t off = 0;
        while (off < buf.size()) {
            const int64_t n = os_fd_read(fd, buf.data() + off, buf.size() - off);
            if (n <= 0) {
                os_fd_close(fd);
                return std::nullopt;
            }
            off += size_t(n);
        }
        os_fd_close(fd);
        if (std::memcmp(buf.data(), magic.data(), magic.size()) != 0)
            return std::nullopt;
        const uint32_t flags = read_u32(buf.data() + 8);
        const uint32_t len = read_u32(buf.data() + 12);
        if (16u + uint64_t(len) != buf.size())
            return std::nullopt;
        FxoSourceRecord rec;
        rec.flags = flags;
        rec.source.assign(reinterpret_cast<const char *>(buf.data() + 16), len);
        return rec;
    }
};
