#pragma once

#include "gl_program_binary.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

namespace d3d9_gl {

struct ProgramBinaryDiskCacheConfig {
    std::string directory;
    size_t max_blob_bytes = 4u * 1024u * 1024u;
    size_t max_entries = 1024u;
};

struct ProgramBinaryDiskCacheStats {
    size_t hits = 0;
    size_t misses = 0;
    size_t stores = 0;
    size_t corrupt_rejections = 0;
    size_t oversized_rejections = 0;
    size_t io_errors = 0;
};

struct ProgramBinaryFileOps {
    bool (*read_file)(void *user, const std::string &path, size_t max_bytes,
                      std::vector<uint8_t> &out, bool &not_found, bool &too_large) = nullptr;
    bool (*write_file_replace)(void *user, const std::string &path, const uint8_t *data,
                               size_t size) = nullptr;
    void (*remove_file)(void *user, const std::string &path) = nullptr;
    void *user = nullptr;
};

namespace detail {

inline bool stdio_read_file(void *, const std::string &path, size_t max_bytes,
                            std::vector<uint8_t> &out, bool &not_found, bool &too_large) {
    out.clear();
    not_found = false;
    too_large = false;
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
        not_found = true;
        return false;
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return false;
    }
    const long len = std::ftell(f);
    if (len < 0) {
        std::fclose(f);
        return false;
    }
    if (size_t(len) > max_bytes) {
        std::fclose(f);
        too_large = true;
        return false;
    }
    if (std::fseek(f, 0, SEEK_SET) != 0) {
        std::fclose(f);
        return false;
    }
    out.resize(size_t(len));
    const size_t n = len > 0 ? std::fread(out.data(), 1, size_t(len), f) : 0;
    std::fclose(f);
    if (n != size_t(len)) {
        out.clear();
        return false;
    }
    return true;
}

inline bool stdio_write_file_replace(void *, const std::string &path, const uint8_t *data,
                                     size_t size) {
    const std::string tmp = path + ".tmp";
    std::FILE *f = std::fopen(tmp.c_str(), "wb");
    if (!f)
        return false;
    const size_t written = size > 0 ? std::fwrite(data, 1, size, f) : 0;
    const int closed = std::fclose(f);
    if (written != size || closed != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) == 0)
        return true;
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) == 0)
        return true;
    std::remove(tmp.c_str());
    return false;
}

inline void stdio_remove_file(void *, const std::string &path) {
    std::remove(path.c_str());
}

inline std::string format_hex_u64(uint64_t value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[size_t(i)] = hex[value & 0xfu];
        value >>= 4;
    }
    return out;
}

} // namespace detail

inline ProgramBinaryFileOps default_program_binary_file_ops() {
    ProgramBinaryFileOps ops{};
    ops.read_file = detail::stdio_read_file;
    ops.write_file_replace = detail::stdio_write_file_replace;
    ops.remove_file = detail::stdio_remove_file;
    return ops;
}

class ProgramBinaryDiskCache {
  public:
    explicit ProgramBinaryDiskCache(ProgramBinaryDiskCacheConfig config,
                                    ProgramBinaryFileOps ops = default_program_binary_file_ops())
        : config_(std::move(config)), ops_(ops) {}

    bool enabled() const {
        return !config_.directory.empty() &&
               config_.max_blob_bytes > detail::kProgramBinaryHeaderBytes &&
               config_.max_entries > 0 && ops_.read_file && ops_.write_file_replace &&
               ops_.remove_file;
    }

    std::string blob_path(uint64_t key) const {
        if (config_.directory.empty())
            return {};
        std::string path = config_.directory;
        if (path.back() != '/' && path.back() != '\\')
            path.push_back('/');
        path += detail::format_hex_u64(key);
        path += ".d9pb";
        return path;
    }

    const ProgramBinaryDiskCacheStats &stats() const {
        return stats_;
    }

    bool load_blob(uint64_t key, ProgramBinaryBlob &out, std::string &error) {
        out = {};
        if (!enabled()) {
            error = "program binary disk cache is disabled";
            return false;
        }
        const std::string path = blob_path(key);
        std::vector<uint8_t> raw;
        bool not_found = false;
        bool too_large = false;
        if (!ops_.read_file(ops_.user, path, config_.max_blob_bytes, raw, not_found, too_large)) {
            if (not_found) {
                ++stats_.misses;
                error = "cached program binary not found";
            } else if (too_large) {
                ++stats_.oversized_rejections;
                ops_.remove_file(ops_.user, path);
                error = "cached program binary exceeded max_blob_bytes";
            } else {
                ++stats_.io_errors;
                error = "failed to read cached program binary";
            }
            return false;
        }
        if (!decode_program_binary_blob(raw.data(), raw.size(), key, out, error)) {
            ++stats_.corrupt_rejections;
            ops_.remove_file(ops_.user, path);
            return false;
        }
        known_keys_.insert(key);
        ++stats_.hits;
        return true;
    }

    bool store_blob(uint64_t key, GlEnum binary_format, const uint8_t *bytes, size_t size,
                    std::string &error) {
        if (!enabled()) {
            error = "program binary disk cache is disabled";
            return false;
        }
        if (!bytes || !size || size > config_.max_blob_bytes - detail::kProgramBinaryHeaderBytes) {
            ++stats_.oversized_rejections;
            error = "program binary exceeds max_blob_bytes";
            return false;
        }
        if (known_keys_.find(key) == known_keys_.end() &&
            known_keys_.size() >= config_.max_entries) {
            error = "program binary disk cache reached max_entries";
            return false;
        }
        std::vector<uint8_t> encoded;
        if (!encode_program_binary_blob(key, binary_format, bytes, size, encoded)) {
            error = "failed to encode program binary blob";
            return false;
        }
        if (!ops_.write_file_replace(ops_.user, blob_path(key), encoded.data(), encoded.size())) {
            ++stats_.io_errors;
            error = "failed to write cached program binary";
            return false;
        }
        known_keys_.insert(key);
        ++stats_.stores;
        error.clear();
        return true;
    }

    bool try_load_program(const ProgramBinaryApi &api, uint64_t key, GlUInt &out_program,
                          std::string &error) {
        out_program = 0;
        if (!program_binary_supported(api)) {
            error = "OpenGL program binaries are not supported";
            return false;
        }
        ProgramBinaryBlob blob;
        if (!load_blob(key, blob, error))
            return false;
        const GlUInt prog = load_program_binary(api, blob.binary_format, blob.bytes.data(),
                                                blob.bytes.size(), error);
        if (!prog) {
            ops_.remove_file(ops_.user, blob_path(key));
            return false;
        }
        out_program = prog;
        return true;
    }

    bool try_store_program(const ProgramBinaryApi &api, uint64_t key, GlUInt program,
                           std::string &error) {
        GlEnum format = 0;
        std::vector<uint8_t> bytes;
        if (!extract_program_binary(api, program, format, bytes, error))
            return false;
        return store_blob(key, format, bytes.data(), bytes.size(), error);
    }

  private:
    ProgramBinaryDiskCacheConfig config_;
    ProgramBinaryFileOps ops_;
    ProgramBinaryDiskCacheStats stats_{};
    std::unordered_set<uint64_t> known_keys_;
};

} // namespace d3d9_gl
