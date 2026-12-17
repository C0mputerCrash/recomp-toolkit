#pragma once

#include "texture_store.h"

#include <array>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace d3d9_gl {

// Reuse the existing texture upload dispatch. Context-specific wrappers
// provide compatible function pointers, as in the shared resource fixture.
struct TextureSnapshotApi {
    TextureStoreApi textures;
    uint32_t (*get_error)() = nullptr;
};

using TextureSnapshotProcResolver = void *(*)(void *context, const char *name);

inline bool load_texture_snapshot_api(TextureSnapshotProcResolver resolve, void *context,
                                      TextureSnapshotApi &out, std::string &error) {
    TextureSnapshotApi api;
    if (!resolve) {
        error = "null GL texture snapshot resolver";
        return false;
    }
#define D9_TEXTURE_LOAD(field, symbol)                                                             \
    api.field = reinterpret_cast<decltype(api.field)>(resolve(context, "gl" symbol));              \
    if (!api.field) {                                                                              \
        error = "missing gl" symbol;                                                               \
        return false;                                                                              \
    }
    D9_TEXTURE_LOAD(textures.gen_textures, "GenTextures")
    D9_TEXTURE_LOAD(textures.delete_textures, "DeleteTextures")
    D9_TEXTURE_LOAD(textures.upload.bind_texture, "BindTexture")
    D9_TEXTURE_LOAD(textures.upload.tex_image_2d, "TexImage2D")
    D9_TEXTURE_LOAD(textures.upload.tex_image_3d, "TexImage3D")
    D9_TEXTURE_LOAD(textures.upload.tex_parameter_i, "TexParameteri")
    D9_TEXTURE_LOAD(textures.upload.pixel_store_i, "PixelStorei")
    D9_TEXTURE_LOAD(get_error, "GetError")
#undef D9_TEXTURE_LOAD
    api.textures.upload.compressed_tex_image_2d =
        reinterpret_cast<decltype(api.textures.upload.compressed_tex_image_2d)>(
            resolve(context, "glCompressedTexImage2D"));
    api.textures.upload.compressed_tex_image_3d =
        reinterpret_cast<decltype(api.textures.upload.compressed_tex_image_3d)>(
            resolve(context, "glCompressedTexImage3D"));
    out = api;
    error.clear();
    return true;
}

enum class TextureSnapshotStatus {
    ok,
    wrong_context,
    invalid_resource,
    unsupported_resource,
    stale_or_locked,
    readback_failed,
    invalid_layout,
    retained_capacity,
    allocation_failed,
    missing_entrypoint,
    object_creation_failed,
    driver_error,
    upload_failed,
};

enum class TextureEvictionPolicy {
    fail_closed,
    lru,
};

struct TextureSnapshotResult {
    TextureSnapshotStatus status = TextureSnapshotStatus::ok;
    uint32_t object = 0;
    uint32_t gl_error = 0;
    uint32_t level = 0;
    bool cache_hit = false;
};

// One cache per device/current GL context. It samples 2D, cube and volume
// textures with CPU-authoritative mip chains; never attach these objects to
// an FBO or use them as a GPU write destination. IDs must be stable for
// their COM lifetime; release(id) before ID reuse. The resource and its
// CPU bytes must not mutate concurrently with resolve().
//
// Caller provides a clean unpack state (no PBO, zero unpack row length/
// skips, unpack alignment 4), binds the desired texture unit, and rebinds
// returned object names after each resolve. GL objects can change on update.
// Explicit shutdown before destroying the current context. No destructor
// entry points: abandon_context only after irreversible context destruction.
class TextureSnapshotCache {
  public:
    using Current = bool (*)(void *);
    TextureSnapshotCache(TextureSnapshotApi api, Current current, void *context, bool native_dxt,
                         size_t max_entries, size_t byte_budget,
                         TextureEvictionPolicy eviction_policy = TextureEvictionPolicy::fail_closed)
        : api_(api), current_(current), context_(context), native_dxt_(native_dxt),
          max_entries_(max_entries), budget_(byte_budget), eviction_policy_(eviction_policy) {}
    TextureSnapshotCache(const TextureSnapshotCache &) = delete;
    TextureSnapshotCache &operator=(const TextureSnapshotCache &) = delete;

