#pragma once

#include "render_target.h"

#include <map>
#include <memory>
#include <tuple>
#include <unordered_map>

namespace d3d9_gl {

struct D3d9ColorView {
    uint32_t view_id = 0;
    uint32_t resource_id = 0;
    uint32_t resource_type = 0;
    uint32_t face = 0;
    uint32_t level = 0;
    uint32_t format = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t usage = 0;
    uint32_t levels = 1;
    uint32_t multisample = 0;
    bool volume = false;
};

struct D3d9DepthView {
    uint32_t view_id = 0;
    uint32_t resource_id = 0;
    uint32_t format = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    RtUInt external_renderbuffer = 0;
    bool texture_backed = false;
};

enum class RenderTargetCacheStatus {
    ok,
    invalid_view,
    unsupported_color,
    unsupported_depth,
    missing_entrypoint,
    object_creation_failed,
    incomplete_framebuffer,
    driver_error,
};

struct RenderTargetCacheResult {
    RenderTargetCacheStatus status = RenderTargetCacheStatus::ok;
    RenderTarget *target = nullptr;
    RtUInt texture = 0;
    uint32_t gl_error = 0;
};

class RenderTargetCache {
  public:
    explicit RenderTargetCache(RenderTargetApi api) : api_(api) {}
    ~RenderTargetCache() {
        abandon_context();
    }

    RenderTargetCache(const RenderTargetCache &) = delete;
    RenderTargetCache &operator=(const RenderTargetCache &) = delete;

    RenderTargetCacheResult resolve(const D3d9ColorView &color, const D3d9DepthView &depth);
    RtUInt texture(uint32_t resource_id) const;
    RenderTargetCacheStatus release(uint32_t id, uint32_t &gl_error);
    RenderTargetCacheStatus shutdown(uint32_t &gl_error);
    void abandon_context() noexcept;

  private:
    struct TargetKey {
        uint32_t color_view = 0;
        uint32_t color_resource = 0;
        uint32_t face = 0;
        uint32_t level = 0;
        bool volume = false;
        uint32_t depth_view = 0;

        bool operator<(const TargetKey &other) const {
            return std::tie(color_view, color_resource, face, level, volume, depth_view) <
                   std::tie(other.color_view, other.color_resource, other.face, other.level,
                            other.volume, other.depth_view);
        }
    };

    struct TextureRecord {
        RtUInt object = 0;
        RtEnum target = 0;
        uint32_t format = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t levels = 0;
    };

    struct DepthRecord {
        RtUInt object = 0;
        uint32_t format = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        bool texture_backed = false;
    };

    struct TargetRecord {
        D3d9ColorView color;
        D3d9DepthView depth;
        std::unique_ptr<RenderTarget> target;
    };

    RenderTargetCacheResult ensure_texture(const D3d9ColorView &color, RtUInt &object,
                                           RtEnum &target);
    RenderTargetCacheStatus ensure_depth(const D3d9DepthView &depth, RtUInt &object,
                                         uint32_t &gl_error);
    RenderTargetApi api_;
    std::unordered_map<uint32_t, TextureRecord> textures_;
    std::unordered_map<uint32_t, DepthRecord> depths_;
    std::map<TargetKey, TargetRecord> targets_;
};

} // namespace d3d9_gl
