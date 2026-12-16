#include "render_target_cache.h"

#include <algorithm>

namespace d3d9_gl {
namespace {

constexpr RtEnum gl_texture_2d = 0x0de1;
constexpr RtEnum gl_texture_cube_map = 0x8513;
constexpr RtEnum gl_texture_cube_face_first = 0x8515;
constexpr RtEnum gl_texture_min_filter = 0x2801;
constexpr RtEnum gl_texture_mag_filter = 0x2800;
constexpr RtEnum gl_texture_wrap_s = 0x2802;
constexpr RtEnum gl_texture_wrap_t = 0x2803;
constexpr RtEnum gl_texture_wrap_r = 0x8072;
constexpr RtEnum gl_texture_compare_mode = 0x884c;
constexpr RtEnum gl_texture_base_level = 0x813c;
constexpr RtEnum gl_texture_max_level = 0x813d;
constexpr RtInt gl_nearest = 0x2600;
constexpr RtInt gl_clamp_to_edge = 0x812f;
constexpr RtInt gl_rgba8 = 0x8058;
constexpr RtInt gl_rgb8 = 0x8051;
constexpr RtInt gl_rgb565 = 0x8d62;
constexpr RtInt gl_r16f = 0x822d;
constexpr RtEnum gl_rgba = 0x1908;
constexpr RtEnum gl_rgb = 0x1907;
constexpr RtEnum gl_red = 0x1903;
constexpr RtEnum gl_unsigned_byte = 0x1401;
constexpr RtEnum gl_unsigned_short_5_6_5 = 0x8363;
constexpr RtEnum gl_half_float = 0x140b;
constexpr RtEnum gl_renderbuffer = 0x8d41;
constexpr RtEnum gl_depth_component16 = 0x81a5;
constexpr RtEnum gl_depth_component24 = 0x81a6;
constexpr RtEnum gl_depth_component32 = 0x81a7;
constexpr RtEnum gl_depth24_stencil8 = 0x88f0;
constexpr RtEnum gl_depth_component = 0x1902;
constexpr RtEnum gl_depth_stencil = 0x84f9;
constexpr RtEnum gl_unsigned_short = 0x1403;
constexpr RtEnum gl_unsigned_int = 0x1405;
constexpr RtEnum gl_float = 0x1406;
constexpr RtEnum gl_unsigned_int_24_8 = 0x84fa;

bool depth_format(uint32_t format, RtEnum &internal) {
    switch (format) {
    case 71:
        internal = gl_depth_component32;
        return true;
    case 75:
        internal = gl_depth24_stencil8;
        return true;
    case 77:
        internal = gl_depth_component24;
        return true;
    case 80:
        internal = gl_depth_component16;
        return true;
    default:
        return false;
    }
}

uint32_t mip_extent(uint32_t extent, uint32_t level) {
    while (level-- && extent > 1)
        extent >>= 1;
    return std::max(1u, extent);
}

} // namespace

RenderTargetCacheResult RenderTargetCache::ensure_texture(const D3d9ColorView &color,
                                                          RtUInt &object, RtEnum &target) {
    using Status = RenderTargetCacheStatus;
    if (!color.view_id || !color.resource_id || !color.width || !color.height || !color.levels ||
        color.level >= color.levels || color.volume || !(color.usage & 1u) || color.multisample)
        return {Status::invalid_view};
    if (color.format != 21 && color.format != 22 && color.format != 23 && color.format != 111)
        return {Status::unsupported_color};
    const bool cube = color.resource_type == 5;
    if ((color.resource_type != 1 && color.resource_type != 3 && !cube) ||
        (cube ? color.face >= 6 : color.face != 0) ||
        (color.resource_type == 1 && (color.level || color.levels != 1)))
        return {Status::unsupported_color};
    target = cube ? gl_texture_cube_map : gl_texture_2d;
    const auto existing = textures_.find(color.resource_id);
    if (existing != textures_.end()) {
        const auto &record = existing->second;
        if (record.target != target || record.format != color.format ||
            record.width != color.width || record.height != color.height ||
            record.levels != color.levels)
            return {Status::invalid_view};
        object = record.object;
        return {};
    }
    if (!api_.gen_textures || !api_.delete_textures || !api_.bind_texture || !api_.tex_image_2d ||
        !api_.tex_parameter_i || !api_.get_error)
        return {Status::missing_entrypoint};
    uint32_t error = api_.get_error();
    if (error)
        return {Status::driver_error, nullptr, 0, error};

    TextureRecord record;
    record.target = target;
    record.format = color.format;
    record.width = color.width;
    record.height = color.height;
    record.levels = color.levels;
    api_.gen_textures(1, &record.object);
    error = api_.get_error();
    if (error || !record.object) {
        if (record.object)
            api_.delete_textures(1, &record.object);
        return {error ? Status::driver_error : Status::object_creation_failed, nullptr, 0, error};
    }
    api_.bind_texture(target, record.object);
    api_.tex_parameter_i(target, gl_texture_min_filter, gl_nearest);
    api_.tex_parameter_i(target, gl_texture_mag_filter, gl_nearest);
    api_.tex_parameter_i(target, gl_texture_wrap_s, gl_clamp_to_edge);
    api_.tex_parameter_i(target, gl_texture_wrap_t, gl_clamp_to_edge);
    if (cube)
        api_.tex_parameter_i(target, gl_texture_wrap_r, gl_clamp_to_edge);
    const RtInt internal = color.format == 22    ? gl_rgb8
                           : color.format == 23  ? gl_rgb565
                           : color.format == 111 ? gl_r16f
                                                 : gl_rgba8;
    const RtEnum external = color.format == 111 ? gl_red : color.format == 23 ? gl_rgb : gl_rgba;
    const RtEnum type = color.format == 111  ? gl_half_float
                        : color.format == 23 ? gl_unsigned_short_5_6_5
                                             : gl_unsigned_byte;
    for (uint32_t level = 0; level < color.levels; ++level) {
        const RtSize width = static_cast<RtSize>(mip_extent(color.width, level));
        const RtSize height = static_cast<RtSize>(mip_extent(color.height, level));
        const uint32_t faces = cube ? 6 : 1;
        for (uint32_t face = 0; face < faces; ++face) {
            const RtEnum image_target = cube ? gl_texture_cube_face_first + face : target;
            api_.tex_image_2d(image_target, static_cast<RtInt>(level), internal, width, height, 0,
                              external, type, nullptr);
        }
    }
    error = api_.get_error();
    api_.bind_texture(target, 0);
    const uint32_t unbind_error = api_.get_error();
    if (!error)
        error = unbind_error;
    if (error) {
        api_.delete_textures(1, &record.object);
        return {Status::driver_error, nullptr, 0, error};
    }
    object = record.object;
    textures_.emplace(color.resource_id, record);
    return {};
}

RenderTargetCacheStatus RenderTargetCache::ensure_depth(const D3d9DepthView &depth, RtUInt &object,
                                                        uint32_t &gl_error) {
    using Status = RenderTargetCacheStatus;
    gl_error = 0;
    object = depth.external_renderbuffer;
    if (!depth.view_id)
        return depth.format ? Status::invalid_view : Status::ok;
    RtEnum internal = 0;
    if (!depth.resource_id || !depth.width || !depth.height ||
        !depth_format(depth.format, internal))
        return Status::unsupported_depth;
    if (depth.external_renderbuffer)
        return Status::ok;
    const auto existing = depths_.find(depth.resource_id);
    if (existing != depths_.end()) {
        const auto &record = existing->second;
        if (record.format != depth.format || record.width != depth.width ||
            record.height != depth.height || record.texture_backed != depth.texture_backed)
            return Status::invalid_view;
        object = record.object;
        return Status::ok;
    }
    if (depth.texture_backed) {
        if (!api_.gen_textures || !api_.delete_textures || !api_.bind_texture ||
            !api_.tex_image_2d || !api_.tex_parameter_i || !api_.get_error)
            return Status::missing_entrypoint;
        if ((gl_error = api_.get_error()) != 0)
            return Status::driver_error;
        DepthRecord record;
        record.format = depth.format;
        record.width = depth.width;
        record.height = depth.height;
        record.texture_backed = true;
        api_.gen_textures(1, &record.object);
        gl_error = api_.get_error();
        if (gl_error || !record.object) {
            if (record.object)
                api_.delete_textures(1, &record.object);
            return gl_error ? Status::driver_error : Status::object_creation_failed;
        }
        const RtEnum external = depth.format == 75 ? gl_depth_stencil : gl_depth_component;
        const RtEnum type = depth.format == 75   ? gl_unsigned_int_24_8
                            : depth.format == 80 ? gl_unsigned_short
                            : depth.format == 71 ? gl_float
                                                 : gl_unsigned_int;
        api_.bind_texture(gl_texture_2d, record.object);
        api_.tex_parameter_i(gl_texture_2d, gl_texture_min_filter, gl_nearest);
        api_.tex_parameter_i(gl_texture_2d, gl_texture_mag_filter, gl_nearest);
        api_.tex_parameter_i(gl_texture_2d, gl_texture_wrap_s, gl_clamp_to_edge);
        api_.tex_parameter_i(gl_texture_2d, gl_texture_wrap_t, gl_clamp_to_edge);
        api_.tex_parameter_i(gl_texture_2d, gl_texture_compare_mode, 0);
        api_.tex_parameter_i(gl_texture_2d, gl_texture_base_level, 0);
        api_.tex_parameter_i(gl_texture_2d, gl_texture_max_level, 0);
        api_.tex_image_2d(gl_texture_2d, 0, static_cast<RtInt>(internal),
                          static_cast<RtSize>(depth.width), static_cast<RtSize>(depth.height), 0,
                          external, type, nullptr);
        gl_error = api_.get_error();
        api_.bind_texture(gl_texture_2d, 0);
        const uint32_t unbind_error = api_.get_error();
        if (!gl_error)
            gl_error = unbind_error;
        if (gl_error) {
            api_.delete_textures(1, &record.object);
            return Status::driver_error;
        }
        object = record.object;
        depths_.emplace(depth.resource_id, record);
        return Status::ok;
    }
    if (!api_.gen_renderbuffers || !api_.delete_renderbuffers || !api_.bind_renderbuffer ||
        !api_.renderbuffer_storage || !api_.get_error)
        return Status::missing_entrypoint;
    if ((gl_error = api_.get_error()) != 0)
        return Status::driver_error;
    DepthRecord record;
    record.format = depth.format;
    record.width = depth.width;
    record.height = depth.height;
    api_.gen_renderbuffers(1, &record.object);
    gl_error = api_.get_error();
    if (gl_error || !record.object) {
        if (record.object)
            api_.delete_renderbuffers(1, &record.object);
        return gl_error ? Status::driver_error : Status::object_creation_failed;
    }
    api_.bind_renderbuffer(gl_renderbuffer, record.object);
    api_.renderbuffer_storage(gl_renderbuffer, internal, static_cast<RtSize>(depth.width),
                              static_cast<RtSize>(depth.height));
    gl_error = api_.get_error();
    api_.bind_renderbuffer(gl_renderbuffer, 0);
    const uint32_t unbind_error = api_.get_error();
    if (!gl_error)
        gl_error = unbind_error;
    if (gl_error) {
        api_.delete_renderbuffers(1, &record.object);
        return Status::driver_error;
    }
    object = record.object;
    depths_.emplace(depth.resource_id, record);
    return Status::ok;
}

RenderTargetCacheResult RenderTargetCache::resolve(const D3d9ColorView &color,
                                                   const D3d9DepthView &depth) {
    using Status = RenderTargetCacheStatus;
    if (!color.view_id ||
        (!depth.view_id && (depth.resource_id || depth.format || depth.width || depth.height ||
                            depth.external_renderbuffer || depth.texture_backed)) ||
        (depth.external_renderbuffer && depth.texture_backed))
        return {Status::invalid_view};
    const TargetKey key{color.view_id, color.resource_id, color.face,
                        color.level,   color.volume,      depth.view_id};
    const auto existing = targets_.find(key);
    if (existing != targets_.end())
        return {Status::ok, existing->second.target.get(),
                existing->second.target->color_texture()};

    RtUInt color_object = 0;
    RtEnum color_target = 0;
    auto texture_result = ensure_texture(color, color_object, color_target);
    if (texture_result.status != Status::ok)
        return texture_result;
    RtUInt depth_object = 0;
    uint32_t gl_error = 0;
    const auto depth_status = ensure_depth(depth, depth_object, gl_error);
    if (depth_status != Status::ok)
        return {depth_status, nullptr, 0, gl_error};
    const uint32_t target_width = mip_extent(color.width, color.level);
    const uint32_t target_height = mip_extent(color.height, color.level);
    if (depth.view_id && (depth.width != target_width || depth.height != target_height))
        return {Status::unsupported_depth};
    if (api_.get_error && (gl_error = api_.get_error()) != 0)
        return {Status::driver_error, nullptr, 0, gl_error};

    const RtEnum attachment =
        color.resource_type == 5 ? gl_texture_cube_face_first + color.face : gl_texture_2d;
    auto target = std::make_unique<RenderTarget>(api_);
    const auto created = target->create_view(
        target_width, target_height, color.format, depth.view_id ? depth.format : 0, color_object,
        attachment, color.level, depth_object, depth.texture_backed);
    if (created != RenderTargetStatus::ok) {
        const auto status =
            created == RenderTargetStatus::incomplete_framebuffer   ? Status::incomplete_framebuffer
            : created == RenderTargetStatus::missing_entrypoint     ? Status::missing_entrypoint
            : created == RenderTargetStatus::object_creation_failed ? Status::object_creation_failed
                                                                    : Status::unsupported_color;
        if (api_.get_error)
            gl_error = api_.get_error();
        return {status, nullptr, 0, gl_error};
    }
    auto *result = target.get();
    TargetRecord record{color, depth, std::move(target)};
    targets_.emplace(key, std::move(record));
    return {Status::ok, result, color_object};
}

RtUInt RenderTargetCache::texture(uint32_t resource_id) const {
    const auto it = textures_.find(resource_id);
    if (it != textures_.end())
        return it->second.object;
    const auto depth = depths_.find(resource_id);
    return depth != depths_.end() && depth->second.texture_backed ? depth->second.object : 0;
}

RenderTargetCacheStatus RenderTargetCache::release(uint32_t id, uint32_t &gl_error) {
    using Status = RenderTargetCacheStatus;
    gl_error = 0;
    if (!api_.get_error || !api_.delete_textures || !api_.delete_framebuffers ||
        !api_.delete_renderbuffers)
        return Status::missing_entrypoint;
    if ((gl_error = api_.get_error()) != 0)
        return Status::driver_error;
    for (auto it = targets_.begin(); it != targets_.end();) {
        const auto &record = it->second;
        if (record.color.view_id == id || record.color.resource_id == id ||
            record.depth.view_id == id || record.depth.resource_id == id)
            it = targets_.erase(it);
        else
            ++it;
    }
    const auto texture = textures_.find(id);
    if (texture != textures_.end()) {
        api_.delete_textures(1, &texture->second.object);
        textures_.erase(texture);
    }
    const auto depth = depths_.find(id);
    if (depth != depths_.end()) {
        if (depth->second.texture_backed)
            api_.delete_textures(1, &depth->second.object);
        else
            api_.delete_renderbuffers(1, &depth->second.object);
        depths_.erase(depth);
    }
    gl_error = api_.get_error();
    return gl_error ? Status::driver_error : Status::ok;
}

RenderTargetCacheStatus RenderTargetCache::shutdown(uint32_t &gl_error) {
    using Status = RenderTargetCacheStatus;
    gl_error = 0;
    if (!api_.get_error || !api_.delete_textures || !api_.delete_framebuffers ||
        !api_.delete_renderbuffers)
        return Status::missing_entrypoint;
    if ((gl_error = api_.get_error()) != 0)
        return Status::driver_error;
    targets_.clear();
    for (const auto &entry : textures_)
        api_.delete_textures(1, &entry.second.object);
    for (const auto &entry : depths_)
        if (entry.second.texture_backed)
            api_.delete_textures(1, &entry.second.object);
        else
            api_.delete_renderbuffers(1, &entry.second.object);
    textures_.clear();
    depths_.clear();
    gl_error = api_.get_error();
    return gl_error ? Status::driver_error : Status::ok;
}

void RenderTargetCache::abandon_context() noexcept {
    for (auto &entry : targets_)
        entry.second.target->abandon_context();
    targets_.clear();
    textures_.clear();
    depths_.clear();
}

} // namespace d3d9_gl