    // Resolving one sampler can evict another sampler of the same draw before
    // the GL objects are bound. Keep all resources used by that draw alive.
    class DrawProtection {
      public:
        DrawProtection(TextureSnapshotCache &cache, const uint32_t *ids, size_t count)
            : cache_(cache) {
            cache_.protected_count_ = std::min(count, cache_.protected_ids_.size());
            std::copy_n(ids, cache_.protected_count_, cache_.protected_ids_.begin());
        }
        ~DrawProtection() {
            cache_.protected_count_ = 0;
        }
        DrawProtection(const DrawProtection &) = delete;
        DrawProtection &operator=(const DrawProtection &) = delete;

      private:
        TextureSnapshotCache &cache_;
    };

    void set_eviction_policy(TextureEvictionPolicy policy) {
        eviction_policy_ = policy;
    }
    TextureEvictionPolicy eviction_policy() const {
        return eviction_policy_;
    }
    uint64_t access_sequence() const {
        return access_seq_;
    }
    size_t evicted_count() const {
        return evicted_count_;
    }

    template <class Resource> TextureSnapshotResult resolve(uint32_t id, const Resource &resource) {
        using Status = TextureSnapshotStatus;
        if (!is_current())
            return {Status::wrong_context};
        if (!id)
            return {Status::invalid_resource};
        if (!api_.textures.gen_textures || !api_.textures.delete_textures || !api_.get_error)
            return {Status::missing_entrypoint};
        const auto d = resource.texture_descriptor();
        if (d.status.code != decltype(d.status.code)::Ok)
            return {Status::invalid_resource};
        const auto &desc = d.descriptor;
        const bool cube = desc.resource_type == 5;
        const bool volume = desc.resource_type == 4;
        const uint32_t face_count = cube ? 6 : 1;
        // D3DRTYPE_TEXTURE, D3DRTYPE_CUBETEXTURE or D3DRTYPE_VOLUMETEXTURE.
        // Render-target textures are permitted only while their CPU shadow is
        // authoritative; the resource adapter rejects GPU-newer levels.
        if ((desc.resource_type != 3 && !cube && !volume) ||
            ((!volume && desc.depth != 1) || !desc.depth) || desc.pool > 1 ||
            (desc.usage & 0x402u) || !supported_texture_format(desc.format) ||
            (cube && desc.width != desc.height))
            return {Status::unsupported_resource};
        if (!desc.levels ||
            desc.levels > full_mip_count(desc.width, desc.height, volume ? desc.depth : 1))
            return {Status::invalid_layout};
        const auto it = entries_.find(id);
        const bool exists = it != entries_.end();
        if (!exists && eviction_policy_ == TextureEvictionPolicy::fail_closed &&
            entries_.size() >= max_entries_)
            return {Status::retained_capacity};
        if (!exists && max_entries_ == 0)
            return {Status::retained_capacity};
        Entry candidate;
        candidate.format = desc.format;
        candidate.width = desc.width;
        candidate.height = desc.height;
        candidate.depth = desc.depth;
        candidate.levels = desc.levels;
        candidate.resource_type = desc.resource_type;
        if (exists &&
            (it->second.format != candidate.format || it->second.width != candidate.width ||
             it->second.height != candidate.height || it->second.depth != candidate.depth ||
             it->second.levels != candidate.levels ||
             it->second.resource_type != candidate.resource_type))
            return {Status::invalid_resource};
        std::array<std::array<MipSource, 32>, 6> face_sources{};
        std::array<std::array<const uint8_t *, 32>, 6> face_bytes{};
        std::array<std::array<size_t, 32>, 6> face_level_sizes{};
        std::array<size_t, 6> face_offsets{}, face_sizes{};
        size_t source_bytes = 0;
        bool unchanged = exists;
        size_t logical_bytes_total = 0;
        for (uint32_t face = 0; face < face_count; ++face) {
            face_offsets[face] = source_bytes;
            const size_t face_start = source_bytes;
            uint32_t width = desc.width, height = desc.height;
            uint32_t depth = volume ? desc.depth : 1;
            for (uint32_t level = 0; level < desc.levels; ++level) {
                const auto m = resource.cpu_texture_snapshot_face_level(face, level);
                if (m.status.code != decltype(m.status.code)::Ok)
                    return {Status::stale_or_locked, 0, 0, level};
                const auto ld = resource.texture_level_descriptor(face, level);
                if (ld.status.code != decltype(ld.status.code)::Ok ||
                    ld.descriptor.width != width || ld.descriptor.height != height ||
                    ld.descriptor.depth != depth || ld.descriptor.format != desc.format ||
                    ld.descriptor.levels != desc.levels)
                    return {Status::invalid_layout, 0, 0, level};
                const auto &data = resource.level_bytes(face, level);
                TextureUpload layout;
                if (!describe_texture(desc.format, width, height, m.pitch, layout) ||
                    layout.source_bytes > std::numeric_limits<size_t>::max() / depth ||
                    m.size != layout.source_bytes * depth || m.size != data.size() ||
                    !data.data() || m.size > std::numeric_limits<size_t>::max() - source_bytes)
                    return {Status::invalid_layout, 0, 0, level};
                candidate.generations[face][level] = m.generation;
                if (exists) {
                    if (m.generation < it->second.generations[face][level])
                        return {Status::invalid_resource, 0, 0, level};
                    unchanged &= m.generation == it->second.generations[face][level];
                }
                face_sources[face][level] = {source_bytes - face_start, m.pitch};
                face_bytes[face][level] = data.data();
                face_level_sizes[face][level] = m.size;
                source_bytes += m.size;
                face_sizes[face] += m.size;
                width = std::max(1u, width / 2);
                height = std::max(1u, height / 2);
                depth = std::max(1u, depth / 2);
            }
            const bool logical_packed =
                float_color_format(desc.format) || (native_dxt_ && desc.format != 28);
            size_t logical_face = 0;
            if (volume) {
                VolumeMipChain chain;
                if (!plan_volume_mip_chain(desc.format, desc.width, desc.height, desc.depth,
                                           face_sources[face].data(), desc.levels, face_sizes[face],
                                           std::numeric_limits<size_t>::max(), chain))
                    return {Status::invalid_layout};
                logical_face = logical_packed ? chain.packed_bytes : chain.rgba8_bytes;
            } else {
                MipChain chain;
                if (!plan_mip_chain(desc.format, desc.width, desc.height, face_sources[face].data(),
                                    desc.levels, face_sizes[face],
                                    std::numeric_limits<size_t>::max(), chain))
                    return {Status::invalid_layout};
                logical_face = logical_packed ? chain.packed_bytes : chain.rgba8_bytes;
            }
            if (logical_face > std::numeric_limits<size_t>::max() - logical_bytes_total)
                return {Status::invalid_layout};
            logical_bytes_total += logical_face;
        }
        if (unchanged) {
            it->second.last_used = ++access_seq_;
            return {Status::ok, it->second.object, 0, 0, true};
        }
        candidate.bytes = logical_bytes_total;
        if (candidate.bytes > budget_ || source_bytes > budget_)
            return {Status::retained_capacity};
        if (eviction_policy_ == TextureEvictionPolicy::lru) {
            const size_t target_entries = exists ? max_entries_ : max_entries_ - 1;
            const auto evict = evict_lru_to_fit(target_entries, candidate.bytes, id);
            if (evict.status != Status::ok)
                return evict;
        }
        // Count both old and candidate until the replacement succeeds.
        // This is a conservative logical texel budget, not measured VRAM.
        // Caller can explicitly release/evict and retry if necessary.
        if ((!exists && entries_.size() >= max_entries_) || candidate.bytes > budget_ - used_)
            return {Status::retained_capacity};
        try {
            staging_.resize(source_bytes);
            for (uint32_t face = 0; face < face_count; ++face)
                for (uint32_t level = 0; level < desc.levels; ++level) {
                    const auto &mip = face_sources[face][level];
                    std::memcpy(staging_.data() + face_offsets[face] + mip.offset,
                                face_bytes[face][level], face_level_sizes[face][level]);
                }
        } catch (const std::bad_alloc &) {
            return {Status::allocation_failed};
        } catch (const std::length_error &) {
            return {Status::allocation_failed};
        }
        if (auto e = api_.get_error())
            return {Status::driver_error, 0, e};
        api_.textures.gen_textures(1, &candidate.object);
        auto e = api_.get_error();
        if (e || !candidate.object) {
            if (candidate.object)
                api_.textures.delete_textures(1, &candidate.object);
            return {e ? Status::driver_error : Status::object_creation_failed, 0, e};
        }
        TextureUploadStatus upload;
        try {
            if (volume) {
                upload = upload_texture_3d(api_.textures.upload, candidate.object, desc.format,
                                           desc.width, desc.height, desc.depth,
                                           face_sources[0].data(), desc.levels, staging_.data(),
                                           face_sizes[0], native_dxt_, scratch_);
            } else if (cube) {
                std::array<const MipSource *, 6> levels{};
                std::array<const uint8_t *, 6> sources{};
                std::array<size_t, 6> sizes{};
                for (uint32_t face = 0; face < face_count; ++face) {
                    levels[face] = face_sources[face].data();
                    sources[face] = staging_.data() + face_offsets[face];
                    sizes[face] = face_sizes[face];
                }
                upload = upload_texture_cube(api_.textures.upload, candidate.object, desc.format,
                                             desc.width, desc.height, levels.data(), sources.data(),
                                             sizes.data(), desc.levels, native_dxt_, scratch_);
            } else {
                upload =
                    upload_texture_2d(api_.textures.upload, candidate.object, desc.format,
                                      desc.width, desc.height, face_sources[0].data(), desc.levels,
                                      staging_.data(), face_sizes[0], native_dxt_, scratch_);
            }
        } catch (const std::bad_alloc &) {
            api_.textures.delete_textures(1, &candidate.object);
            return {Status::allocation_failed};
        } catch (const std::length_error &) {
            api_.textures.delete_textures(1, &candidate.object);
            return {Status::allocation_failed};
        }
        e = api_.get_error();
        if (upload != TextureUploadStatus::ok || e) {
            api_.textures.delete_textures(1, &candidate.object);
            return {e                                                   ? Status::driver_error
                    : upload == TextureUploadStatus::missing_entrypoint ? Status::missing_entrypoint
                                                                        : Status::upload_failed,
                    0, e};
        }
        candidate.last_used = ++access_seq_;
        if (exists) {
            const auto current_it = entries_.find(id);
            api_.textures.delete_textures(1, &current_it->second.object);
            if ((e = api_.get_error()) != 0) {
                api_.textures.delete_textures(1, &candidate.object);
                return {Status::driver_error, 0, e};
            }
            used_ -= current_it->second.bytes;
            current_it->second = candidate;
        } else {
            try {
                entries_.emplace(id, candidate);
            } catch (const std::bad_alloc &) {
                api_.textures.delete_textures(1, &candidate.object);
                return {Status::allocation_failed};
            }
        }
        used_ += candidate.bytes;
        return {Status::ok, candidate.object};
    }

