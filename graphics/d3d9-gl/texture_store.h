#pragma once

#include "texture_resource.h"

#include <cstddef>
#include <cstdint>
#include <new>
#include <unordered_map>
#include <vector>

namespace d3d9_gl {

struct TextureStoreApi {
    void (*gen_textures)(int32_t, uint32_t *) = nullptr;
    void (*delete_textures)(int32_t, const uint32_t *) = nullptr;
    TextureUploadApi upload;
};

struct TextureStoreEntry {
    uint32_t object = 0;
    uint32_t format = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t levels = 0;
};

enum class TextureStoreStatus {
    ok,
    invalid_id,
    already_exists,
    not_found,
    missing_entrypoint,
    object_creation_failed,
    out_of_memory,
    unsupported_format,
    invalid_upload,
};

class Texture2DStore {
  public:
    explicit Texture2DStore(TextureStoreApi api, bool native_dxt)
        : api_(api), native_dxt_(native_dxt) {}

    ~Texture2DStore() {
        clear();
    }

    Texture2DStore(const Texture2DStore &) = delete;
    Texture2DStore &operator=(const Texture2DStore &) = delete;

    TextureStoreStatus create(uint32_t id, uint32_t format, uint32_t width, uint32_t height,
                              const MipSource *levels, size_t level_count, const uint8_t *source,
                              size_t source_bytes) {
        if (!id)
            return TextureStoreStatus::invalid_id;
        if (entries_.find(id) != entries_.end())
            return TextureStoreStatus::already_exists;
        if (!api_.gen_textures || !api_.delete_textures)
            return TextureStoreStatus::missing_entrypoint;

        uint32_t object = 0;
        api_.gen_textures(1, &object);
        if (!object)
            return TextureStoreStatus::object_creation_failed;
        const TextureStoreStatus upload_result = upload_texture(
            object, format, width, height, levels, level_count, source, source_bytes);
        if (upload_result != TextureStoreStatus::ok) {
            api_.delete_textures(1, &object);
            return upload_result;
        }
        try {
            entries_.emplace(id, TextureStoreEntry{object, format, width, height,
                                                   static_cast<uint32_t>(level_count)});
        } catch (const std::bad_alloc &) {
            api_.delete_textures(1, &object);
            return TextureStoreStatus::out_of_memory;
        }
        return TextureStoreStatus::ok;
    }

    TextureStoreStatus update(uint32_t id, uint32_t format, uint32_t width, uint32_t height,
                              const MipSource *levels, size_t level_count, const uint8_t *source,
                              size_t source_bytes) {
        auto entry = entries_.find(id);
        if (entry == entries_.end())
            return TextureStoreStatus::not_found;
        if (level_count > UINT32_MAX)
            return TextureStoreStatus::invalid_upload;
        const TextureStoreStatus upload_result = upload_texture(
            entry->second.object, format, width, height, levels, level_count, source, source_bytes);
        if (upload_result != TextureStoreStatus::ok)
            return upload_result;
        entry->second.format = format;
        entry->second.width = width;
        entry->second.height = height;
        entry->second.levels = static_cast<uint32_t>(level_count);
        return TextureStoreStatus::ok;
    }

    TextureStoreStatus release(uint32_t id) {
        auto entry = entries_.find(id);
        if (entry == entries_.end())
            return TextureStoreStatus::not_found;
        if (!api_.delete_textures)
            return TextureStoreStatus::missing_entrypoint;
        api_.delete_textures(1, &entry->second.object);
        entries_.erase(entry);
        return TextureStoreStatus::ok;
    }

    const TextureStoreEntry *find(uint32_t id) const {
        const auto entry = entries_.find(id);
        return entry == entries_.end() ? nullptr : &entry->second;
    }

    size_t size() const {
        return entries_.size();
    }

    void clear() {
        if (api_.delete_textures) {
            for (const auto &entry : entries_)
                api_.delete_textures(1, &entry.second.object);
        }
        entries_.clear();
    }

  private:
    TextureStoreApi api_;
    bool native_dxt_;
    std::unordered_map<uint32_t, TextureStoreEntry> entries_;
    std::vector<uint8_t> scratch_;

    TextureStoreStatus upload_texture(uint32_t object, uint32_t format, uint32_t width,
                                      uint32_t height, const MipSource *levels, size_t level_count,
                                      const uint8_t *source, size_t source_bytes) {
        TextureUploadStatus result;
        try {
            result = upload_texture_2d(api_.upload, object, format, width, height, levels,
                                       level_count, source, source_bytes, native_dxt_, scratch_);
        } catch (const std::bad_alloc &) {
            return TextureStoreStatus::out_of_memory;
        }
        switch (result) {
        case TextureUploadStatus::ok:
            return TextureStoreStatus::ok;
        case TextureUploadStatus::unsupported_format:
            return TextureStoreStatus::unsupported_format;
        case TextureUploadStatus::invalid_request:
            return TextureStoreStatus::invalid_upload;
        case TextureUploadStatus::missing_entrypoint:
            return TextureStoreStatus::missing_entrypoint;
        }
        return TextureStoreStatus::invalid_upload;
    }
};

} // namespace d3d9_gl
