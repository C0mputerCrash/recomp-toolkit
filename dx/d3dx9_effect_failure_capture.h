#pragma once
#include "../platform/os.h"
#include <atomic>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

class EffectFailureCapture {
    std::string dir_;
    std::atomic<unsigned> remaining_{16};

  public:
    static constexpr size_t max_source_bytes = 1u << 20;
    explicit EffectFailureCapture(const char *dir) : dir_(dir ? dir : "") {}

    bool enabled() const { return !dir_.empty(); }

    std::optional<std::string> save(uint64_t fingerprint, std::string_view source) {
        OsStat st{};
        if (!enabled() || source.empty() || source.size() > max_source_bytes ||
            os_lstat(dir_.c_str(), &st) || !st.is_dir || st.is_symlink)
            return std::nullopt;
        unsigned remaining = remaining_.load(std::memory_order_relaxed);
        do {
            if (!remaining)
                return std::nullopt;
        } while (!remaining_.compare_exchange_weak(remaining, remaining - 1,
                                                   std::memory_order_relaxed));
        char name[64];
        std::snprintf(name, sizeof name, "/recomp-fx-failure-%016llx-XXXXXX",
                      (unsigned long long)fingerprint);
        std::string path = dir_ + name;
        int fd = os_mkstemp(path.data());
        if (fd < 0)
            return std::nullopt;
        bool ok = true;
        while (!source.empty()) {
            int64_t n = os_fd_write(fd, source.data(), source.size());
            if (n <= 0 || uint64_t(n) > source.size()) {
                ok = false;
                break;
            }
            source.remove_prefix(size_t(n));
        }
        if (os_fd_close(fd))
            ok = false;
        if (!ok) {
            os_unlink(path.c_str());
            return std::nullopt;
        }
        return path;
    }
};