    // Final release of a never-sampled ID is a no-op. Old in-flight GL
    // texture references remain valid under GL deletion semantics.
    TextureSnapshotResult release(uint32_t id) {
        using Status = TextureSnapshotStatus;
        if (!is_current())
            return {Status::wrong_context};
        if (!id)
            return {Status::invalid_resource};
        const auto it = entries_.find(id);
        if (it == entries_.end())
            return {};
        if (auto e = api_.get_error())
            return {Status::driver_error, 0, e};
        api_.textures.delete_textures(1, &it->second.object);
        if (auto e = api_.get_error())
            return {Status::driver_error, 0, e};
        used_ -= it->second.bytes;
        entries_.erase(it);
        return {};
    }

    TextureSnapshotResult evict_unused_before(uint64_t min_access_seq, uint32_t protected_id = 0) {
        using Status = TextureSnapshotStatus;
        if (!is_current())
            return {Status::wrong_context};
        std::vector<uint32_t> stale_ids;
        for (const auto &kv : entries_)
            if (kv.first != protected_id && kv.second.last_used < min_access_seq)
                stale_ids.push_back(kv.first);
        for (const uint32_t stale_id : stale_ids) {
            const auto r = release(stale_id);
            if (r.status != Status::ok)
                return r;
            ++evicted_count_;
        }
        return {};
    }

    TextureSnapshotResult shutdown() {
        if (!is_current())
            return {TextureSnapshotStatus::wrong_context};
        while (!entries_.empty()) {
            const auto r = release(entries_.begin()->first);
            if (r.status != TextureSnapshotStatus::ok)
                return r;
        }
        abandon_context();
        return {};
    }

    void abandon_context() {
        entries_.clear();
        used_ = 0;
        std::vector<uint8_t>().swap(staging_);
        std::vector<uint8_t>().swap(scratch_);
    }
    size_t size() const {
        return entries_.size();
    }
    size_t logical_bytes() const {
        return used_;
    }

  private:
    struct Entry {
        uint32_t object = 0, format = 0, width = 0, height = 0, depth = 0, levels = 0,
                 resource_type = 0;
        size_t bytes = 0;
        uint64_t last_used = 0;
        std::array<std::array<uint64_t, 32>, 6> generations{};
    };
    TextureSnapshotResult evict_lru_to_fit(size_t target_entries, size_t needed_bytes,
                                           uint32_t protected_id) {
        using Status = TextureSnapshotStatus;
        while (entries_.size() > target_entries || needed_bytes > budget_ - used_) {
            uint32_t victim = 0;
            uint64_t oldest_seq = std::numeric_limits<uint64_t>::max();
            for (const auto &kv : entries_) {
                if (kv.first == protected_id ||
                    std::find(protected_ids_.begin(), protected_ids_.begin() + protected_count_,
                              kv.first) != protected_ids_.begin() + protected_count_)
                    continue;
                if (kv.second.last_used < oldest_seq) {
                    oldest_seq = kv.second.last_used;
                    victim = kv.first;
                }
            }
            if (!victim)
                return {Status::retained_capacity};
            const auto r = release(victim);
            if (r.status != Status::ok)
                return r;
            ++evicted_count_;
        }
        return {};
    }
    bool is_current() const {
        return current_ && current_(context_);
    }
    TextureSnapshotApi api_;
    Current current_;
    void *context_;
    bool native_dxt_;
    size_t max_entries_, budget_, used_ = 0;
    TextureEvictionPolicy eviction_policy_ = TextureEvictionPolicy::fail_closed;
    uint64_t access_seq_ = 0;
    size_t evicted_count_ = 0;
    std::array<uint32_t, 32> protected_ids_{};
    size_t protected_count_ = 0;
    std::unordered_map<uint32_t, Entry> entries_;
    std::vector<uint8_t> staging_, scratch_;
};

} // namespace d3d9_gl
