#pragma once

#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
#include "d3d_bridge_native.h"
#else
#include "d3d_bridge.h"
#endif
#include "../platform/os.h"
#include "../runtime/win32.h"
#include "../graphics/d3d9-gl/frame_device.h"
#include "../graphics/d3d9-gl/gl_context.h"
#include "../graphics/d3d9-gl/live_raster.h"
#include "../graphics/d3d9-gl/live_sampler_bindings.h"
#include "../graphics/d3d9-gl/query_device.h"
#include "draw_cost_probe.h"
#include "../graphics/d3d9-gl/uniform_buffers.h"
#include "../graphics/d3d9-gl/programmable_session.h"
#include "../graphics/d3d9-gl/gl_program_binary_disk_cache.h"
#include "../graphics/d3d9-gl/gl_program_binary.h"
#include "../graphics/d3d9-gl/glsl_translator.h"
#include "../graphics/d3d9-gl/render_target_cache.h"
#include "../graphics/d3d9-gl/native_device.h"
#if defined(RECOMP_D3D9_DEKO3D)
#include "../graphics/d3d9-deko/render_pipe.h"
#endif
#include "../graphics/d3d9-gl/guest_buffer_shadow.h"
#include "../graphics/d3d9-gl/native_render_target.h"
#include "../graphics/d3d9-gl/color_target_format.h"
#include <fstream>

#if defined(_WIN32)
#include "../graphics/d3d9-gl/gl_shader_diagnostics.h"
#include "../graphics/d3d9-gl/shader_pair_tracker.h"
#include "../graphics/d3d9-gl/wgl_context.h"
#include <filesystem>
#endif

#include <array>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <chrono>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include <filesystem>

// Invalidates draw-time shadow validation when a resource becomes dirty or is
// recreated, including aliases of the same underlying resource.
inline std::atomic<std::uint64_t> d3d9_native_shadow_epoch{1};
inline std::atomic<std::uint64_t> d3d9_native_buffer_shadow_epoch{1};
inline std::atomic<std::uint64_t> d3d9_native_texture_shadow_epoch{1};

inline bool d3d9_gl_translate_native(bool pixel, const std::uint32_t *bytecode,
                                     std::size_t word_count,
                                     const d3d9_gl::shader_ir::GlslShaderVariant &variant,
                                     d3d9_gl::shader_ir::GlslShaderSource &output,
                                     std::string &error) {
    return d3d9_gl::shader_ir::translate_glsl_430(bytecode, word_count, pixel, variant, &output,
                                                  &error);
}

// The interface of a shader translated without a variant, kept per bytecode:
// every draw asks for the same few shaders.
inline const d3d9_gl::shader_ir::GlslShaderSource *
d3d9_gl_probe_native(bool pixel, const std::vector<std::uint32_t> &bytecode, std::string &error) {
    static thread_local std::array<
        std::map<std::vector<std::uint32_t>, d3d9_gl::shader_ir::GlslShaderSource>, 2>
        probes;
    auto &known = probes[pixel];
    if (const auto it = known.find(bytecode); it != known.end())
        return &it->second;
    d3d9_gl::shader_ir::GlslShaderSource translated;
    if (!d3d9_gl_translate_native(pixel, bytecode.data(), bytecode.size(), {}, translated, error))
        return nullptr;
    return &known.emplace(bytecode, std::move(translated)).first->second;
}

#include "../graphics/d3d9-gl/texture_snapshot_cache.h"

#if !defined(RECOMP_D3D9_GL_NATIVE_ONLY)
struct D3dTextureSync {
    bool valid = false;
    uint32_t texture_id = 0;
    uint32_t format = 0;
    std::vector<uint64_t> generations;

    bool matches(uint32_t id, uint32_t fmt,
                 const std::vector<recomp::d3d::TextureLevel> &levels) const {
        if (!valid || texture_id != id || format != fmt || generations.size() != levels.size())
            return false;
        for (size_t index = 0; index < levels.size(); ++index)
            if (levels[index].force_upload || generations[index] != levels[index].generation)
                return false;
        return true;
    }

    void record(uint32_t id, uint32_t fmt, const std::vector<recomp::d3d::TextureLevel> &levels) {
        valid = true;
        texture_id = id;
        format = fmt;
        generations.clear();
        for (const auto &level : levels) {
            valid &= !level.force_upload;
            generations.push_back(level.generation);
        }
    }
};

struct D3dHostDevice {
    rust::Box<recomp::d3d::Device> value;
    std::array<D3dTextureSync, 8> texture_sync;

    void forget_textures() {
        texture_sync = {};
    }

    D3dHostDevice() : value(recomp::d3d::new_device()) {}
};
#else
struct D3dHostDevice {};
#endif

struct D3d9HostResource;

// Device binding references: 0..15 textures, 16..31 streams, 32 indices,
// 33..35 shaders/declaration, 36..40 targets, 41..44 vertex textures.
constexpr size_t kD3d9VertexTextureBindingSlot = 41;
constexpr size_t kD3d9BindingSlots = 45;

struct D3d9HostDevice {
    rust::Box<recomp::d3d::D3d9Device> value;
    d3d9_gl::NativeD3d9Device native_device;
    d3d9_gl::NativeGuestBufferBudget native_buffer_budget;
    bool native_uniform_state_valid = true;
    bool native_shader_state_valid = true;
    bool native_geometry_state_valid = true;
    bool native_sync_pending = false;
    // Whether native_device repeats the state in `value`. Without it only the
    // render targets and the resources there are kept up.
    bool native_mirror = true;
    bool native_target_state_valid = true;
    bool native_present_available = true;
    bool gl_renderer = false;
#if defined(RECOMP_D3D9_DEKO3D)
    std::unique_ptr<d3d9_deko::RenderPipe> deko_renderer;
    std::array<uint32_t, d3d9_gl::native_sampler_slot_count> synced_textures{};
    std::array<uint32_t, 16> synced_streams{};
    uint32_t synced_indices = 0;
    uint64_t synced_shadow_epoch = 0, synced_buffer_epoch = 0, synced_texture_epoch = 0;
    uint64_t synced_texture_binding_revision = 0, synced_stream_binding_revision = 0;
    bool synced_geometry = false, synced_index = false;
    bool deko_enabled() const {
        return bool(deko_renderer);
    }
    bool enable_deko_renderer(uint32_t width, uint32_t height, uint32_t color, uint32_t depth,
                              std::string &error) {
        native_device.state().set_target_size(width, height);
        native_device.state().set_depth_stencil(
            {depth ? d3d9_gl::native_implicit_depth_descriptor_id : 0u, 0, 0, 0, false});
        if (deko_renderer)
            return deko_renderer->restart(width, height, color, depth, error);
        deko_renderer =
            d3d9_deko::RenderPipe::create(native_device, width, height, color, depth, error);
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
        native_mirror = !deko_renderer || !deko_renderer->threaded();
#endif
        return bool(deko_renderer);
    }
    const d3d9_gl::NativeDeviceState &deko_state() const {
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
        if (!native_mirror)
            return recomp::d3d::d3d9_native_state(*value);
#endif
        return native_device.state();
    }
    bool deko_state_valid() const {
        return native_target_state_valid &&
               (!native_mirror || (native_uniform_state_valid && native_geometry_state_valid &&
                                   native_shader_state_valid));
    }
    static d3d9_deko::Rect deko_rect(const recomp::d3d::D3d9Rect &r) {
        return {r.left, r.top, r.right, r.bottom};
    }
    recomp::d3d::Status deko_get_render_target_data(const d3d9_gl::D3d9ColorView *source,
                                                    D3d9HostResource &destination, uint32_t face,
                                                    uint32_t level);
#else
    bool deko_enabled() const {
        return false;
    }
#endif
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
    uint64_t gl_present_trace_frame = 0;
    uint32_t gl_present_trace_captures = 0;
    uint32_t gl_mutation_samples = 0;
    uint32_t gl_draw_trace_samples = 0;
    bool gl_mutation_have_previous = false;
    uint64_t gl_mutation_previous_hash = 0;
    struct GlTargetBinding {
        uint32_t view_id = 0;
        uint32_t resource_id = 0;
        uint32_t face = 0;
        uint32_t level = 0;
        bool volume = false;
    };
    std::unique_ptr<d3d9_gl::GlContext> gl_context;
    std::unique_ptr<d3d9_gl::FrameDevice> gl_frame_device;
    std::unique_ptr<d3d9_gl::ProgrammableSession> gl_session;
    std::unique_ptr<d3d9_gl::TextureSnapshotCache> gl_texture_cache;
    std::unique_ptr<d3d9_gl::LiveSamplerBindings> gl_sampler_bindings;
    std::unique_ptr<d3d9_gl::GlQueryDevice> gl_query_device;
    std::unique_ptr<d3d9_gl::RenderTargetCache> gl_render_target_cache;
    std::unique_ptr<d3d9_gl::ProgramBinaryDiskCache> gl_program_binary_cache;
    d3d9_gl::ProgramBinaryApi gl_program_binary_api{};
    std::string gl_driver_vendor, gl_driver_renderer, gl_driver_version;
    std::array<GlTargetBinding, 8> gl_color_target_bindings{};
    GlTargetBinding gl_depth_target_binding;
    d3d9_gl::RasterApi gl_raster_api{};
    d3d9_gl::SamplerCaps gl_sampler_caps{};
    mutable std::mutex gl_device_mutex;
    std::vector<uint32_t> gl_pending_texture_release;
    bool gl_texture_flush_pending = false;
    std::vector<uint32_t> gl_pending_buffer_release;
    bool gl_buffer_flush_pending = false;
#endif
#if defined(_WIN32)
    std::unique_ptr<d3d9_gl::ShaderDiagnostics> gl_shader_diagnostics;
    std::mutex gl_shader_diagnostics_mutex;
    d3d9_gl::ShaderPairTracker<> gl_shader_pairs;
#endif

    D3d9HostDevice() : value(recomp::d3d::new_d3d9_device()) {}

    ~D3d9HostDevice() {
        shutdown_gl_renderer();
    }

    bool gl_renderer_enabled() const {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        std::lock_guard<std::mutex> lock(gl_device_mutex);
#endif
        return gl_renderer || deko_enabled();
    }

    bool enable_gl_renderer(uint32_t width, uint32_t height, uint32_t color_format,
                            uint32_t depth_format, std::string &error) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (gl_renderer || gl_context || gl_frame_device || gl_session || gl_texture_cache ||
            gl_sampler_bindings || gl_render_target_cache) {
            error = "D3D9 GL renderer was already initialized";
            return false;
        }
        native_device.state().set_target_size(width, height);
        try {
            gl_context = d3d9_gl::create_platform_gl_context();
            if (!gl_context) {
                error = "D3D9 GL context provider is unavailable on this platform";
                return false;
            }
            if (!gl_context->initialize(width, height, error) || !gl_context->make_current(error)) {
                gl_context.reset();
                return false;
            }
            gl_frame_device = std::make_unique<d3d9_gl::FrameDevice>(
                [](void *context, const char *name) -> void * {
                    return static_cast<d3d9_gl::GlContext *>(context)->proc_address(name);
                },
                [](void *context) { return static_cast<d3d9_gl::GlContext *>(context)->current(); },
                gl_context.get());
        } catch (const std::bad_alloc &) {
            error = "D3D9 GL renderer allocation failed";
            shutdown_gl_renderer();
            return false;
        }
        const auto result = gl_frame_device->initialize(width, height, color_format, depth_format);
        if (result.status != d3d9_gl::FrameDeviceStatus::ok) {
            error = std::string("D3D9 GL backbuffer initialization failed (status=") +
                    std::to_string(unsigned(result.status)) +
                    ", GL error=" + std::to_string(result.gl_error) + ")";
            shutdown_gl_renderer();
            return false;
        }
        if (!gl_context->make_current(error)) {
            error =
                "D3D9 GL context could not be made current for session initialization: " + error;
            shutdown_gl_renderer();
            return false;
        }
        const auto resolve = [](void *context, const char *name) -> void * {
            return static_cast<d3d9_gl::GlContext *>(context)->proc_address(name);
        };
        d3d9_gl::TextureSnapshotApi texture_api{};
        if (!d3d9_gl::load_texture_snapshot_api(resolve, gl_context.get(), texture_api, error) ||
            !d3d9_gl::load_raster_api(resolve, gl_context.get(), gl_raster_api, error)) {
            error = "D3D9 GL state API loading failed: " + error;
            shutdown_gl_renderer();
            return false;
        }
        d3d9_gl::LiveSamplerApi sampler_api{};
        if (!d3d9_gl::load_live_sampler_api(resolve, gl_context.get(), sampler_api, error)) {
            error = "D3D9 GL sampler API loading failed: " + error;
            shutdown_gl_renderer();
            return false;
        }
        d3d9_gl::QueryApi query_api{};
        if (!d3d9_gl::load_query_api(resolve, gl_context.get(), query_api, error)) {
            error = "D3D9 GL query API loading failed: " + error;
            shutdown_gl_renderer();
            return false;
        }
        d3d9_gl::SamplerCapabilityApi sampler_capability_api{
            reinterpret_cast<decltype(d3d9_gl::SamplerCapabilityApi::get_string_i)>(
                resolve(gl_context.get(), "glGetStringi")),
            reinterpret_cast<decltype(d3d9_gl::SamplerCapabilityApi::get_integer_v)>(
                resolve(gl_context.get(), "glGetIntegerv")),
            reinterpret_cast<decltype(d3d9_gl::SamplerCapabilityApi::get_float_v)>(
                resolve(gl_context.get(), "glGetFloatv")),
        };
        if (!d3d9_gl::query_sampler_caps(sampler_capability_api, gl_sampler_caps, error)) {
            error = "D3D9 GL sampler capability query failed: " + error;
            shutdown_gl_renderer();
            return false;
        }
        LOGW("d3d9: GL sampler capabilities anisotropy=%u max=%.2f lod_bias=%.2f",
             unsigned(gl_sampler_caps.anisotropy), gl_sampler_caps.max_anisotropy,
             gl_sampler_caps.max_lod_bias);
        try {
            gl_pending_texture_release.reserve(512);
            gl_pending_buffer_release.reserve(512);
            gl_texture_cache = std::make_unique<d3d9_gl::TextureSnapshotCache>(
                texture_api,
                [](void *context) { return static_cast<d3d9_gl::GlContext *>(context)->current(); },
                gl_context.get(), false, 512, size_t(256) * 1024u * 1024u,
                d3d9_gl::TextureEvictionPolicy::lru);
            gl_sampler_bindings = std::make_unique<d3d9_gl::LiveSamplerBindings>(
                sampler_api,
                [](void *context) { return static_cast<d3d9_gl::GlContext *>(context)->current(); },
                gl_context.get());
            gl_query_device = std::make_unique<d3d9_gl::GlQueryDevice>(
                query_api,
                [](void *context) { return static_cast<d3d9_gl::GlContext *>(context)->current(); },
                gl_context.get());
        } catch (const std::bad_alloc &) {
            error = "D3D9 GL texture/sampler/query allocation failed";
            shutdown_gl_renderer();
            return false;
        }
        const auto sampler_result = gl_sampler_bindings->initialize();
        if (sampler_result.status != d3d9_gl::LiveSamplerStatus::ok) {
            error = "D3D9 GL sampler initialization failed (status=" +
                    std::to_string(unsigned(sampler_result.status)) +
                    ", GL error=" + std::to_string(sampler_result.gl_error) + ")";
            shutdown_gl_renderer();
            return false;
        }
        const auto query_result = gl_query_device->initialize();
        if (query_result.status != d3d9_gl::QueryDeviceStatus::ok) {
            error = "D3D9 GL query initialization failed (status=" +
                    std::to_string(unsigned(query_result.status)) +
                    ", GL error=" + std::to_string(query_result.gl_error) + ")";
            shutdown_gl_renderer();
            return false;
        }
        d3d9_gl::SessionApi session_api{};
        if (!d3d9_gl::load_session_api(
                [](void *context, const char *name) -> void * {
                    return static_cast<d3d9_gl::GlContext *>(context)->proc_address(name);
                },
                gl_context.get(), session_api, error)) {
            error = "D3D9 GL session API loading failed: " + error;
            shutdown_gl_renderer();
            return false;
        }
        try {
            gl_render_target_cache =
                std::make_unique<d3d9_gl::RenderTargetCache>(session_api.targets);
        } catch (const std::bad_alloc &) {
            error = "D3D9 GL render-target cache allocation failed";
            shutdown_gl_renderer();
            return false;
        }
        try {
            gl_session = std::make_unique<d3d9_gl::ProgrammableSession>(
                session_api,
                [](void *context) { return static_cast<d3d9_gl::GlContext *>(context)->current(); },
                gl_context.get(), gl_frame_device->render_target());
        } catch (const std::bad_alloc &) {
            error = "D3D9 GL session allocation failed";
            shutdown_gl_renderer();
            return false;
        }
        const auto binary_resolver = [](void *context, const char *name) -> void * {
            return static_cast<d3d9_gl::GlContext *>(context)->proc_address(name);
        };
        std::string binary_api_error;
        if (d3d9_gl::load_program_binary_api(binary_resolver, gl_context.get(),
                                             gl_program_binary_api, binary_api_error) &&
            d3d9_gl::program_binary_supported(gl_program_binary_api)) {
#if defined(_WIN32)
            using GlGetString = const unsigned char *(__stdcall *)(uint32_t);
#else
            using GlGetString = const unsigned char *(*)(uint32_t);
#endif
            const auto get_string =
                reinterpret_cast<GlGetString>(gl_context->proc_address("glGetString"));
            const auto driver_string = [&](uint32_t name) {
                const auto *value = get_string ? get_string(name) : nullptr;
                return value ? std::string(reinterpret_cast<const char *>(value)) : std::string{};
            };
            gl_driver_vendor = driver_string(0x1f00u);
            gl_driver_renderer = driver_string(0x1f01u);
            gl_driver_version = driver_string(0x1f02u);
            const char *configured_dir = os_getenv("RECOMP_D3D9_GL_PROGRAM_CACHE_DIR");
            const char *profile_dir = os_getenv("RECOMP_PROFILE_DIR");
            std::string cache_dir;
            if (configured_dir && *configured_dir) {
                cache_dir = configured_dir;
            } else if (profile_dir && *profile_dir) {
                cache_dir = (std::filesystem::path(profile_dir) / "d3d9-gl-programs").string();
            }
            if (!cache_dir.empty()) {
                std::error_code directory_error;
                std::filesystem::create_directories(cache_dir, directory_error);
                if (!directory_error) {
                    try {
                        gl_program_binary_cache = std::make_unique<d3d9_gl::ProgramBinaryDiskCache>(
                            d3d9_gl::ProgramBinaryDiskCacheConfig{cache_dir});
                        gl_session->configure_program_binary_disk_cache(
                            gl_program_binary_cache.get(), &gl_program_binary_api, gl_driver_vendor,
                            gl_driver_renderer, gl_driver_version);
                        LOGW("d3d9: GL program-binary cache at %s", cache_dir.c_str());
                    } catch (const std::bad_alloc &) {
                        LOGW("d3d9: GL program-binary cache allocation failed; using memory cache");
                    }
                } else {
                    LOGW("d3d9: GL program-binary cache directory could not be created: %s",
                         directory_error.message().c_str());
                }
            }
        } else {
            LOGW("d3d9: GL program binaries unavailable: %s", binary_api_error.c_str());
        }
#if defined(__SWITCH__)
        constexpr size_t arena_bytes = size_t{32} << 20;
#else
        constexpr size_t arena_bytes = size_t{256} << 20;
#endif
        const d3d9_gl::SessionConfig session_config{width,       height, color_format, depth_format,
                                                    arena_bytes, 16,     512,          256};
        const auto session_result = gl_session->initialize(session_config);
        if (!session_result) {
            error = "D3D9 GL programmable session initialization failed (status=" +
                    std::to_string(unsigned(session_result.status)) +
                    ", geometry=" + std::to_string(unsigned(session_result.geometry.status)) +
                    ", target=" + std::to_string(unsigned(session_result.target)) +
                    ", GL error=" + std::to_string(session_result.gl_error) + ")";
            if (!session_result.message.empty())
                error += ": " + session_result.message;
            shutdown_gl_renderer();
            return false;
        }
        std::string release_error;
        if (!gl_context->release_current(release_error)) {
            error = "D3D9 GL context release failed: " + release_error;
            shutdown_gl_renderer();
            return false;
        }
        native_present_available = false;
        gl_renderer = true;
        return true;
#else
        (void)width;
        (void)height;
        (void)color_format;
        (void)depth_format;
        error = "D3D9 GL renderer context is not connected on this platform";
        return false;
#endif
    }

    void shutdown_gl_renderer() {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        std::lock_guard<std::mutex> lock(gl_device_mutex);
        std::string error;
        const bool current = gl_context && gl_context->make_current(error);
        if (!current && gl_context)
            LOGW("d3d9: abandoning GL renderer objects after context-current failure: %s",
                 error.c_str());
        if (gl_query_device) {
            if (current) {
                const auto result = gl_query_device->shutdown();
                if (result.status != d3d9_gl::QueryDeviceStatus::ok)
                    LOGW("d3d9: GL query shutdown failed (status=%u, GL error=0x%x)",
                         unsigned(result.status), result.gl_error);
            } else {
                gl_query_device->abandon_context();
            }
            gl_query_device.reset();
        }
        if (gl_sampler_bindings) {
            if (current) {
                const auto result = gl_sampler_bindings->shutdown();
                if (result.status != d3d9_gl::LiveSamplerStatus::ok)
                    LOGW("d3d9: GL sampler shutdown failed (status=%u, GL error=0x%x)",
                         unsigned(result.status), result.gl_error);
            }
            if (!current)
                gl_sampler_bindings->abandon_context();
            gl_sampler_bindings.reset();
        }
        if (gl_texture_cache) {
            if (current) {
                const auto result = gl_texture_cache->shutdown();
                if (result.status != d3d9_gl::TextureSnapshotStatus::ok)
                    LOGW("d3d9: GL texture-cache shutdown failed (status=%u, GL error=0x%x)",
                         unsigned(result.status), result.gl_error);
            }
            if (!current)
                gl_texture_cache->abandon_context();
            gl_texture_cache.reset();
        }
        if (gl_session) {
            if (current) {
                const auto result = gl_session->shutdown();
                if (result.status != d3d9_gl::SessionStatus::ok)
                    LOGW("d3d9: GL programmable session shutdown failed (status=%u, GL error=0x%x)",
                         unsigned(result.status), result.gl_error);
            } else {
                gl_session->abandon_context();
            }
            gl_session.reset();
        }
        gl_program_binary_cache.reset();
        gl_program_binary_api = {};
        gl_driver_vendor.clear();
        gl_driver_renderer.clear();
        gl_driver_version.clear();
        if (gl_render_target_cache) {
            if (current) {
                uint32_t gl_error = 0;
                const auto result = gl_render_target_cache->shutdown(gl_error);
                if (result != d3d9_gl::RenderTargetCacheStatus::ok)
                    LOGW("d3d9: GL render-target cache shutdown failed (status=%u, GL error=0x%x)",
                         unsigned(result), gl_error);
            } else {
                gl_render_target_cache->abandon_context();
            }
            gl_render_target_cache.reset();
        }
        if (gl_frame_device) {
            if (current) {
                const auto result = gl_frame_device->shutdown();
                if (result.status != d3d9_gl::FrameDeviceStatus::ok)
                    LOGW("d3d9: GL renderer shutdown failed (status=%u, GL error=0x%x)",
                         unsigned(result.status), result.gl_error);
            } else {
                gl_frame_device->abandon_context();
            }
            gl_frame_device.reset();
        }
        gl_raster_api = {};
        gl_pending_texture_release.clear();
        gl_texture_flush_pending = false;
        gl_pending_buffer_release.clear();
        gl_buffer_flush_pending = false;
        gl_color_target_bindings = {};
        gl_depth_target_binding = {};
        if (current && !gl_context->release_current(error))
            LOGW("d3d9: GL renderer context release failed during shutdown: %s", error.c_str());
        gl_renderer = false;
        gl_context.reset();
#else
        gl_renderer = false;
#endif
    }

    recomp::d3d::Status gl_failure(recomp::d3d::StatusCode code, const std::string &message) const {
        return {code, rust::String(message.c_str())};
    }

    static recomp::d3d::StatusCode gl_query_status_code(d3d9_gl::QueryDeviceStatus status) {
        switch (status) {
        case d3d9_gl::QueryDeviceStatus::ok:
            return recomp::d3d::StatusCode::Ok;
        case d3d9_gl::QueryDeviceStatus::invalid_argument:
        case d3d9_gl::QueryDeviceStatus::invalid_handle:
        case d3d9_gl::QueryDeviceStatus::invalid_state:
            return recomp::d3d::StatusCode::InvalidArgument;
        case d3d9_gl::QueryDeviceStatus::unsupported_type:
            return recomp::d3d::StatusCode::Unsupported;
        case d3d9_gl::QueryDeviceStatus::out_of_memory:
            return recomp::d3d::StatusCode::OutOfMemory;
        case d3d9_gl::QueryDeviceStatus::missing_api:
        case d3d9_gl::QueryDeviceStatus::wrong_context:
        case d3d9_gl::QueryDeviceStatus::driver_error:
            return recomp::d3d::StatusCode::Backend;
        }
        return recomp::d3d::StatusCode::Backend;
    }

    recomp::d3d::Status gl_query_status(const char *operation,
                                        const d3d9_gl::QueryDeviceResult &result) const {
        std::string message = std::string("D3D9 GL ") + operation +
                              " failed (status=" + std::to_string(unsigned(result.status)) +
                              ", GL error=" + std::to_string(result.gl_error) + ")";
        return gl_failure(gl_query_status_code(result.status), message);
    }

    template <class Call>
    d3d9_gl::QueryDeviceResult gl_query_operation(const char *operation, Call call) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        std::lock_guard<std::mutex> lock(gl_device_mutex);
        if (!gl_renderer || !gl_query_device || !gl_context)
            return {d3d9_gl::QueryDeviceStatus::unsupported_type};
        std::string error;
        if (!gl_context->make_current(error)) {
            LOGW("d3d9: GL %s context acquisition failed: %s", operation, error.c_str());
            return {d3d9_gl::QueryDeviceStatus::wrong_context};
        }
        auto result = call(*gl_query_device);
        std::string release_error;
        if (!gl_context->release_current(release_error) &&
            result.status == d3d9_gl::QueryDeviceStatus::ok) {
            LOGW("d3d9: GL %s context release failed: %s", operation, release_error.c_str());
            result.status = d3d9_gl::QueryDeviceStatus::driver_error;
        }
        return result;
#else
        (void)operation;
        (void)call;
        return {d3d9_gl::QueryDeviceStatus::unsupported_type};
#endif
    }

    template <class Lookup>
    bool resolve_gl_color_view(Lookup lookup, const GlTargetBinding &binding,
                               d3d9_gl::D3d9ColorView &color, std::string &error) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        (void)lookup;
        if (!binding.view_id) {
            error = "D3D9 GL MRT slot has no bound color view";
            return false;
        }
        d3d9_gl::NativeTargetBinding native{
            binding.view_id, binding.resource_id ? binding.resource_id : binding.view_id,
            binding.face, binding.level, binding.volume};
        if (!d3d9_gl::native_color_target_view(native_device.resources(), native, color)) {
            error = "D3D9 GL native render-target descriptor is unavailable or unsupported";
            return false;
        }
        return true;
#else
        (void)lookup;
        (void)binding;
        (void)color;
        error = "D3D9 GL offscreen targets are unavailable on this platform";
        return false;
#endif
    }

    template <class Lookup>
    d3d9_gl::RenderTarget *attach_gl_mrt_targets(Lookup lookup, d3d9_gl::RenderTarget *target,
                                                 uint32_t primary_id, std::string &error) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (!target)
            return nullptr;
        bool has_secondary_target = false;
        for (size_t index = 1; index < gl_color_target_bindings.size(); ++index)
            has_secondary_target |= gl_color_target_bindings[index].view_id != 0;
        if (has_secondary_target && !gl_render_target_cache) {
            error = "D3D9 GL render-target cache is not initialized for MRT";
            return nullptr;
        }
        std::set<uint32_t> attached_views;
        if (primary_id)
            attached_views.insert(primary_id);
        for (size_t index = 1; index < gl_color_target_bindings.size(); ++index) {
            const auto &binding = gl_color_target_bindings[index];
            if (!binding.view_id) {
                const auto detached =
                    target->attach_color(static_cast<uint32_t>(index), 0, target->width(),
                                         target->height(), target->color_format());
                if (detached != d3d9_gl::RenderTargetStatus::ok) {
                    error = "D3D9 GL could not clear stale MRT attachment " +
                            std::to_string(index) +
                            " (status=" + std::to_string(unsigned(detached)) + ")";
                    return nullptr;
                }
                continue;
            }
            if (binding.view_id == primary_id) {
                error = "the same surface cannot occupy multiple D3D9 GL render-target slots";
                return nullptr;
            }
            if (!attached_views.insert(binding.view_id).second) {
                error = "the same surface cannot occupy multiple D3D9 GL render-target slots";
                return nullptr;
            }
            d3d9_gl::D3d9ColorView color;
            if (!resolve_gl_color_view(lookup, binding, color, error))
                return nullptr;
            if (d3d9_gl::native_target_mip_extent(color.width, color.level) != target->width() ||
                d3d9_gl::native_target_mip_extent(color.height, color.level) != target->height()) {
                error = "D3D9 GL MRT attachment dimensions do not match target 0";
                return nullptr;
            }
            const auto resolved = gl_render_target_cache->resolve(color, {});
            const bool null_color = color.format == d3d9_gl::null_render_target_format;
            if (resolved.status != d3d9_gl::RenderTargetCacheStatus::ok ||
                (!resolved.texture && !null_color)) {
                error = "D3D9 GL MRT attachment resolution failed (status=" +
                        std::to_string(unsigned(resolved.status)) +
                        ", GL error=" + std::to_string(resolved.gl_error) + ")";
                return nullptr;
            }
            const auto attached =
                target->attach_color(static_cast<uint32_t>(index), resolved.texture, color.width,
                                     color.height, color.format);
            if (attached != d3d9_gl::RenderTargetStatus::ok) {
                error = "D3D9 GL could not attach MRT slot " + std::to_string(index) +
                        " (status=" + std::to_string(unsigned(attached)) + ")";
                return nullptr;
            }
        }
        return target;
#else
        (void)lookup;
        (void)target;
        (void)primary_id;
        error = "D3D9 GL offscreen targets are unavailable on this platform";
        return nullptr;
#endif
    }

    template <class Lookup>
    d3d9_gl::RenderTarget *resolve_gl_render_target(Lookup lookup, uint32_t id,
                                                    std::string &error) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (!id) {
            if (!gl_frame_device || !gl_frame_device->render_target()) {
                error = "D3D9 GL implicit back buffer is unavailable";
                return nullptr;
            }
            return attach_gl_mrt_targets(lookup, gl_frame_device->render_target(), 0, error);
        }
        if (!gl_render_target_cache) {
            error = "D3D9 GL render-target cache is not initialized";
            return nullptr;
        }
        if (gl_color_target_bindings[0].view_id != id) {
            error = "D3D9 GL render-target view does not match the live D3D9 binding";
            return nullptr;
        }
        d3d9_gl::D3d9ColorView color;
        if (!resolve_gl_color_view(lookup, gl_color_target_bindings[0], color, error))
            return nullptr;
        const auto depth = native_device.state().get_depth_stencil();
        d3d9_gl::D3d9DepthView depth_view;
        if (depth.view) {
            if (depth.view == d3d9_gl::native_implicit_depth_descriptor_id) {
                if (!gl_frame_device || !gl_frame_device->render_target() ||
                    !d3d9_gl::native_implicit_depth_target_view(
                        native_device.resources(),
                        gl_frame_device->render_target()->depth_renderbuffer(), depth_view)) {
                    error = "D3D9 GL implicit depth-stencil surface or renderbuffer is unavailable";
                    return nullptr;
                }
            } else {
                if (gl_depth_target_binding.view_id != depth.view) {
                    error = "D3D9 GL depth-stencil view does not match the live binding";
                    return nullptr;
                }
                if (!d3d9_gl::native_depth_target_view(native_device.resources(), depth,
                                                       depth_view)) {
                    error = "D3D9 GL native depth-stencil descriptor is unavailable or unsupported";
                    return nullptr;
                }
            }
        }
        const auto result = gl_render_target_cache->resolve(color, depth_view);
        if (result.status != d3d9_gl::RenderTargetCacheStatus::ok || !result.target) {
            error = "D3D9 GL render-target resolution failed (status=" +
                    std::to_string(unsigned(result.status)) +
                    ", GL error=" + std::to_string(result.gl_error) +
                    ", color view=" + std::to_string(color.view_id) +
                    ", resource=" + std::to_string(color.resource_id) +
                    ", type=" + std::to_string(color.resource_type) +
                    ", format=" + std::to_string(color.format) +
                    ", size=" + std::to_string(color.width) + "x" + std::to_string(color.height) +
                    ", levels=" + std::to_string(color.levels) +
                    ", usage=" + std::to_string(color.usage) +
                    ", face=" + std::to_string(color.face) +
                    ", level=" + std::to_string(color.level) +
                    ", volume=" + std::to_string(color.volume) +
                    ", msaa=" + std::to_string(color.multisample) +
                    ", depth view=" + std::to_string(depth_view.view_id) +
                    ", depth format=" + std::to_string(depth_view.format) +
                    ", depth size=" + std::to_string(depth_view.width) + "x" +
                    std::to_string(depth_view.height) + ")";
            return nullptr;
        }
        return attach_gl_mrt_targets(lookup, result.target, id, error);
#else
        (void)lookup;
        (void)id;
        error = "D3D9 GL offscreen targets are unavailable on this platform";
        return nullptr;
#endif
    }

    template <class Lookup>
    recomp::d3d::Status gl_clear(Lookup lookup, uint32_t flags, uint32_t color, float z,
                                 uint32_t stencil, rust::Slice<const recomp::d3d::D3d9Rect> rects) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        std::lock_guard<std::mutex> lock(gl_device_mutex);
        if (!gl_renderer || !gl_context || !gl_frame_device)
            return gl_failure(recomp::d3d::StatusCode::Unsupported,
                              "D3D9 GL Clear requested without an initialized GL device");
        if (!native_uniform_state_valid)
            return gl_failure(recomp::d3d::StatusCode::Backend,
                              "D3D9 GL Clear native device state is out of sync");
        if (!native_target_state_valid)
            return gl_failure(recomp::d3d::StatusCode::Backend,
                              "D3D9 GL Clear native target state is out of sync");
        d3d9_gl::NativeTargetBinding active_target;
        if (!native_device.state().get_render_target(0, active_target))
            return gl_failure(recomp::d3d::StatusCode::Backend,
                              "D3D9 GL Clear could not read the render target");
        const auto viewport_state = native_device.draw_view().viewport();
        if (viewport_state.status.code != d3d9_gl::NativeStatusCode::Ok)
            return gl_failure(recomp::d3d::StatusCode::Backend,
                              "D3D9 GL Clear could not read the live viewport");
        if (viewport_state.viewport.x < 0 || viewport_state.viewport.y < 0)
            return gl_failure(recomp::d3d::StatusCode::InvalidArgument,
                              "D3D9 GL Clear viewport has a negative origin");
        std::vector<d3d9_gl::ClearRect> clear_rects;
        try {
            clear_rects.reserve(rects.size());
            for (const auto &rect : rects)
                clear_rects.push_back({rect.left, rect.top, rect.right, rect.bottom});
        } catch (const std::bad_alloc &) {
            return gl_failure(recomp::d3d::StatusCode::OutOfMemory,
                              "D3D9 GL Clear rectangle allocation failed");
        }
        std::string error;
        if (!gl_context->make_current(error))
            return gl_failure(recomp::d3d::StatusCode::Backend,
                              "D3D9 GL Clear could not make its context current: " + error);
        const auto released_targets = drain_gl_texture_releases();
        if (released_targets.status != d3d9_gl::TextureSnapshotStatus::ok) {
            gl_context->release_current(error);
            return gl_failure(recomp::d3d::StatusCode::Backend,
                              "D3D9 GL Clear could not release retired targets or textures");
        }
        d3d9_gl::RenderTarget *target = resolve_gl_render_target(lookup, active_target.view, error);
        if (!target) {
            gl_context->release_current(error);
            return gl_failure(recomp::d3d::StatusCode::Unsupported, error);
        }
        const d3d9_gl::ClearViewport vp{static_cast<uint32_t>(viewport_state.viewport.x),
                                        static_cast<uint32_t>(viewport_state.viewport.y),
                                        viewport_state.viewport.width,
                                        viewport_state.viewport.height};
        const auto result = target->clear_d3d9(flags, color, z, stencil, vp,
                                               clear_rects.empty() ? nullptr : clear_rects.data(),
                                               clear_rects.size());
        if (result == d3d9_gl::RenderTargetStatus::ok && active_target.view == 0)
            trace_gl_backbuffer_mutation("clear", active_target.view, flags, color);
        const bool released = gl_context->release_current(error);
        if (result != d3d9_gl::RenderTargetStatus::ok || !released) {
            std::string message =
                "D3D9 GL Clear failed (status=" + std::to_string(unsigned(result)) + ")";
            if (!released)
                message += ": context release failed: " + error;
            return gl_failure(recomp::d3d::StatusCode::Backend, message);
        }
        return gl_failure(recomp::d3d::StatusCode::Ok, {});
#else
        (void)flags;
        (void)color;
        (void)z;
        (void)stencil;
        (void)rects;
        return gl_failure(recomp::d3d::StatusCode::Unsupported,
                          "D3D9 GL Clear is unavailable on this platform");
#endif
    }

    recomp::d3d::D3d9FrameResult gl_present(rust::Slice<const recomp::d3d::D3d9Rect> src_rect,
                                            rust::Slice<const recomp::d3d::D3d9Rect> dst_rect,
                                            bool &direct_presented) {
        direct_presented = false;
        recomp::d3d::D3d9FrameResult frame{};
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        std::lock_guard<std::mutex> lock(gl_device_mutex);
        if (!gl_renderer || !gl_context || !gl_frame_device) {
            frame.status = gl_failure(recomp::d3d::StatusCode::Unsupported,
                                      "D3D9 GL Present requested without an initialized GL device");
            return frame;
        }
        if (!src_rect.empty() || !dst_rect.empty()) {
            frame.status =
                gl_failure(recomp::d3d::StatusCode::Unsupported,
                           "D3D9 GL Present source/destination rectangles are not yet supported");
            return frame;
        }
        std::string error;
        if (!gl_context->make_current(error)) {
            frame.status =
                gl_failure(recomp::d3d::StatusCode::Backend,
                           "D3D9 GL Present could not make its context current: " + error);
            return frame;
        }
        std::vector<uint8_t> pixels;
        const uint64_t present_frame = gl_present_trace_frame;
        if (gl_context->direct_present()) {
            if (gl_present_trace_due(present_frame)) {
                const auto trace_readback = gl_frame_device->readback(pixels);
                if (trace_readback.status == d3d9_gl::FrameDeviceStatus::ok) {
                    trace_gl_present_readback(present_frame, pixels);
                } else {
                    ++gl_present_trace_captures;
                    LOGW("[d3d9-gl-present-readback] frame=%llu status=%u gl_error=0x%x",
                         static_cast<unsigned long long>(present_frame),
                         unsigned(trace_readback.status), trace_readback.gl_error);
                }
            }
            int dst_w = int(gl_frame_device->width());
            int dst_h = int(gl_frame_device->height());
            std::string size_error;
            if (!gl_context->drawable_size(dst_w, dst_h, size_error) || dst_w <= 0 || dst_h <= 0) {
                gl_context->release_current(error);
                frame.status = gl_failure(recomp::d3d::StatusCode::Backend,
                                          "D3D9 GL drawable size unavailable: " + size_error);
                return frame;
            }
            const auto selected = gl_session
                                      ? gl_session->select_target(nullptr)
                                      : d3d9_gl::session_result(d3d9_gl::SessionStatus::not_ready);
            const auto blit = gl_session && selected
                                  ? gl_session->present_blit(uint32_t(dst_w), uint32_t(dst_h))
                                  : selected;
            const auto swap = [&] {
                SchedRenderWait wait;
                return gl_context->swap_buffers(error);
            };
            if (!gl_session || !blit || !swap()) {
                std::string release_error;
                gl_context->release_current(release_error);
                const std::string detail =
                    !gl_session
                        ? std::string("missing GL session")
                        : (!blit ? ("status=" + std::to_string(unsigned(blit.status))) : error);
                frame.status = gl_failure(recomp::d3d::StatusCode::Backend,
                                          "D3D9 GL direct present failed: " + detail);
                return frame;
            }
            if (!gl_context->release_current(error)) {
                frame.status = gl_failure(recomp::d3d::StatusCode::Backend,
                                          "D3D9 GL Present context release failed: " + error);
                return frame;
            }
            frame.width = gl_frame_device->width();
            frame.height = gl_frame_device->height();
            frame.status = gl_failure(recomp::d3d::StatusCode::Ok, {});
            recomp::d3d::d3d9_note_gl_present(*value);
            ++gl_present_trace_frame;
            if (gl_present_trace_frame == 1)
                LOGW("d3d9: first direct GL Present succeeded (%ux%u -> %dx%d)", frame.width,
                     frame.height, dst_w, dst_h);
            direct_presented = true;
            return frame;
        }
        const auto result = gl_frame_device->readback(pixels);
        if (result.status == d3d9_gl::FrameDeviceStatus::ok)
            trace_gl_present_readback(present_frame, pixels);
        const bool released = gl_context->release_current(error);
        if (result.status != d3d9_gl::FrameDeviceStatus::ok || !released) {
            std::string message = "D3D9 GL Present readback failed (status=" +
                                  std::to_string(unsigned(result.status)) +
                                  ", GL error=" + std::to_string(result.gl_error) + ")";
            if (!released)
                message += ": context release failed: " + error;
            frame.status = gl_failure(recomp::d3d::StatusCode::Backend, message);
            return frame;
        }
        try {
            frame.bytes.reserve(pixels.size());
            for (uint8_t pixel : pixels)
                frame.bytes.push_back(pixel);
        } catch (const std::bad_alloc &) {
            frame.status = gl_failure(recomp::d3d::StatusCode::OutOfMemory,
                                      "D3D9 GL Present frame allocation failed");
            return frame;
        }
        frame.width = gl_frame_device->width();
        frame.height = gl_frame_device->height();
        frame.status = gl_failure(recomp::d3d::StatusCode::Ok, {});
        recomp::d3d::d3d9_note_gl_present(*value);
        ++gl_present_trace_frame;
#else
        (void)src_rect;
        (void)dst_rect;
        frame.status = gl_failure(recomp::d3d::StatusCode::Unsupported,
                                  "D3D9 GL Present is unavailable on this platform");
#endif
        return frame;
    }

    recomp::d3d::Status gl_color_fill(const d3d9_gl::D3d9ColorView &view, bool backbuffer,
                                      const recomp::d3d::D3d9Rect *rect, uint32_t color) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        using Code = recomp::d3d::StatusCode;
        std::lock_guard<std::mutex> lock(gl_device_mutex);
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            std::string error;
            d3d9_deko::Rect r{};
            if (rect)
                r = deko_rect(*rect);
            bool ok = deko_renderer->color_fill(backbuffer ? nullptr : &view, rect ? &r : nullptr,
                                                color, error);
            return gl_failure(ok ? Code::Ok : Code::Backend, error);
        }
#endif
        if (!gl_renderer || !gl_context || !gl_frame_device || !gl_session ||
            !gl_render_target_cache)
            return gl_failure(Code::Unsupported, "D3D9 GL ColorFill device unavailable");
        if (rect && (rect->right < rect->left || rect->bottom < rect->top))
            return gl_failure(Code::InvalidArgument, "D3D9 GL ColorFill inverted rectangle");
        std::string error;
        if (!gl_context->make_current(error))
            return gl_failure(Code::Backend, "D3D9 GL ColorFill context: " + error);
        const auto finish = [&](Code code, const std::string &message) {
            const auto selected = gl_session->select_target(nullptr);
            std::string final_message = message;
            if (!selected) {
                final_message += "; frame target restoration failed";
                code = Code::Backend;
            }
            std::string release_error;
            if (!gl_context->release_current(release_error)) {
                final_message += "; context release failed: " + release_error;
                code = Code::Backend;
            }
            return gl_failure(code, final_message);
        };
        try {
            // Resolve the destination surface independently of the current
            // render/depth binding. Retired IDs must not alias new resources.
            const auto released = drain_gl_texture_releases();
            if (released.status != d3d9_gl::TextureSnapshotStatus::ok)
                return finish(Code::Backend, "D3D9 GL ColorFill resource release failed");
            d3d9_gl::RenderTarget *target = gl_frame_device->render_target();
            if (!backbuffer) {
                const auto resolved = gl_render_target_cache->resolve(view, {});
                if (resolved.status != d3d9_gl::RenderTargetCacheStatus::ok || !resolved.target)
                    return finish(resolved.gl_error ? Code::Backend : Code::Unsupported,
                                  "D3D9 GL ColorFill target resolution failed (status=" +
                                      std::to_string(unsigned(resolved.status)) +
                                      ", GL error=" + std::to_string(resolved.gl_error) + ")");
                target = resolved.target;
            }
            if (!target)
                return finish(Code::Backend, "D3D9 GL ColorFill target missing");
            d3d9_gl::ClearRect bounds{};
            if (rect)
                bounds = {rect->left, rect->top, rect->right, rect->bottom};
            const auto result = target->color_fill(color, rect ? &bounds : nullptr);
            if (result != d3d9_gl::RenderTargetStatus::ok)
                return finish(
                    result == d3d9_gl::RenderTargetStatus::invalid_request ? Code::InvalidArgument
                                                                           : Code::Backend,
                    "D3D9 GL ColorFill failed (status=" + std::to_string(unsigned(result)) + ")");
            if (backbuffer)
                trace_gl_backbuffer_mutation("color_fill", 0, color, rect ? 1u : 0u);
            return finish(Code::Ok, {});
        } catch (const std::bad_alloc &) {
            return finish(Code::OutOfMemory, "D3D9 GL ColorFill allocation failed");
        } catch (const std::exception &exception) {
            return finish(Code::Backend,
                          std::string("D3D9 GL ColorFill exception: ") + exception.what());
        }
#else
        (void)view;
        (void)backbuffer;
        (void)rect;
        (void)color;
        return gl_failure(recomp::d3d::StatusCode::Unsupported,
                          "D3D9 GL ColorFill unavailable on this platform");
#endif
    }

    recomp::d3d::Status
    gl_stretch_rect(const d3d9_gl::D3d9ColorView &source_view, bool source_backbuffer,
                    const d3d9_gl::D3d9ColorView &destination_view, bool destination_backbuffer,
                    const recomp::d3d::D3d9Rect *source_rect,
                    const recomp::d3d::D3d9Rect *destination_rect, uint32_t filter) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        using Code = recomp::d3d::StatusCode;
        std::lock_guard<std::mutex> lock(gl_device_mutex);
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            std::string error;
            d3d9_deko::Rect sr{}, dr{};
            if (source_rect)
                sr = deko_rect(*source_rect);
            if (destination_rect)
                dr = deko_rect(*destination_rect);
            bool ok = deko_renderer->stretch_rect(
                source_backbuffer ? nullptr : &source_view, source_rect ? &sr : nullptr,
                destination_backbuffer ? nullptr : &destination_view,
                destination_rect ? &dr : nullptr, filter, error);
            return gl_failure(ok ? Code::Ok : Code::Backend, error);
        }
#endif
        if (!gl_renderer || !gl_context || !gl_frame_device || !gl_session ||
            !gl_render_target_cache)
            return gl_failure(Code::Unsupported,
                              "D3D9 GL StretchRect requested without a complete GL device");
        if (filter > 2)
            return gl_failure(Code::Unsupported, "D3D9 GL StretchRect filter is unsupported: " +
                                                     std::to_string(filter));
        std::string error;
        if (!gl_context->make_current(error))
            return gl_failure(Code::Backend,
                              "D3D9 GL StretchRect could not make its context current: " + error);
        const auto finish = [&](Code code, const std::string &message) {
            const auto selected = gl_session->select_target(nullptr);
            std::string final_message = message;
            if (!selected) {
                final_message += "; could not restore the frame target (session=" +
                                 std::to_string(unsigned(selected.status)) + ")";
                code = Code::Backend;
            }
            std::string release_error;
            if (!gl_context->release_current(release_error)) {
                final_message += "; context release failed: " + release_error;
                code = Code::Backend;
            }
            return gl_failure(code, final_message);
        };

        try {
            const auto resolve = [&](bool backbuffer, const d3d9_gl::D3d9ColorView &view,
                                     const char *role) -> d3d9_gl::RenderTarget * {
                if (backbuffer)
                    return gl_frame_device->render_target();
                const auto resolved = gl_render_target_cache->resolve(view, {});
                if (resolved.status != d3d9_gl::RenderTargetCacheStatus::ok || !resolved.target) {
                    error = std::string("D3D9 GL StretchRect ") + role +
                            " target resolution failed (status=" +
                            std::to_string(unsigned(resolved.status)) +
                            ", GL error=" + std::to_string(resolved.gl_error) + ")";
                    return nullptr;
                }
                return resolved.target;
            };
            auto *source = resolve(source_backbuffer, source_view, "source");
            auto *destination = resolve(destination_backbuffer, destination_view, "destination");
            if (!source || !destination)
                return finish(Code::Unsupported, error);

            d3d9_gl::ClearRect source_bounds{};
            d3d9_gl::ClearRect destination_bounds{};
            const d3d9_gl::ClearRect *source_bounds_ptr = nullptr;
            const d3d9_gl::ClearRect *destination_bounds_ptr = nullptr;
            if (source_rect) {
                source_bounds = {source_rect->left, source_rect->top, source_rect->right,
                                 source_rect->bottom};
                source_bounds_ptr = &source_bounds;
            }
            if (destination_rect) {
                destination_bounds = {destination_rect->left, destination_rect->top,
                                      destination_rect->right, destination_rect->bottom};
                destination_bounds_ptr = &destination_bounds;
            }
            const auto result = source->blit_to(*destination, source_bounds_ptr,
                                                destination_bounds_ptr, filter == 2);
            if (result != d3d9_gl::RenderTargetStatus::ok) {
                const Code code = result == d3d9_gl::RenderTargetStatus::invalid_request
                                      ? Code::InvalidArgument
                                  : result == d3d9_gl::RenderTargetStatus::unsupported_color_format
                                      ? Code::Unsupported
                                      : Code::Backend;
                return finish(code, "D3D9 GL StretchRect blit failed (status=" +
                                        std::to_string(unsigned(result)) + ")");
            }
            if (destination_backbuffer)
                trace_gl_backbuffer_mutation("stretch_rect", 0, filter,
                                             source_backbuffer ? 1u : 0u);
            return finish(Code::Ok, {});
        } catch (const std::bad_alloc &) {
            return finish(Code::OutOfMemory, "D3D9 GL StretchRect allocation failed");
        } catch (const std::exception &exception) {
            return finish(Code::Backend,
                          std::string("D3D9 GL StretchRect exception: ") + exception.what());
        }
#else
        (void)source_view;
        (void)source_backbuffer;
        (void)destination_view;
        (void)destination_backbuffer;
        (void)source_rect;
        (void)destination_rect;
        (void)filter;
        return gl_failure(recomp::d3d::StatusCode::Unsupported,
                          "D3D9 GL StretchRect is unavailable on this platform");
#endif
    }

#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    // Reads the pixels the GPU holds; a null source is the back buffer.
    recomp::d3d::Status read_color_target(const d3d9_gl::D3d9ColorView *source,
                                          recomp::d3d::D3dxSurfaceData &pixels) {
        using Code = recomp::d3d::StatusCode;
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        std::lock_guard<std::mutex> lock(gl_device_mutex);
        std::string error;
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer)
            return gl_failure(deko_renderer->read_color(source, pixels.width, pixels.height,
                                                        pixels.format, pixels.argb, error)
                                  ? Code::Ok
                                  : Code::Backend,
                              error);
#endif
        if (!gl_context || !gl_frame_device || !gl_session || !gl_render_target_cache)
            return gl_failure(Code::Backend, "D3D9 GL readback device unavailable");
        if (!gl_context->make_current(error))
            return gl_failure(Code::Backend, "D3D9 GL readback context: " + error);
        d3d9_gl::RenderTarget *target = gl_frame_device->render_target();
        if (source) {
            const auto resolved = gl_render_target_cache->resolve(*source, {});
            target =
                resolved.status == d3d9_gl::RenderTargetCacheStatus::ok ? resolved.target : nullptr;
        }
        bool ok = false;
        if (target) {
            pixels.width = target->width();
            pixels.height = target->height();
            pixels.format = 32;
            ok = gl_frame_device
                     ->readback_framebuffer(target->framebuffer(), pixels.width, pixels.height,
                                            pixels.argb)
                     .status == d3d9_gl::FrameDeviceStatus::ok;
        }
        ok &= bool(gl_session->select_target(nullptr));
        ok &= gl_context->release_current(error);
        return gl_failure(ok ? Code::Ok : Code::Backend, ok ? "" : "D3D9 GL readback failed");
#else
        (void)source;
        (void)pixels;
        return gl_failure(Code::Backend, "D3D9 GL readback unavailable on this platform");
#endif
    }
#endif

#if defined(_WIN32)
    std::string validate_gl_shader(bool pixel, rust::Slice<const uint32_t> code) {
        std::lock_guard lock(gl_shader_diagnostics_mutex);
        d3d9_gl::shader_ir::GlslShaderSource translated;
        std::string error;
        if (!d3d9_gl::shader_ir::translate_glsl_430(code.data(), code.size(), pixel, {},
                                                    &translated, &error))
            return std::string("D3D9-to-GLSL translation failed: ") + error;
        if (!gl_shader_diagnostics)
            gl_shader_diagnostics = std::make_unique<d3d9_gl::ShaderDiagnostics>();
        if (!gl_shader_diagnostics->compile(pixel, translated.source, error))
            return error;
        return {};
    }

    struct GlPairValidation {
        d3d9_gl::PairObservation observation = d3d9_gl::PairObservation::skip;
        uint32_t vertex = 0, pixel = 0;
        bool uniforms_bound = false;
        std::string error;
    };

    // Query the live Rust binding state, including effect/stateblock changes.
    // Diagnostic only: the actual draw remains on the existing WGPU device.
    GlPairValidation validate_gl_program() {
        std::lock_guard lock(gl_shader_diagnostics_mutex);
        GlPairValidation result;
        if (!native_shader_state_valid)
            return result;
        const auto &native_state = native_device.state();
        result.vertex = native_state.get_shader(false);
        result.pixel = native_state.get_shader(true);
        if (!result.vertex || !result.pixel)
            return result;
        result.observation = gl_shader_pairs.observe(result.vertex, result.pixel);
        if (result.observation == d3d9_gl::PairObservation::limit_reached)
            return result;
        std::vector<std::uint32_t> vertex_code, pixel_code;
        if (!native_state.shader_bytecode(false, vertex_code) ||
            !native_state.shader_bytecode(true, pixel_code)) {
            result.error = "could not retrieve the bound shader bytecode";
            return result;
        }
        d3d9_gl::shader_ir::GlslShaderVariant variant{};
        variant.dynamic_int = true;
        variant.dynamic_bool = true;
        d3d9_gl::shader_ir::GlslShaderSource vertex, pixel;
        std::string translation_error;
        const bool vertex_ok = d3d9_gl_translate_native(
            false, vertex_code.data(), vertex_code.size(), variant, vertex, translation_error);
        const bool pixel_ok =
            vertex_ok && d3d9_gl_translate_native(true, pixel_code.data(), pixel_code.size(),
                                                  variant, pixel, translation_error);
        if (!vertex_ok || !pixel_ok) {
            result.error = std::string(vertex_ok ? "pixel translation: " : "vertex translation: ") +
                           translation_error;
            return result;
        }
        if (!gl_shader_diagnostics)
            gl_shader_diagnostics = std::make_unique<d3d9_gl::ShaderDiagnostics>();
        const auto linked = gl_shader_diagnostics->link(vertex.source, pixel.source);
        if (!linked) {
            result.error = linked.error.empty()
                               ? "shader pair validation failed without a diagnostic"
                               : linked.error;
            return result;
        }
        const auto viewport_state = native_device.draw_view().viewport();
        if (viewport_state.status.code != d3d9_gl::NativeStatusCode::Ok ||
            !viewport_state.viewport.width || !viewport_state.viewport.height) {
            result.error = "could not read D3D9 viewport for OpenGL uniform capture";
            return result;
        }
        const uint64_t target_height =
            uint64_t(viewport_state.viewport.y) + viewport_state.viewport.height;
        if (target_height > UINT32_MAX) {
            result.error = "D3D9 viewport exceeds the OpenGL uniform target-height range";
            return result;
        }
        d3d9_gl::UniformSnapshot uniforms;
        if (!capture_gl_uniforms(static_cast<uint32_t>(target_height), uniforms)) {
            result.error = "could not capture complete live D3D9 shader uniform state";
            return result;
        }
        result.uniforms_bound = gl_shader_diagnostics->bind_uniforms(
            linked.program, uniforms, vertex.uses_viewport_size, pixel.uses_vpos, result.error);
        if (!result.uniforms_bound && result.error.empty())
            result.error = "OpenGL shader uniform binding failed without a diagnostic";
        return result;
    }
#endif

    recomp::d3d::Status register_resource(uint32_t id, const D3d9HostResource &resource);
    void unregister_resource(uint32_t id, D3d9HostResource &resource);
    recomp::d3d::Status register_resource_view(uint32_t id, const D3d9HostResource &resource,
                                               uint32_t face, uint32_t level, bool volume);
    recomp::d3d::Status register_implicit_targets(uint32_t backbuffer, uint32_t depth) {
        const auto result = recomp::d3d::d3d9_register_implicit_targets(*value, backbuffer, depth);
        if (result.code != recomp::d3d::StatusCode::Ok || !gl_renderer_enabled())
            return result;

        auto &resources = native_device.resources();
        resources.erase(d3d9_gl::native_implicit_depth_descriptor_id);
        if (!depth)
            return result;

        const auto descriptor = depthbuffer_descriptor();
        if (descriptor.status.code != recomp::d3d::StatusCode::Ok) {
            native_target_state_valid = false;
            return gl_failure(recomp::d3d::StatusCode::Backend,
                              "D3D9 GL implicit depth descriptor is unavailable");
        }
        d3d9_gl::NativeResourceDescriptor native{};
        native.kind = d3d9_gl::NativeResourceKind::surface;
        native.width = descriptor.descriptor.width;
        native.height = descriptor.descriptor.height;
        native.depth = 1;
        native.levels = 1;
        native.format = descriptor.descriptor.format;
        native.usage = descriptor.descriptor.usage;
        native.pool = descriptor.descriptor.pool;
        native.multisample_type = descriptor.descriptor.multisample_type;
        if (!resources.create(d3d9_gl::native_implicit_depth_descriptor_id, native)) {
            native_target_state_valid = false;
            return gl_failure(recomp::d3d::StatusCode::OutOfMemory,
                              "D3D9 GL implicit depth shadow allocation failed");
        }
        return result;
    }
    recomp::d3d::Status begin_scene() {
        return recomp::d3d::d3d9_begin_scene(*value);
    }
    recomp::d3d::Status end_scene() {
        return recomp::d3d::d3d9_end_scene(*value);
    }
    bool in_scene() const {
        return recomp::d3d::d3d9_in_scene(*value);
    }
    recomp::d3d::Status flush() {
        return recomp::d3d::d3d9_flush(*value);
    }
    recomp::d3d::Status set_render_target(uint32_t index, uint32_t id, uint32_t face,
                                          uint32_t level, bool volume, uint32_t resource_id) {
        const bool multiple_render_targets = gl_renderer_enabled();
        const auto result = recomp::d3d::d3d9_set_render_target(*value, index, id, face, level,
                                                                volume, multiple_render_targets);
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (result.code == recomp::d3d::StatusCode::Ok && index < gl_color_target_bindings.size()) {
            std::lock_guard<std::mutex> lock(gl_device_mutex);
            if (multiple_render_targets)
                gl_color_target_bindings[index] = {id, resource_id, face, level, volume};
        }
        if (result.code == recomp::d3d::StatusCode::Ok && index < 4) {
            if (!native_device.state().set_render_target(index,
                                                         {id, resource_id, face, level, volume}))
                native_target_state_valid = false;
            if (index == 0) {
                const auto vp = recomp::d3d::d3d9_get_viewport(*value);
                if (vp.status.code != recomp::d3d::StatusCode::Ok ||
                    !native_device.state().set_target_size(vp.viewport.width, vp.viewport.height) ||
                    !native_device.state().set_viewport({static_cast<int32_t>(vp.viewport.x),
                                                         static_cast<int32_t>(vp.viewport.y),
                                                         vp.viewport.width, vp.viewport.height,
                                                         vp.viewport.min_z, vp.viewport.max_z}))
                    native_target_state_valid = false;
            }
        }
#else
        (void)resource_id;
#endif
        return result;
    }
    recomp::d3d::Status set_depth_stencil(uint32_t id, uint32_t face, uint32_t level, bool volume,
                                          uint32_t resource_id) {
        const auto result = recomp::d3d::d3d9_set_depth_stencil(*value, id, face, level, volume);
        if (result.code == recomp::d3d::StatusCode::Ok &&
            !native_device.state().set_depth_stencil({id, resource_id, face, level, volume}))
            native_target_state_valid = false;
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (result.code == recomp::d3d::StatusCode::Ok)
            gl_depth_target_binding = {id, resource_id, face, level, volume};
#else
        (void)resource_id;
#endif
        return result;
    }
    recomp::d3d::ValueResult render_target(uint32_t index = 0) const {
        return recomp::d3d::d3d9_get_render_target(*value, index);
    }
    recomp::d3d::ValueResult depth_stencil() const {
        return recomp::d3d::d3d9_get_depth_stencil(*value);
    }
    template <class Lookup>
    recomp::d3d::Status clear(Lookup lookup, uint32_t flags, uint32_t color, float z,
                              uint32_t stencil, rust::Slice<const recomp::d3d::D3d9Rect> rects) {
        flush_native_state();
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            std::vector<d3d9_deko::Rect> converted;
            for (const auto &r : rects)
                converted.push_back({r.left, r.top, r.right, r.bottom});
            std::string error;
            const bool ok = deko_renderer->clear(deko_state(), flags, color, z, stencil,
                                                 converted.data(), converted.size(), error);
            return gl_failure(ok ? recomp::d3d::StatusCode::Ok : recomp::d3d::StatusCode::Backend,
                              error);
        }
#endif
        if (gl_renderer_enabled())
            return gl_clear(lookup, flags, color, z, stencil, rects);
        return recomp::d3d::d3d9_clear(*value, flags, color, z, stencil, rects);
    }
    recomp::d3d::Status gl_draw_unsupported(const char *operation) const {
        const std::string message = std::string("D3D9 GL backend does not implement ") + operation;
        return {recomp::d3d::StatusCode::Unsupported, rust::String(message.c_str())};
    }
    // Explicit GL execution seam. A selected backend supplies the active
    // session, owner-checked resource lookup and complete raster/sampler
    // callback. WGPU methods below remain the default until selection and
    // all required resource/target routes have been connected.
    template <class Lookup, class PrepareState>
    d3d9_gl::SessionResult draw_gl_session(d3d9_gl::ProgrammableSession &session, Lookup lookup,
                                           const d3d9_gl::BoundDrawRequest &request,
                                           d3d9_gl::shader_ir::GlslShaderVariant vertex_variant,
                                           d3d9_gl::shader_ir::GlslShaderVariant pixel_variant,
                                           PrepareState prepare_state) const {
        using Status = d3d9_gl::SessionStatus;
        if (!session.ready())
            return {Status::not_ready};
        if (!request.primitive_count)
            return {};
        if (!native_shader_state_valid)
            return {Status::shader_failed};
        const auto &native_state = native_device.state();
        const uint32_t vs = native_state.get_shader(false);
        const uint32_t ps = native_state.get_shader(true);
        if (!vs || !ps)
            return {Status::shader_failed};
        std::vector<std::uint32_t> vc, pc;
        if (!native_state.shader_bytecode(false, vc) || !native_state.shader_bytecode(true, pc))
            return {Status::shader_failed};
        vertex_variant.dynamic_int = vertex_variant.dynamic_bool = true;
        pixel_variant.dynamic_int = pixel_variant.dynamic_bool = true;
        // The GL vertex planner currently normalizes integer attributes.
        if (vertex_variant.raw_inputs)
            return {Status::invalid_request};
        d3d9_gl::shader_ir::GlslShaderSource vertex, pixel;
        std::string translation_error;
        const bool vertex_ok = d3d9_gl_translate_native(false, vc.data(), vc.size(), vertex_variant,
                                                        vertex, translation_error);
        const bool pixel_ok =
            vertex_ok && d3d9_gl_translate_native(true, pc.data(), pc.size(), pixel_variant, pixel,
                                                  translation_error);
        if (!vertex_ok || !pixel_ok) {
            d3d9_gl::SessionResult r;
            r.status = Status::shader_failed;
            r.message = std::string(vertex_ok ? "pixel translation: " : "vertex translation: ") +
                        translation_error;
            return r;
        }
        std::string_view pixel_source(pixel.source);
        bool pixel_uses_vpos = pixel.uses_vpos;
        if (gl_force_flat_fragment_shaders().contains({vs, ps}) ||
            recomp::d3d::d3d9_gl_force_flat_fragment_requested(*value)) {
            static constexpr std::string_view flat_fragment =
                "#version 430 core\n"
                "layout(location = 0) out vec4 d9_debug_color;\n"
                "void main() { d9_debug_color = vec4(1.0, 0.0, 1.0, 1.0); }\n";
            pixel_source = flat_fragment;
            pixel_uses_vpos = false;
        }
        const d3d9_gl::SessionShaders<d3d9_gl::shader_ir::GlslShaderInput> sources{
            std::string_view(vertex.source),
            pixel_source,
            vertex.inputs.data(),
            vertex.inputs.size(),
            vertex.uses_viewport_size,
            pixel_uses_vpos};
        auto result = session.draw(native_device.draw_view(), lookup, request, sources,
                                   [&](d3d9_gl::RenderTarget &target, uint32_t program) {
                                       return prepare_state(target, program, vertex, pixel);
                                   });
        if (result.status == Status::shader_failed)
            dump_failed_gl_shader_sources(vs, ps, sources.vertex, sources.pixel);
        return result;
    }
    template <class PrepareState>
    d3d9_gl::SessionResult draw_gl_session_inline(
        d3d9_gl::ProgrammableSession &session, const d3d9_gl::InlineDrawRequest &request,
        rust::Slice<const uint8_t> vertices, rust::Slice<const uint8_t> indices,
        d3d9_gl::shader_ir::GlslShaderVariant vertex_variant,
        d3d9_gl::shader_ir::GlslShaderVariant pixel_variant, PrepareState prepare_state) const {
        using Status = d3d9_gl::SessionStatus;
        if (!session.ready())
            return {Status::not_ready};
        if (!request.primitive_count)
            return {};
        if (!native_shader_state_valid)
            return {Status::shader_failed};
        const auto &native_state = native_device.state();
        const uint32_t vs = native_state.get_shader(false);
        const uint32_t ps = native_state.get_shader(true);
        if (!vs || !ps)
            return {Status::shader_failed};
        std::vector<std::uint32_t> vc, pc;
        if (!native_state.shader_bytecode(false, vc) || !native_state.shader_bytecode(true, pc))
            return {Status::shader_failed};
        vertex_variant.dynamic_int = vertex_variant.dynamic_bool = true;
        pixel_variant.dynamic_int = pixel_variant.dynamic_bool = true;
        if (vertex_variant.raw_inputs)
            return {Status::invalid_request};
        d3d9_gl::shader_ir::GlslShaderSource vertex, pixel;
        std::string translation_error;
        const bool vertex_ok = d3d9_gl_translate_native(false, vc.data(), vc.size(), vertex_variant,
                                                        vertex, translation_error);
        const bool pixel_ok =
            vertex_ok && d3d9_gl_translate_native(true, pc.data(), pc.size(), pixel_variant, pixel,
                                                  translation_error);
        if (!vertex_ok || !pixel_ok) {
            d3d9_gl::SessionResult result;
            result.status = Status::shader_failed;
            result.message =
                std::string(vertex_ok ? "pixel translation: " : "vertex translation: ") +
                translation_error;
            return result;
        }
        const d3d9_gl::SessionShaders<d3d9_gl::shader_ir::GlslShaderInput> sources{
            std::string_view(vertex.source),
            std::string_view(pixel.source),
            vertex.inputs.data(),
            vertex.inputs.size(),
            vertex.uses_viewport_size,
            pixel.uses_vpos};
        auto result = session.draw_inline(native_device.draw_view(), request, vertices.data(),
                                          vertices.size(), indices.data(), indices.size(), sources,
                                          [&](d3d9_gl::RenderTarget &target, uint32_t program) {
                                              return prepare_state(target, program, vertex, pixel);
                                          });
        if (result.status == Status::shader_failed)
            dump_failed_gl_shader_sources(vs, ps, sources.vertex, sources.pixel);
        return result;
    }
    void queue_gl_texture_release_unlocked(uint32_t id) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (!gl_renderer || !gl_texture_cache || gl_texture_flush_pending)
            return;
        if (std::find(gl_pending_texture_release.begin(), gl_pending_texture_release.end(), id) !=
            gl_pending_texture_release.end())
            return;
        if (gl_pending_texture_release.size() == gl_pending_texture_release.capacity()) {
            gl_texture_flush_pending = true;
            gl_pending_texture_release.clear();
            return;
        }
        gl_pending_texture_release.push_back(id);
#else
        (void)id;
#endif
    }
    void queue_gl_buffer_release_unlocked(uint32_t id) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (!gl_renderer || !gl_session || gl_buffer_flush_pending)
            return;
        if (std::find(gl_pending_buffer_release.begin(), gl_pending_buffer_release.end(), id) !=
            gl_pending_buffer_release.end())
            return;
        if (gl_pending_buffer_release.size() == gl_pending_buffer_release.capacity()) {
            gl_buffer_flush_pending = true;
            gl_pending_buffer_release.clear();
            return;
        }
        try {
            gl_pending_buffer_release.push_back(id);
        } catch (const std::bad_alloc &) {
            gl_buffer_flush_pending = true;
            gl_pending_buffer_release.clear();
        }
#else
        (void)id;
#endif
    }
    d3d9_gl::TextureSnapshotResult drain_gl_texture_releases() {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        using Status = d3d9_gl::TextureSnapshotStatus;
        if (!gl_texture_cache || !gl_render_target_cache)
            return {Status::missing_entrypoint};
        if (gl_texture_flush_pending) {
            const auto result = gl_texture_cache->shutdown();
            if (result.status != Status::ok)
                return result;
            uint32_t gl_error = 0;
            const auto target_result = gl_render_target_cache->shutdown(gl_error);
            if (target_result != d3d9_gl::RenderTargetCacheStatus::ok)
                return {Status::driver_error, 0, gl_error};
            gl_texture_flush_pending = false;
            gl_pending_texture_release.clear();
            return {};
        }
        if (gl_buffer_flush_pending) {
            const auto result = gl_session->clear_buffers();
            if (result.status != d3d9_gl::SessionStatus::ok)
                return {Status::driver_error, 0, result.gl_error};
            gl_buffer_flush_pending = false;
            gl_pending_buffer_release.clear();
        }
        while (!gl_pending_buffer_release.empty()) {
            const uint32_t id = gl_pending_buffer_release.front();
            const auto result = gl_session->release_buffer(id);
            if (result.status != d3d9_gl::SessionStatus::ok)
                return {Status::driver_error, 0, result.gl_error};
            gl_pending_buffer_release.erase(gl_pending_buffer_release.begin());
        }
        while (!gl_pending_texture_release.empty()) {
            const uint32_t id = gl_pending_texture_release.front();
            const auto result = gl_texture_cache->release(id);
            if (result.status != Status::ok)
                return result;
            uint32_t gl_error = 0;
            const auto target_result = gl_render_target_cache->release(id, gl_error);
            if (target_result != d3d9_gl::RenderTargetCacheStatus::ok)
                return {Status::driver_error, 0, gl_error};
            gl_pending_texture_release.erase(gl_pending_texture_release.begin());
        }
        return {};
#else
        return {d3d9_gl::TextureSnapshotStatus::missing_entrypoint};
#endif
    }
    static const std::set<std::pair<uint32_t, uint32_t>> &gl_draw_readback_shaders() {
        static const auto shaders = [] {
            std::set<std::pair<uint32_t, uint32_t>> result;
            const char *value = os_getenv("RECOMP_D3D9_GL_DRAW_READBACK_SHADERS");
            if (!value)
                return result;
            std::string_view list(value);
            while (!list.empty()) {
                const size_t comma = list.find(',');
                const std::string_view pair = list.substr(0, comma);
                const size_t slash = pair.find('/');
                if (slash != std::string_view::npos) {
                    uint32_t vertex = 0;
                    uint32_t pixel = 0;
                    const auto vertex_result =
                        std::from_chars(pair.data(), pair.data() + slash, vertex);
                    const auto pixel_result =
                        std::from_chars(pair.data() + slash + 1, pair.data() + pair.size(), pixel);
                    if (vertex_result.ec == std::errc{} &&
                        vertex_result.ptr == pair.data() + slash &&
                        pixel_result.ec == std::errc{} &&
                        pixel_result.ptr == pair.data() + pair.size())
                        result.emplace(vertex, pixel);
                }
                if (comma == std::string_view::npos)
                    break;
                list.remove_prefix(comma + 1);
            }
            return result;
        }();
        return shaders;
    }
    static void dump_gl_shader_sources(uint32_t vertex_shader, uint32_t pixel_shader,
                                       std::string_view vertex_source,
                                       std::string_view pixel_source,
                                       bool effect_readback_selected = false, bool failed = false) {
        static std::mutex mutex;
        static std::set<std::pair<uint32_t, uint32_t>> dumped;
        const auto pair = std::pair{vertex_shader, pixel_shader};
        if (!failed && !gl_draw_readback_shaders().contains(pair) && !effect_readback_selected)
            return;
        std::lock_guard lock(mutex);
        if (!failed && dumped.contains(pair))
            return;
        const char *profile_dir = os_getenv("RECOMP_PROFILE_DIR");
        if (!profile_dir || !profile_dir[0]) {
            LOGW("[d3d9-gl-shader-dump] RECOMP_PROFILE_DIR is not set");
            return;
        }
        std::error_code error;
        const auto directory = std::filesystem::path(profile_dir) / "d3d9-gl-shaders";
        std::filesystem::create_directories(directory, error);
        if (error) {
            LOGW("[d3d9-gl-shader-dump] could not create shader dump directory: %s",
                 error.message().c_str());
            return;
        }
        const auto write_source = [&](const char *stage, std::string_view source) {
            const auto path =
                directory / (std::to_string(vertex_shader) + "-" + std::to_string(pixel_shader) +
                             (failed ? ".failed." : ".") + stage + ".glsl");
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            if (!file)
                return false;
            file.write(source.data(), static_cast<std::streamsize>(source.size()));
            file.close();
            return file.good();
        };
        if (!write_source("vert", vertex_source) || !write_source("frag", pixel_source)) {
            LOGW("[d3d9-gl-shader-dump] could not write sources for VS/PS %u/%u", vertex_shader,
                 pixel_shader);
            return;
        }
        if (!failed)
            dumped.insert(pair);
        LOGW("[d3d9-gl-shader-dump] wrote %ssources for VS/PS %u/%u to %s", failed ? "failed " : "",
             vertex_shader, pixel_shader, directory.string().c_str());
    }
    static void dump_failed_gl_shader_sources(uint32_t vertex_shader, uint32_t pixel_shader,
                                              std::string_view vertex_source,
                                              std::string_view pixel_source) noexcept {
        try {
            dump_gl_shader_sources(vertex_shader, pixel_shader, vertex_source, pixel_source, false,
                                   true);
        } catch (...) {
            LOGW("[d3d9-gl-shader-dump] failed to save rejected VS/PS %u/%u", vertex_shader,
                 pixel_shader);
        }
    }
    static const std::set<std::pair<uint32_t, uint32_t>> &gl_force_flat_fragment_shaders() {
        static const auto shaders = [] {
            std::set<std::pair<uint32_t, uint32_t>> result;
            const char *value = os_getenv("RECOMP_D3D9_GL_FORCE_FLAT_FRAGMENT_SHADERS");
            if (!value)
                return result;
            std::string_view list(value);
            while (!list.empty()) {
                const size_t comma = list.find(',');
                const std::string_view pair = list.substr(0, comma);
                const size_t slash = pair.find('/');
                if (slash != std::string_view::npos) {
                    uint32_t vertex = 0;
                    uint32_t pixel = 0;
                    const auto vertex_result =
                        std::from_chars(pair.data(), pair.data() + slash, vertex);
                    const auto pixel_result =
                        std::from_chars(pair.data() + slash + 1, pair.data() + pair.size(), pixel);
                    if (vertex_result.ec == std::errc{} &&
                        vertex_result.ptr == pair.data() + slash &&
                        pixel_result.ec == std::errc{} &&
                        pixel_result.ptr == pair.data() + pair.size())
                        result.emplace(vertex, pixel);
                }
                if (comma == std::string_view::npos)
                    break;
                list.remove_prefix(comma + 1);
            }
            if (!result.empty())
                LOGW("[d3d9-gl-diagnostic] flat-fragment shader pairs selected: %s", value);
            return result;
        }();
        return shaders;
    }
    static bool gl_force_no_cull() {
        static const bool enabled = [] {
            const char *value = os_getenv("RECOMP_D3D9_GL_FORCE_NO_CULL");
            const bool force = value && value[0] == '1' && value[1] == '\0';
            if (force)
                LOGW("[d3d9-gl-diagnostic] force-no-cull enabled");
            return force;
        }();
        return enabled;
    }
    static bool gl_force_no_depth_test() {
        static const bool enabled = [] {
            const char *value = os_getenv("RECOMP_D3D9_GL_FORCE_NO_DEPTH_TEST");
            const bool force = value && value[0] == '1' && value[1] == '\0';
            if (force)
                LOGW("[d3d9-gl-diagnostic] force-no-depth-test enabled");
            return force;
        }();
        return enabled;
    }
    struct GlPresentTraceWindow {
        bool enabled = false;
        uint64_t first = 0;
        uint64_t last = UINT64_MAX;
        uint64_t stride = 1;
        uint32_t limit = 16;
    };
    static uint64_t gl_trace_env_u64(const char *name, uint64_t fallback) {
        const char *value = os_getenv(name);
        if (!value || !*value)
            return fallback;
        uint64_t parsed = 0;
        const char *end = value;
        while (*end)
            ++end;
        const auto result = std::from_chars(value, end, parsed);
        if (result.ec != std::errc{} || result.ptr != end) {
            LOGW("[d3d9-gl-diagnostic] ignoring invalid %s value '%s'", name, value);
            return fallback;
        }
        return parsed;
    }
    static const GlPresentTraceWindow &gl_present_trace_window() {
        static const GlPresentTraceWindow window = [] {
            GlPresentTraceWindow result{};
            const char *enabled = os_getenv("RECOMP_D3D9_GL_PRESENT_TRACE");
            result.enabled = enabled && enabled[0] == '1' && enabled[1] == '\0';
            if (!result.enabled)
                return result;
            result.first = gl_trace_env_u64("RECOMP_D3D9_GL_PRESENT_TRACE_START_FRAME", 0);
            result.last = gl_trace_env_u64("RECOMP_D3D9_GL_PRESENT_TRACE_END_FRAME", UINT64_MAX);
            result.stride =
                std::max<uint64_t>(1, gl_trace_env_u64("RECOMP_D3D9_GL_PRESENT_TRACE_STRIDE", 1));
            result.limit = static_cast<uint32_t>(std::min<uint64_t>(
                gl_trace_env_u64("RECOMP_D3D9_GL_PRESENT_TRACE_LIMIT", 16), UINT32_MAX));
            LOGW("[d3d9-gl-present-readback] enabled frames=%llu-%llu stride=%llu limit=%u",
                 static_cast<unsigned long long>(result.first),
                 static_cast<unsigned long long>(result.last),
                 static_cast<unsigned long long>(result.stride), result.limit);
            return result;
        }();
        return window;
    }
    struct GlDrawTraceWindow {
        bool enabled = false;
        uint64_t frame = 0;
        uint32_t limit = 64;
    };
    static const GlDrawTraceWindow &gl_draw_trace_window() {
        static const GlDrawTraceWindow window = [] {
            GlDrawTraceWindow result{};
            const char *enabled = os_getenv("RECOMP_D3D9_GL_DRAW_TRACE");
            result.enabled = enabled && enabled[0] == '1' && enabled[1] == '\0';
            if (!result.enabled)
                return result;
            result.frame = gl_trace_env_u64("RECOMP_D3D9_GL_DRAW_TRACE_FRAME", 600);
            result.limit = static_cast<uint32_t>(std::min<uint64_t>(
                gl_trace_env_u64("RECOMP_D3D9_GL_DRAW_TRACE_LIMIT", 64), UINT32_MAX));
            LOGW("[d3d9-gl-draw-trace] enabled frame=%llu limit=%u",
                 static_cast<unsigned long long>(result.frame), result.limit);
            return result;
        }();
        return window;
    }
    bool gl_draw_trace_active() const {
        const auto &window = gl_draw_trace_window();
        return window.enabled && gl_present_trace_frame == window.frame &&
               gl_draw_trace_samples < window.limit;
    }
    // One line per successful GL draw in the selected present frame, with the
    // translated state and the pixel statistics of the draw's own target.
    template <class Trace, class Plan>
    void trace_gl_draw(const Trace &trace, const Plan &samplers, uint32_t view, uint32_t vs,
                       uint32_t ps, d3d9_gl::RenderTarget &target) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (!gl_draw_trace_active() || !gl_frame_device)
            return;
        ++gl_draw_trace_samples;
        std::vector<uint8_t> pixels;
        const auto read = gl_frame_device->readback_framebuffer(
            target.framebuffer(), target.width(), target.height(), pixels);
        uint64_t non_black = 0, alpha = 0, hash = 14695981039346656037ull;
        uint32_t center[4] = {};
        if (read.status == d3d9_gl::FrameDeviceStatus::ok &&
            pixels.size() == size_t(target.width()) * target.height() * 4) {
            for (size_t offset = 0; offset < pixels.size(); offset += 4) {
                if (pixels[offset] || pixels[offset + 1] || pixels[offset + 2])
                    ++non_black;
                if (pixels[offset + 3])
                    ++alpha;
                for (size_t channel = 0; channel < 4; ++channel) {
                    hash ^= pixels[offset + channel];
                    hash *= 1099511628211ull;
                }
            }
            const size_t c =
                (size_t(target.height() / 2) * target.width() + target.width() / 2) * 4;
            for (size_t channel = 0; channel < 4; ++channel)
                center[channel] = pixels[c + channel];
        }
        std::string textures;
        for (uint32_t unit = 0; unit < d3d9_gl::live_sampler_units; ++unit)
            if (samplers.bound & (1u << unit))
                textures += (textures.empty() ? "" : ",") + std::to_string(unit) + ":" +
                            std::to_string(samplers.stages[unit].id) + "/" +
                            std::to_string(samplers.stages[unit].levels);
        LOGW("[d3d9-gl-draw-trace] frame=%llu n=%u prim=%u count=%u indexed=%u inline=%u "
             "view=%u fbo=%u res=%u fmt=%u size=%ux%u depth_fmt=%u vs=%u ps=%u prog=%u "
             "sampled=0x%x unbound=0x%x tex=[%s] blend=%u(%u,%u,%u,%u op %u,%u) "
             "mask=%u%u%u%u depth=%u/%u func=%u cull=%u scissor=%u(%u,%u,%u,%u) stencil=%u "
             "read=%u non_black=%llu alpha=%llu center=%u,%u,%u,%u fnv=%016llx",
             static_cast<unsigned long long>(gl_present_trace_frame), gl_draw_trace_samples,
             trace.primitive, trace.primitives, unsigned(trace.indexed),
             unsigned(trace.inline_geometry), view, trace.framebuffer, trace.color_resource,
             trace.format, trace.width, trace.height, trace.depth_format, vs, ps, trace.program,
             unsigned(samplers.sampled), unsigned(samplers.unbound), textures.c_str(),
             unsigned(trace.gl_blend_enabled), trace.gl_blend_factors[0], trace.gl_blend_factors[1],
             trace.gl_blend_factors[2], trace.gl_blend_factors[3], trace.gl_blend_ops[0],
             trace.gl_blend_ops[1], unsigned(trace.gl_color_masks[0]),
             unsigned(trace.gl_color_masks[1]), unsigned(trace.gl_color_masks[2]),
             unsigned(trace.gl_color_masks[3]), unsigned(trace.gl_depth_enabled),
             unsigned(trace.gl_depth_write), trace.gl_depth_func, unsigned(trace.gl_cull_enabled),
             unsigned(trace.gl_scissor_enabled), trace.gl_scissor_rect[0], trace.gl_scissor_rect[1],
             trace.gl_scissor_rect[2], trace.gl_scissor_rect[3], unsigned(trace.gl_stencil_enabled),
             unsigned(read.status), static_cast<unsigned long long>(non_black),
             static_cast<unsigned long long>(alpha), center[0], center[1], center[2], center[3],
             static_cast<unsigned long long>(hash));
#else
        (void)trace;
        (void)samplers;
        (void)view;
        (void)vs;
        (void)ps;
        (void)target;
#endif
    }
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
#if defined(_WIN32)
#define D9_PROBE_CALL __stdcall
#else
#define D9_PROBE_CALL
#endif
    struct GlDrawProbeApi {
        void(D9_PROBE_CALL *GenQueries)(int32_t, uint32_t *) = nullptr;
        void(D9_PROBE_CALL *BeginQuery)(uint32_t, uint32_t) = nullptr;
        void(D9_PROBE_CALL *EndQuery)(uint32_t) = nullptr;
        void(D9_PROBE_CALL *GetQueryObjectuiv)(uint32_t, uint32_t, uint32_t *) = nullptr;
        void(D9_PROBE_CALL *ReadPixels)(int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t,
                                        void *) = nullptr;
        void(D9_PROBE_CALL *BindFramebuffer)(uint32_t, uint32_t) = nullptr;
        void(D9_PROBE_CALL *GetIntegerv)(uint32_t, int32_t *) = nullptr;
        void(D9_PROBE_CALL *PixelStorei)(uint32_t, int32_t) = nullptr;
        void(D9_PROBE_CALL *BindBuffer)(uint32_t, uint32_t) = nullptr;
        void(D9_PROBE_CALL *UseProgram)(uint32_t) = nullptr;
        void(D9_PROBE_CALL *BindVertexArray)(uint32_t) = nullptr;
        void(D9_PROBE_CALL *DrawElementsBaseVertex)(uint32_t, int32_t, uint32_t, const void *,
                                                    int32_t) = nullptr;
        void(D9_PROBE_CALL *DrawArrays)(uint32_t, int32_t, int32_t) = nullptr;
        void(D9_PROBE_CALL *GetVertexAttribiv)(uint32_t, uint32_t, int32_t *) = nullptr;
        void(D9_PROBE_CALL *GetVertexAttribPointerv)(uint32_t, uint32_t, void **) = nullptr;
        void(D9_PROBE_CALL *GetBufferSubData)(uint32_t, intptr_t, intptr_t, void *) = nullptr;
        void(D9_PROBE_CALL *ColorMaski)(uint32_t, uint8_t, uint8_t, uint8_t, uint8_t) = nullptr;
        void(D9_PROBE_CALL *Enable)(uint32_t) = nullptr;
        void(D9_PROBE_CALL *Disable)(uint32_t) = nullptr;
        uint32_t(D9_PROBE_CALL *GetError)() = nullptr;
        bool loaded = false, ok = false;
        uint32_t query = 0;
    };
#undef D9_PROBE_CALL
    GlDrawProbeApi gl_draw_probe_api;
    DrawCostProbe draw_cost_probe;
    struct GlDrawProbe {
        bool active = false, query_open = false, depth_valid = false;
        float depth_min = 0.f, depth_max = 0.f, depth_center = 0.f;
        uint64_t depth_below_one = 0;
        uint32_t samples = UINT32_MAX;
    };
    bool gl_draw_probe_load() {
        auto &api = gl_draw_probe_api;
        if (api.loaded)
            return api.ok;
        api.loaded = true;
        const auto load = [this](auto &field, const char *name) {
            field = reinterpret_cast<std::remove_reference_t<decltype(field)>>(
                gl_context->proc_address(name));
            return field != nullptr;
        };
        api.ok = load(api.GenQueries, "glGenQueries") && load(api.BeginQuery, "glBeginQuery") &&
                 load(api.EndQuery, "glEndQuery") &&
                 load(api.GetQueryObjectuiv, "glGetQueryObjectuiv") &&
                 load(api.ReadPixels, "glReadPixels") &&
                 load(api.BindFramebuffer, "glBindFramebuffer") &&
                 load(api.GetIntegerv, "glGetIntegerv") && load(api.PixelStorei, "glPixelStorei") &&
                 load(api.BindBuffer, "glBindBuffer") && load(api.UseProgram, "glUseProgram") &&
                 load(api.BindVertexArray, "glBindVertexArray") &&
                 load(api.DrawElementsBaseVertex, "glDrawElementsBaseVertex") &&
                 load(api.DrawArrays, "glDrawArrays") &&
                 load(api.GetVertexAttribiv, "glGetVertexAttribiv") &&
                 load(api.GetVertexAttribPointerv, "glGetVertexAttribPointerv") &&
                 load(api.GetBufferSubData, "glGetBufferSubData") &&
                 load(api.ColorMaski, "glColorMaski") && load(api.Enable, "glEnable") &&
                 load(api.Disable, "glDisable") && load(api.GetError, "glGetError");
        if (api.ok) {
            api.GenQueries(1, &api.query);
            api.ok = api.query != 0 && api.GetError() == 0;
        }
        if (!api.ok)
            LOGW("[d3d9-gl-draw-probe] GL probe entry points unavailable");
        return api.ok;
    }
    void gl_draw_probe_begin(d3d9_gl::RenderTarget &target, GlDrawProbe &probe) {
        if (!gl_draw_trace_active() || !gl_draw_probe_load())
            return;
        auto &api = gl_draw_probe_api;
        probe.active = true;
        while (api.GetError()) {
        }
        if (target.depth_format()) {
            const size_t count = size_t(target.width()) * target.height();
            std::vector<float> depth(count, -1.f);
            int32_t old_read = 0, old_pack = 0, old_align = 0;
            api.GetIntegerv(0x8caa, &old_read);
            api.GetIntegerv(0x88ed, &old_pack);
            api.GetIntegerv(0x0d05, &old_align);
            api.BindFramebuffer(0x8ca8, target.framebuffer());
            api.BindBuffer(0x88eb, 0);
            api.PixelStorei(0x0d05, 4);
            api.ReadPixels(0, 0, int32_t(target.width()), int32_t(target.height()), 0x1902, 0x1406,
                           depth.data());
            const bool read_ok = api.GetError() == 0;
            api.PixelStorei(0x0d05, old_align);
            api.BindBuffer(0x88eb, uint32_t(old_pack));
            api.BindFramebuffer(0x8ca8, uint32_t(old_read));
            if (read_ok) {
                probe.depth_valid = true;
                probe.depth_min = 2.f;
                probe.depth_max = -1.f;
                for (float d : depth) {
                    probe.depth_min = std::min(probe.depth_min, d);
                    probe.depth_max = std::max(probe.depth_max, d);
                    if (d < 1.f)
                        ++probe.depth_below_one;
                }
                probe.depth_center =
                    depth[size_t(target.height() / 2) * target.width() + target.width() / 2];
            }
        }
        api.BeginQuery(0x8914, api.query);
        probe.query_open = api.GetError() == 0;
    }
    void gl_draw_probe_end(GlDrawProbe &probe) {
        if (!probe.query_open)
            return;
        auto &api = gl_draw_probe_api;
        api.EndQuery(0x8914);
        api.GetQueryObjectuiv(api.query, 0x8866, &probe.samples);
        probe.query_open = false;
        while (api.GetError()) {
        }
    }
    template <class Trace>
    void gl_draw_probe_report(const GlDrawProbe &probe, const Trace &trace,
                              d3d9_gl::RenderTarget &target) {
        if (!probe.active || !gl_frame_device)
            return;
        auto &api = gl_draw_probe_api;
        const auto submitted = d3d9_gl::last_submitted_draw();
        std::string vertices;
        if (submitted.valid) {
            api.BindVertexArray(submitted.vertex_array);
            int32_t enabled = 0, size = 0, type = 0, stride = 0, buffer = 0, element = 0;
            void *pointer = nullptr;
            api.GetVertexAttribiv(0, 0x8622, &enabled);
            api.GetVertexAttribiv(0, 0x8623, &size);
            api.GetVertexAttribiv(0, 0x8625, &type);
            api.GetVertexAttribiv(0, 0x8624, &stride);
            api.GetVertexAttribiv(0, 0x889f, &buffer);
            api.GetVertexAttribPointerv(0, 0x8645, &pointer);
            api.GetIntegerv(0x8895, &element);
            const auto offset = reinterpret_cast<uintptr_t>(pointer);
            char head[160];
            std::snprintf(head, sizeof head,
                          "attr0(en=%d size=%d type=0x%x stride=%d buf=%d off=%llu)", enabled, size,
                          type, stride, buffer, static_cast<unsigned long long>(offset));
            vertices = head;
            std::array<uint32_t, 3> indices{0, 1, 2};
            if (submitted.indexed && element) {
                const size_t unit = submitted.index_type == 0x1405 ? 4 : 2;
                uint8_t raw[12]{};
                api.BindBuffer(0x8893, uint32_t(element));
                api.GetBufferSubData(0x8893, intptr_t(submitted.index_offset), intptr_t(unit * 3),
                                     raw);
                for (size_t i = 0; i < 3; ++i) {
                    uint32_t v = 0;
                    std::memcpy(&v, raw + i * unit, unit);
                    indices[i] = uint32_t(int64_t(v) + submitted.base_vertex);
                }
            } else {
                for (size_t i = 0; i < 3; ++i)
                    indices[i] = submitted.first_vertex + uint32_t(i);
            }
            vertices += " idx=" + std::to_string(indices[0]) + "," + std::to_string(indices[1]) +
                        "," + std::to_string(indices[2]);
            if (buffer && stride > 0) {
                api.BindBuffer(0x8892, uint32_t(buffer));
                for (uint32_t index : indices) {
                    float v[4]{};
                    api.GetBufferSubData(0x8892, intptr_t(offset + uint64_t(index) * stride), 16,
                                         v);
                    char text[96];
                    std::snprintf(text, sizeof text, " v%u=(%g,%g,%g,%g)", index, v[0], v[1], v[2],
                                  v[3]);
                    vertices += text;
                }
            }
        }
        std::string constants;
        const auto values = native_device.draw_view().shader_constants_f(false, 0, 24);
        if (values.status.code == d3d9_gl::NativeStatusCode::Ok && values.values.size() >= 96)
            for (uint32_t r = 0; r < 24; ++r) {
                char text[96];
                std::snprintf(text, sizeof text, " c%u=(%g,%g,%g,%g)", r, values.values[r * 4],
                              values.values[r * 4 + 1], values.values[r * 4 + 2],
                              values.values[r * 4 + 3]);
                constants += text;
            }
        uint64_t changed = 0, replay_non_black = 0;
        uint32_t replay_error = 0;
        if (submitted.valid && trace.program) {
            std::vector<uint8_t> before, after;
            gl_frame_device->readback_framebuffer(target.framebuffer(), target.width(),
                                                  target.height(), before);
            api.BindFramebuffer(0x8d40, target.framebuffer());
            api.UseProgram(trace.program);
            api.BindVertexArray(submitted.vertex_array);
            for (uint32_t cap : {0x0b71u, 0x0b90u, 0x0b44u, 0x0c11u, 0x0be2u})
                api.Disable(cap);
            api.ColorMaski(0, 1, 1, 1, 1);
            if (submitted.indexed)
                api.DrawElementsBaseVertex(
                    submitted.mode, int32_t(submitted.count), submitted.index_type,
                    reinterpret_cast<const void *>(submitted.index_offset), submitted.base_vertex);
            else
                api.DrawArrays(submitted.mode, int32_t(submitted.first_vertex),
                               int32_t(submitted.count));
            replay_error = api.GetError();
            gl_frame_device->readback_framebuffer(target.framebuffer(), target.width(),
                                                  target.height(), after);
            if (before.size() == after.size())
                for (size_t i = 0; i < after.size(); i += 4) {
                    if (std::memcmp(before.data() + i, after.data() + i, 4))
                        ++changed;
                    if (after[i] || after[i + 1] || after[i + 2])
                        ++replay_non_black;
                }
        }
        LOGW("[d3d9-gl-draw-probe] n=%u samples=%u depth=%u(min=%g max=%g center=%g lt1=%llu) "
             "replay_changed=%llu replay_non_black=%llu replay_err=%u draw(mode=%u count=%u "
             "itype=0x%x ioff=%llu base=%d first=%u inst=%u) %s%s",
             gl_draw_trace_samples, probe.samples, unsigned(probe.depth_valid), probe.depth_min,
             probe.depth_max, probe.depth_center,
             static_cast<unsigned long long>(probe.depth_below_one),
             static_cast<unsigned long long>(changed),
             static_cast<unsigned long long>(replay_non_black), replay_error, submitted.mode,
             submitted.count, submitted.index_type,
             static_cast<unsigned long long>(submitted.index_offset), submitted.base_vertex,
             submitted.first_vertex, submitted.instances, vertices.c_str(), constants.c_str());
        while (api.GetError()) {
        }
    }
#endif
    struct GlMutationTrace {
        bool enabled = false;
        uint64_t frame = 0;
        uint32_t limit = 1024;
    };
    static const GlMutationTrace &gl_mutation_trace() {
        static const GlMutationTrace trace = [] {
            GlMutationTrace result{};
            const char *enabled = os_getenv("RECOMP_D3D9_GL_MUTATION_TRACE");
            result.enabled = enabled && enabled[0] == '1' && enabled[1] == '\0';
            if (!result.enabled)
                return result;
            result.frame = gl_trace_env_u64("RECOMP_D3D9_GL_MUTATION_TRACE_FRAME", 0);
            result.limit = static_cast<uint32_t>(std::min<uint64_t>(
                gl_trace_env_u64("RECOMP_D3D9_GL_MUTATION_TRACE_LIMIT", 1024), UINT32_MAX));
            LOGW("[d3d9-gl-mutation-trace] enabled frame=%llu limit=%u",
                 static_cast<unsigned long long>(result.frame), result.limit);
            return result;
        }();
        return trace;
    }
    uint32_t trace_gl_backbuffer_mutation(const char *operation, uint32_t target, uint32_t arg0 = 0,
                                          uint32_t arg1 = 0) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        const auto &trace = gl_mutation_trace();
        if (!trace.enabled || gl_present_trace_frame != trace.frame ||
            gl_mutation_samples >= trace.limit || !gl_frame_device)
            return 0;
        ++gl_mutation_samples;
        if (gl_mutation_samples == trace.limit)
            LOGW("[d3d9-gl-mutation-trace] frame=%llu limit=%u reached",
                 static_cast<unsigned long long>(gl_present_trace_frame), trace.limit);
        std::vector<uint8_t> pixels;
        const auto result = gl_frame_device->readback(pixels);
        if (result.status != d3d9_gl::FrameDeviceStatus::ok) {
            LOGW("[d3d9-gl-mutation-trace] frame=%llu sample=%u op=%s target=%u readback_status=%u "
                 "gl_error=0x%x",
                 static_cast<unsigned long long>(gl_present_trace_frame), gl_mutation_samples,
                 operation, target, unsigned(result.status), result.gl_error);
            gl_mutation_have_previous = false;
            return gl_mutation_samples;
        }
        const uint32_t width = gl_frame_device->width();
        const uint32_t height = gl_frame_device->height();
        if (pixels.size() != size_t(width) * height * 4) {
            LOGW("[d3d9-gl-mutation-trace] frame=%llu sample=%u op=%s invalid pixel buffer "
                 "size=%llu",
                 static_cast<unsigned long long>(gl_present_trace_frame), gl_mutation_samples,
                 operation, static_cast<unsigned long long>(pixels.size()));
            gl_mutation_have_previous = false;
            return gl_mutation_samples;
        }
        uint64_t non_black = 0;
        uint64_t hash = 14695981039346656037ull;
        for (size_t offset = 0; offset < pixels.size(); offset += 4) {
            if (pixels[offset] || pixels[offset + 1] || pixels[offset + 2])
                ++non_black;
            for (size_t channel = 0; channel < 4; ++channel) {
                hash ^= pixels[offset + channel];
                hash *= 1099511628211ull;
            }
        }
        const uint32_t roi_left = width / 4;
        const uint32_t roi_right = width - roi_left;
        const uint32_t roi_top = height / 8;
        const uint32_t roi_bottom = height * 3 / 4;
        uint64_t roi_non_black = 0;
        for (uint32_t y = roi_top; y < roi_bottom; ++y) {
            for (uint32_t x = roi_left; x < roi_right; ++x) {
                const size_t offset = (size_t(y) * width + x) * 4;
                if (pixels[offset] || pixels[offset + 1] || pixels[offset + 2])
                    ++roi_non_black;
            }
        }
        if (!gl_mutation_have_previous || hash != gl_mutation_previous_hash) {
            const size_t center = (size_t(height / 2) * width + width / 2) * 4;
            LOGW("[d3d9-gl-mutation-trace] frame=%llu sample=%u op=%s target=%u arg0=%u arg1=%u "
                 "size=%ux%u non_black=%llu roi_non_black=%llu center=%u,%u,%u,%u fnv=%016llx",
                 static_cast<unsigned long long>(gl_present_trace_frame), gl_mutation_samples,
                 operation, target, arg0, arg1, width, height,
                 static_cast<unsigned long long>(non_black),
                 static_cast<unsigned long long>(roi_non_black), pixels[center], pixels[center + 1],
                 pixels[center + 2], pixels[center + 3], static_cast<unsigned long long>(hash));
            gl_mutation_previous_hash = hash;
            gl_mutation_have_previous = true;
        }
        return gl_mutation_samples;
#else
        (void)operation;
        (void)target;
        (void)arg0;
        (void)arg1;
        return 0;
#endif
    }
    bool gl_present_trace_due(uint64_t frame) const {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        const auto &window = gl_present_trace_window();
        return window.enabled && frame >= window.first && frame <= window.last &&
               (frame - window.first) % window.stride == 0 &&
               gl_present_trace_captures < window.limit && gl_frame_device;
#else
        (void)frame;
        return false;
#endif
    }

    // Draw outcomes for the bounded present readback trace.
    uint64_t diag_draws = 0, diag_draw_failures = 0;
    uint64_t diag_traced_draws = 0, diag_traced_failures = 0;
    void note_draw_status(bool ok) {
        ++diag_draws;
        if (!ok)
            ++diag_draw_failures;
    }

    void trace_gl_present_readback(uint64_t frame, const std::vector<uint8_t> &pixels) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        if (!gl_present_trace_due(frame))
            return;
        ++gl_present_trace_captures;
        const uint32_t width = gl_frame_device->width();
        const uint32_t height = gl_frame_device->height();
        if (pixels.size() != size_t(width) * height * 4) {
            LOGW("[d3d9-gl-present-readback] frame=%llu invalid pixel buffer size=%llu "
                 "expected=%llu",
                 static_cast<unsigned long long>(frame),
                 static_cast<unsigned long long>(pixels.size()),
                 static_cast<unsigned long long>(size_t(width) * height * 4));
            return;
        }
        uint64_t non_black = 0;
        uint64_t hash = 14695981039346656037ull;
        for (size_t offset = 0; offset < pixels.size(); offset += 4) {
            if (pixels[offset] || pixels[offset + 1] || pixels[offset + 2])
                ++non_black;
            for (size_t channel = 0; channel < 4; ++channel) {
                hash ^= pixels[offset + channel];
                hash *= 1099511628211ull;
            }
        }
        const size_t center = (size_t(height / 2) * width + width / 2) * 4;
        // Seconds since the first traced present, to relate frames to wall time.
        static const auto first_readback = std::chrono::steady_clock::now();
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - first_readback)
                .count();
        const uint64_t new_draws = diag_draws - diag_traced_draws;
        const uint64_t new_failures = diag_draw_failures - diag_traced_failures;
        diag_traced_draws = diag_draws;
        diag_traced_failures = diag_draw_failures;
        LOGW("[d3d9-gl-present-readback] frame=%llu t=%.1fs draws=%llu(+%llu) "
             "failed=%llu(+%llu) size=%ux%u non_black=%llu center=%u,%u,%u,%u fnv=%016llx",
             static_cast<unsigned long long>(frame), seconds,
             static_cast<unsigned long long>(diag_draws),
             static_cast<unsigned long long>(new_draws),
             static_cast<unsigned long long>(diag_draw_failures),
             static_cast<unsigned long long>(new_failures), width, height,
             static_cast<unsigned long long>(non_black), pixels[center], pixels[center + 1],
             pixels[center + 2], pixels[center + 3], static_cast<unsigned long long>(hash));
#else
        (void)frame;
        (void)pixels;
#endif
    }
    void trace_gl_draw_readback(uint32_t vertex_shader, uint32_t pixel_shader) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        static std::atomic<uint32_t> captures = 0;
        const uint32_t capture = captures.fetch_add(1, std::memory_order_relaxed);
        if (capture >= 16 || !gl_frame_device)
            return;
        std::vector<uint8_t> pixels;
        const auto result = gl_frame_device->readback(pixels);
        if (result.status != d3d9_gl::FrameDeviceStatus::ok) {
            LOGW("[d3d9-gl-draw-readback] vs=%u ps=%u failed status=%u gl_error=0x%x",
                 vertex_shader, pixel_shader, unsigned(result.status), result.gl_error);
            return;
        }
        uint64_t non_black = 0;
        uint64_t hash = 14695981039346656037ull;
        for (size_t offset = 0; offset < pixels.size(); offset += 4) {
            if (pixels[offset] || pixels[offset + 1] || pixels[offset + 2])
                ++non_black;
            for (size_t channel = 0; channel < 4; ++channel) {
                hash ^= pixels[offset + channel];
                hash *= 1099511628211ull;
            }
        }
        const uint32_t roi_left = gl_frame_device->width() / 4;
        const uint32_t roi_right = gl_frame_device->width() - roi_left;
        const uint32_t roi_top = gl_frame_device->height() / 8;
        const uint32_t roi_bottom = gl_frame_device->height() * 3 / 4;
        uint64_t roi_non_black = 0;
        for (uint32_t y = roi_top; y < roi_bottom; ++y) {
            for (uint32_t x = roi_left; x < roi_right; ++x) {
                const size_t offset = (size_t(y) * gl_frame_device->width() + x) * 4;
                if (pixels[offset] || pixels[offset + 1] || pixels[offset + 2])
                    ++roi_non_black;
            }
        }
        const size_t center = (size_t(gl_frame_device->height() / 2) * gl_frame_device->width() +
                               gl_frame_device->width() / 2) *
                              4;
        LOGW("[d3d9-gl-draw-readback] vs=%u ps=%u capture=%u size=%ux%u non_black=%llu "
             "center_roi=%u,%u-%u,%u roi_non_black=%llu center=%u,%u,%u,%u fnv=%016llx",
             vertex_shader, pixel_shader, capture, gl_frame_device->width(),
             gl_frame_device->height(), static_cast<unsigned long long>(non_black), roi_left,
             roi_top, roi_right, roi_bottom, static_cast<unsigned long long>(roi_non_black),
             pixels[center], pixels[center + 1], pixels[center + 2], pixels[center + 3],
             static_cast<unsigned long long>(hash));
#else
        (void)vertex_shader;
        (void)pixel_shader;
#endif
    }
    template <class Lookup, class Submit>
    recomp::d3d::Status draw_gl_operation(Lookup lookup, const d3d9_gl::BoundDrawRequest &request,
                                          Submit submit, bool inline_geometry = false,
                                          uint32_t up_stride = 0, uint32_t up_index_format = 0) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
        std::lock_guard<std::mutex> lock(gl_device_mutex);
        using Code = recomp::d3d::StatusCode;
        if (!gl_renderer || !gl_context || !gl_frame_device || !gl_session || !gl_texture_cache ||
            !gl_sampler_bindings)
            return gl_failure(Code::Unsupported,
                              "D3D9 GL Draw requested without a complete GL device");
        if (!native_uniform_state_valid)
            return gl_failure(Code::Backend, "D3D9 GL Draw native device state is out of sync");
        if (!native_geometry_state_valid)
            return gl_failure(Code::Backend, "D3D9 GL Draw native geometry state is out of sync");
        if (!in_scene())
            return gl_failure(Code::InvalidArgument, "D3D9 Draw requires BeginScene");
        if (!request.primitive_count)
            return gl_failure(Code::Ok, {});
        recomp::d3d::D3d9GlDrawTrace trace{};
        trace.primitive = request.type;
        trace.primitives = request.primitive_count;
        trace.indexed = request.indexed;
        trace.inline_geometry = inline_geometry;
        trace.start = request.start;
        trace.base_vertex = request.base_vertex;
        trace.min_vertex = request.min_vertex;
        trace.num_vertices = request.num_vertices;
        trace.up_stride = up_stride;
        trace.up_index_format = up_index_format;
        // Sentinel distinguishes no session invocation from SessionStatus::ok.
        trace.session = trace.geometry = UINT32_MAX;
        if (!native_target_state_valid)
            return gl_failure(Code::Backend, "D3D9 GL Draw native target state is out of sync");
        d3d9_gl::NativeTargetBinding active_target;
        if (!native_device.state().get_render_target(0, active_target))
            return gl_failure(Code::Backend, "D3D9 GL Draw could not read the render target");

        std::string error;
        if (!gl_context->make_current(error))
            return gl_failure(Code::Backend,
                              "D3D9 GL Draw could not make its context current: " + error);
        const auto finish = [&](Code code, const std::string &message) {
            if (gl_session)
                gl_session->select_target(nullptr);
            std::string release_error;
            const bool released_context = gl_context->release_current(release_error);
            trace.result = released_context ? code : Code::Backend;
            recomp::d3d::d3d9_record_gl_draw(*value, trace);
            if (!released_context)
                return gl_failure(Code::Backend,
                                  message + "; context release failed: " + release_error);
            return gl_failure(code, message);
        };

        const auto released = drain_gl_texture_releases();
        if (released.status != d3d9_gl::TextureSnapshotStatus::ok)
            return finish(Code::Backend,
                          "D3D9 GL Draw could not release retired texture snapshots (status=" +
                              std::to_string(unsigned(released.status)) +
                              ", GL error=" + std::to_string(released.gl_error) + ")");

        d3d9_gl::RenderTarget *target = resolve_gl_render_target(lookup, active_target.view, error);
        if (!target)
            return finish(Code::Unsupported, error);
        trace.framebuffer = target->framebuffer();
        trace.color_object = target->color_texture();
        trace.depth_object =
            target->depth_texture() ? target->depth_texture() : target->depth_renderbuffer();
        if (active_target.view) {
            trace.color_resource = gl_color_target_bindings[0].resource_id;
            trace.color_face = gl_color_target_bindings[0].face;
            trace.color_level = gl_color_target_bindings[0].level;
        }
        trace.depth_format = target->depth_format();
        trace.format = target->color_format();
        trace.width = target->width();
        trace.height = target->height();
        const auto selected_target = gl_session->select_target(target);
        if (!selected_target)
            return finish(Code::Backend, "D3D9 GL Draw could not select its framebuffer (session=" +
                                             std::to_string(unsigned(selected_target.status)) +
                                             ")");

        try {
            if (!native_shader_state_valid)
                return finish(Code::Backend,
                              "D3D9 GL Draw native shader shadow is out of sync with D3D9 state");
            const auto &native_state = native_device.state();
            const uint32_t vs = native_state.get_shader(false);
            const uint32_t ps = native_state.get_shader(true);
            if (!vs || !ps)
                return finish(Code::Unsupported,
                              "D3D9 GL Draw requires bound programmable vertex and pixel shaders");
            std::vector<uint32_t> vc, pc;
            if (!native_state.shader_bytecode(false, vc) || !native_state.shader_bytecode(true, pc))
                return finish(Code::Backend, "D3D9 GL Draw could not read shader bytecode");
            std::string translation_error;
            const auto *vertex_shader = d3d9_gl_probe_native(false, vc, translation_error);
            const auto *pixel_shader =
                vertex_shader ? d3d9_gl_probe_native(true, pc, translation_error) : nullptr;
            if (!vertex_shader || !pixel_shader)
                return finish(Code::Unsupported,
                              "D3D9 GL Draw could not translate the bound shaders");
            const auto &vertex_probe = *vertex_shader;
            const auto &pixel_probe = *pixel_shader;
            struct SamplingMetadata {
                uint32_t sampled_stages = 0;
                uint32_t bound_stages = 0;
                uint32_t cube_stages = 0;
                uint32_t volume_stages = 0;
                uint32_t depth_stages = 0;
            } sampling;
            sampling.sampled_stages = vertex_probe.sampled_stages | pixel_probe.sampled_stages;
            sampling.bound_stages = sampling.sampled_stages;
            trace.sampled = decltype(trace.sampled)(sampling.sampled_stages);
            sampling.cube_stages = vertex_probe.cube_stages | pixel_probe.cube_stages;
            sampling.volume_stages = vertex_probe.volume_stages | pixel_probe.volume_stages;
            sampling.depth_stages = vertex_probe.depth_stages | pixel_probe.depth_stages;
            d3d9_gl::LiveSamplerPlan samplers;
            const auto native_texture_lookup = [&](uint32_t id) {
                const auto *resource = lookup(id);
                return resource ? resource->native_texture_view(id) : nullptr;
            };
            const auto captured =
                d3d9_gl::capture_live_samplers(native_device.draw_view(), native_texture_lookup,
                                               sampling, gl_sampler_caps, samplers);
            if (captured.status != d3d9_gl::LiveSamplerStatus::ok) {
                const std::string reason =
                    captured.status == d3d9_gl::LiveSamplerStatus::unsupported_texture
                        ? ", reason=" +
                              std::string(d3d9_gl::live_texture_reject_reason(captured.state))
                        : "";
                return finish(Code::Unsupported,
                              "D3D9 GL Draw rejected live texture/sampler state (status=" +
                                  std::to_string(unsigned(captured.status)) +
                                  ", stage=" + std::to_string(captured.stage) +
                                  ", state=" + std::to_string(captured.state) +
                                  ", value=" + std::to_string(captured.value) + reason + ")");
            }

            trace.bound = decltype(trace.bound)(samplers.bound);
            trace.unbound = decltype(trace.unbound)(samplers.unbound);
            d3d9_gl::shader_ir::GlslShaderVariant vertex_variant{};
            d3d9_gl::shader_ir::GlslShaderVariant pixel_variant{};
            vertex_variant.unbound = pixel_variant.unbound = samplers.unbound;
            // GL framebuffer textures have the opposite row order to uploaded
            // D3D textures. Correct sampling only for those 2D resources.
            if (gl_render_target_cache) {
                for (size_t stage = 0; stage < samplers.stages.size(); ++stage) {
                    const auto &binding = samplers.stages[stage];
                    if ((samplers.bound & (1u << stage)) && binding.target == 0x0de1 &&
                        gl_render_target_cache->texture(binding.id))
                        vertex_variant.render_target_2d |= 1u << stage;
                }
                pixel_variant.render_target_2d = vertex_variant.render_target_2d;
            }
            std::string state_error;
            bool state_unsupported = false;
            GlDrawProbe probe;
            bool cost_open = false;
            DrawCostProbe::Row cost;
            const auto prepare_state = [&](d3d9_gl::RenderTarget &target, uint32_t program,
                                           const auto &vertex, const auto &pixel) {
                trace.program = program;
                dump_gl_shader_sources(
                    vs, ps, std::string_view(vertex.source.data(), vertex.source.size()),
                    std::string_view(pixel.source.data(), pixel.source.size()),
                    recomp::d3d::d3d9_gl_draw_readback_requested(*value) || gl_draw_trace_active());
                if (!program || (vertex.bound_stages | pixel.bound_stages) != samplers.bound) {
                    state_error = "translated shader sampler mask does not match live bindings";
                    state_unsupported = true;
                    return false;
                }
                d3d9_gl::RasterPlan raster;
                // The GLSL translator preserves D3D9 clip-space Y, so D3D
                // clockwise faces remain clockwise in GL window space.
                const auto raster_state =
                    d3d9_gl::capture_raster(native_device.draw_view(), request.type, true,
                                            target.width(), target.height(), raster);
                if (raster_state.status != d3d9_gl::RasterStatus::ok) {
                    state_error = "D3D9 GL Draw rejected live raster state (status=" +
                                  std::to_string(unsigned(raster_state.status)) +
                                  ", state=" + std::to_string(raster_state.state) +
                                  ", value=" + std::to_string(raster_state.value) + ")";
                    state_unsupported = true;
                    return false;
                }
                if (gl_force_no_cull())
                    raster.draw.cull = false;
                if (gl_force_no_depth_test()) {
                    raster.draw.depth = false;
                    raster.draw.depth_write = false;
                }
                const auto applied = d3d9_gl::apply_raster(gl_raster_api, target, raster);
                if (applied.status != d3d9_gl::RasterStatus::ok) {
                    state_error = "D3D9 GL Draw raster application failed (status=" +
                                  std::to_string(unsigned(applied.status)) +
                                  ", GL error=" + std::to_string(applied.gl_error) + ")";
                    return false;
                }
                // Record the successfully applied plan, including diagnostic
                // overrides. No GL query or GPU readback is needed here.
                trace.raster_applied = true;
                const auto &draw = raster.draw;
                trace.gl_blend_enabled = draw.blend;
                trace.gl_blend_factors = {draw.src_rgb, draw.dst_rgb, draw.src_alpha,
                                          draw.dst_alpha};
                trace.gl_blend_ops = {draw.rgb_op, draw.alpha_op};
                trace.gl_blend_color = draw.blend_color;
                trace.gl_color_masks = draw.color_mask;
                trace.gl_depth_enabled = draw.depth && target.depth_format() != 0;
                trace.gl_depth_write = draw.depth_write && target.depth_format() != 0;
                trace.gl_depth_func = draw.depth_func;
                trace.gl_cull_enabled = draw.cull;
                trace.gl_front_face = draw.front_face;
                trace.gl_cull_face = draw.cull_face;
                trace.gl_scissor_enabled = draw.scissor;
                trace.gl_scissor_rect = {raster.left, raster.top, raster.right, raster.bottom};
                trace.gl_stencil_enabled = draw.stencil && target.depth_format() == 75;
                d3d9_gl::TextureSnapshotResult texture_error;
                const auto remember_texture = [&](uint32_t id, uint32_t object) {
                    for (size_t stage = 0; stage < samplers.stages.size(); ++stage)
                        if ((samplers.bound & (1u << stage)) && samplers.stages[stage].id == id &&
                            stage < trace.resolved_textures.size())
                            trace.resolved_textures[stage] = object;
                    return object;
                };
                std::array<uint32_t, d3d9_gl::live_sampler_units> draw_texture_ids{};
                for (size_t stage = 0; stage < draw_texture_ids.size(); ++stage)
                    if (samplers.bound & (1u << stage))
                        draw_texture_ids[stage] = samplers.stages[stage].id;
                d3d9_gl::TextureSnapshotCache::DrawProtection texture_protection(
                    *gl_texture_cache, draw_texture_ids.data(), draw_texture_ids.size());
                const auto bound = gl_sampler_bindings->bind(
                    samplers, samplers.bound, [&](uint32_t id) -> uint32_t {
                        if (gl_render_target_cache) {
                            const auto object = gl_render_target_cache->texture(id);
                            if (object) {
                                texture_error = {d3d9_gl::TextureSnapshotStatus::ok, object};
                                return remember_texture(id, object);
                            }
                        }
                        auto *resource = lookup(id);
                        if (!resource) {
                            texture_error.status = d3d9_gl::TextureSnapshotStatus::invalid_resource;
                            return 0;
                        }
                        texture_error = resource->resolve_gl_texture(*gl_texture_cache, id);
                        return texture_error.status == d3d9_gl::TextureSnapshotStatus::ok
                                   ? remember_texture(id, texture_error.object)
                                   : 0;
                    });
                if (bound.status != d3d9_gl::LiveSamplerStatus::ok) {
                    const uint32_t texture_id =
                        bound.stage < samplers.stages.size() ? samplers.stages[bound.stage].id : 0;
                    state_error = "D3D9 GL Draw texture/sampler bind failed (status=" +
                                  std::to_string(unsigned(bound.status)) +
                                  ", stage=" + std::to_string(bound.stage) + ", texture status=" +
                                  std::to_string(unsigned(texture_error.status)) +
                                  ", texture id=" + std::to_string(texture_id) +
                                  ", texture level=" + std::to_string(texture_error.level) +
                                  ", GL error=" + std::to_string(bound.gl_error) + ")";
                    state_error +=
                        " cache_entries=" + std::to_string(gl_texture_cache->size()) +
                        " cache_bytes=" + std::to_string(gl_texture_cache->logical_bytes()) +
                        " evictions=" + std::to_string(gl_texture_cache->evicted_count());
                    if (const auto *resource = texture_id ? lookup(texture_id) : nullptr) {
                        const auto descriptor = resource->texture_descriptor();
                        state_error += " texture descriptor status=" +
                                       std::to_string(unsigned(descriptor.status.code));
                        if (descriptor.status.code == recomp::d3d::StatusCode::Ok) {
                            state_error +=
                                " type=" + std::to_string(descriptor.descriptor.resource_type) +
                                " format=" + std::to_string(descriptor.descriptor.format) +
                                " usage=" + std::to_string(descriptor.descriptor.usage) +
                                " pool=" + std::to_string(descriptor.descriptor.pool) +
                                " size=" + std::to_string(descriptor.descriptor.width) + "x" +
                                std::to_string(descriptor.descriptor.height) +
                                " levels=" + std::to_string(descriptor.descriptor.levels);
                        }
                    }
                    state_unsupported =
                        bound.gl_error == 0 &&
                        texture_error.status != d3d9_gl::TextureSnapshotStatus::driver_error;
                    return false;
                }
                gl_draw_probe_begin(target, probe);
                if (!probe.active && draw_cost_probe.begin(gl_present_trace_frame)) {
                    const auto &s = native_state.snapshot();
                    cost.vs = draw_cost_probe.shader(vc, false);
                    cost.ps = draw_cost_probe.shader(pc, true);
                    cost.target = active_target.view ? s.render_targets[0].resource : 0;
                    cost.width = target.width();
                    cost.height = target.height();
                    cost.format = target.color_format();
                    cost.depth_format = target.depth_format();
                    for (const auto &binding : s.render_targets)
                        cost.colors += binding.view != 0;
                    cost.alpha_func = draw.alpha_test ? draw.alpha_func - 0x0200u + 1u : 0u;
                    cost.fog = s.render_states[28];
                    cost.srgb = s.render_states[194];
                    cost.point_sprite = request.type == 1 && s.render_states[156];
                    cost.major = (pc.empty() ? 0u : pc[0] >> 8) & 255u;
                    cost.sampled = samplers.sampled;
                    cost.null_mask = samplers.unbound;
                    for (uint32_t unit = 0; unit < d3d9_gl::live_sampler_units; ++unit) {
                        if (!(samplers.bound & (1u << unit)))
                            continue;
                        const auto *resource = lookup(samplers.stages[unit].id);
                        const auto info = resource->texture_descriptor();
                        if (info.status.code != Code::Ok)
                            continue;
                        const auto format = info.descriptor.format;
                        const bool depth = format == 70 || (format >= 71 && format <= 84) ||
                                           format == 0x5a544e49u || format == 0x34324644u ||
                                           format == 0x36314644u;
                        cost.shadow |= unsigned(depth) << unit;
                        cost.cube |= unsigned(info.descriptor.resource_type == 5) << unit;
                        cost.volume |= unsigned(info.descriptor.resource_type == 4) << unit;
                    }
                    cost.blend = draw.blend;
                    cost.depth_test = trace.gl_depth_enabled;
                    cost.depth_write = trace.gl_depth_write;
                    cost.depth_func = draw.depth_func;
                    for (unsigned n = 0; n < 4; ++n)
                        cost.color_mask |= unsigned(bool(draw.color_mask[n])) << n;
                    cost.primitives = request.primitive_count;
                    cost_open = draw_cost_probe.open([this](auto &field, const char *name) {
                        field = reinterpret_cast<std::remove_reference_t<decltype(field)>>(
                            gl_context->proc_address(name));
                        return field != nullptr;
                    });
                }
                return true;
            };
            const auto geometry_lookup = [&](uint32_t id, d3d9_gl::BufferSnapshotKind) {
                const auto *resource = lookup(id);
                return resource ? resource->native_buffer_view(id) : nullptr;
            };
            const auto result =
                submit(geometry_lookup, request, vertex_variant, pixel_variant, prepare_state);
            gl_draw_probe_end(probe);
            if (cost_open)
                draw_cost_probe.close(gl_present_trace_frame, cost);
            trace.session = unsigned(result.status);
            trace.geometry = unsigned(result.geometry.status);
            trace.may_have_submitted = result.may_have_submitted;
            trace.gl_error = result.gl_error ? result.gl_error : result.geometry.gl_error;
            if (result) {
                if (!active_target.view) {
                    if (gl_draw_readback_shaders().contains({vs, ps}) ||
                        recomp::d3d::d3d9_gl_draw_readback_requested(*value))
                        trace_gl_draw_readback(vs, ps);
                    trace.mutation_sample =
                        trace_gl_backbuffer_mutation("draw", active_target.view, vs, ps);
                }
                trace_gl_draw(trace, samplers, active_target.view, vs, ps, *target);
                gl_draw_probe_report(probe, trace, *target);
                return finish(Code::Ok, {});
            }
            std::string message =
                "D3D9 GL Draw failed (session=" + std::to_string(unsigned(result.status)) +
                ", geometry=" + std::to_string(unsigned(result.geometry.status)) +
                ", preparation=" + std::to_string(unsigned(result.geometry.preparation.status)) +
                ", preparation arena=" +
                std::to_string(unsigned(result.geometry.preparation.arena.status)) +
                ", draw arena=" + std::to_string(unsigned(result.geometry.draw.arena.status)) +
                ", GL error=" + std::to_string(result.gl_error) + ")";
            if (!state_error.empty())
                message += ": " + state_error;
            else if (!result.message.empty())
                message += ": " + result.message;
            const bool driver_failure =
                result.gl_error != 0 || result.geometry.gl_error != 0 ||
                result.status == d3d9_gl::SessionStatus::driver_error ||
                (result.status == d3d9_gl::SessionStatus::state_failed && !state_unsupported);
            return finish(driver_failure ? Code::Backend : Code::Unsupported, message);
        } catch (const std::bad_alloc &) {
            return finish(Code::OutOfMemory, "D3D9 GL Draw allocation failed");
        } catch (const std::exception &exception) {
            return finish(Code::Backend,
                          std::string("D3D9 GL Draw exception: ") + exception.what());
        }
#else
        (void)lookup;
        (void)request;
        (void)submit;
        (void)inline_geometry;
        (void)up_stride;
        (void)up_index_format;
        return gl_failure(recomp::d3d::StatusCode::Unsupported,
                          "D3D9 GL Draw is unavailable on this platform");
#endif
    }
#if defined(RECOMP_D3D9_DEKO3D)
    template <class Lookup>
    void sync_deko_draw_resources(Lookup lookup, bool bound_geometry, bool indexed) {
        const auto &state = deko_state().snapshot();
        const auto epoch = d3d9_native_shadow_epoch.load(std::memory_order_relaxed);
        const auto buffer_epoch = d3d9_native_buffer_shadow_epoch.load(std::memory_order_relaxed);
        const auto texture_epoch = d3d9_native_texture_shadow_epoch.load(std::memory_order_relaxed);
        const bool resources_valid = synced_shadow_epoch == epoch;
        const bool textures_valid = resources_valid && synced_texture_epoch == texture_epoch;
        const bool buffers_valid = resources_valid && synced_buffer_epoch == buffer_epoch;
        if (textures_valid && synced_texture_binding_revision == state.texture_binding_revision &&
            (!bound_geometry || (buffers_valid && synced_geometry &&
                                 synced_stream_binding_revision == state.stream_binding_revision &&
                                 (!indexed || (synced_index && synced_indices == state.indices)))))
            return;
        bool valid = true;
        auto sync_texture = [&](uint32_t id) {
            if (!id)
                return;
            const auto *resource = lookup(id);
            if (resource && resource->sync_native_texture_if_dirty(id))
                return;
            valid = false;
            if (!resource)
                return;
            static std::atomic<uint32_t> warned{0};
            if (warned.fetch_add(1, std::memory_order_relaxed) < 16)
                LOGW("d3d9: deko3d texture shadow sync failed for resource %u", id);
        };
        if (!textures_valid || synced_texture_binding_revision != state.texture_binding_revision) {
            for (size_t n = 0; n < state.textures.size(); ++n)
                if (!textures_valid || synced_textures[n] != state.textures[n])
                    sync_texture(state.textures[n]);
            synced_textures = state.textures;
            synced_texture_binding_revision = state.texture_binding_revision;
        }
        // Buffer uploads do not invalidate texture shadows. Likewise, a change
        // in sampling state need not revisit every vertex stream.
        if (!buffers_valid) {
            synced_geometry = false;
            synced_index = false;
        }
        if (bound_geometry &&
            (!synced_geometry || synced_stream_binding_revision != state.stream_binding_revision)) {
            for (size_t n = 0; n < state.streams.size(); ++n) {
                const auto id = state.streams[n].resource;
                if ((synced_geometry && synced_streams[n] == id) || !id)
                    continue;
                const auto *resource = lookup(id);
                if (!resource || !resource->native_buffer_view(id)) {
                    valid = false;
                    static std::atomic<uint32_t> warned{0};
                    if (warned.fetch_add(1, std::memory_order_relaxed) < 16)
                        LOGW("d3d9: deko3d vertex buffer shadow sync failed for resource %u", id);
                }
            }
            for (size_t n = 0; n < synced_streams.size(); ++n)
                synced_streams[n] = state.streams[n].resource;
            synced_geometry = true;
            synced_stream_binding_revision = state.stream_binding_revision;
        }
        if (bound_geometry && indexed && state.indices &&
            !(synced_index && synced_indices == state.indices)) {
            const auto *resource = lookup(state.indices);
            if (!resource || !resource->native_buffer_view(state.indices)) {
                valid = false;
                static std::atomic<uint32_t> warned{0};
                if (warned.fetch_add(1, std::memory_order_relaxed) < 16)
                    LOGW("d3d9: deko3d index buffer shadow sync failed for resource %u",
                         state.indices);
            }
        }
        if (bound_geometry && indexed) {
            synced_indices = state.indices;
            synced_index = true;
        }
        synced_shadow_epoch = valid ? epoch : 0;
        synced_buffer_epoch = buffer_epoch;
        synced_texture_epoch = texture_epoch;
        if (!valid) {
            synced_geometry = false;
            synced_index = false;
        }
    }
#endif
    template <class Lookup>
    recomp::d3d::Status draw_gl_bound(Lookup lookup, const d3d9_gl::BoundDrawRequest &request) {
        flush_native_state();
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            std::string error;
            sync_deko_draw_resources(lookup, true, request.indexed);
            const bool ok = deko_state_valid() && deko_renderer->draw(deko_state(), request, error);
            return gl_failure(ok ? recomp::d3d::StatusCode::Ok : recomp::d3d::StatusCode::Backend,
                              ok              ? ""
                              : error.empty() ? "invalid native D3D9 state"
                                              : error);
        }
#endif
        return draw_gl_operation(
            lookup, request,
            [&](const auto &geometry_lookup, const auto &draw_request, const auto &vertex_variant,
                const auto &pixel_variant, const auto &prepare_state) {
                return draw_gl_session(*gl_session, geometry_lookup, draw_request, vertex_variant,
                                       pixel_variant, prepare_state);
            });
    }
    template <class Lookup>
    recomp::d3d::Status draw_gl_inline(Lookup lookup, const d3d9_gl::InlineDrawRequest &request,
                                       rust::Slice<const uint8_t> vertices,
                                       rust::Slice<const uint8_t> indices) {
        flush_native_state();
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            std::string error;
            sync_deko_draw_resources(lookup, false, false);
            const bool ok =
                deko_state_valid() &&
                deko_renderer->draw_inline(deko_state(), request, vertices.data(), vertices.size(),
                                           indices.data(), indices.size(), error);
            return gl_failure(ok ? recomp::d3d::StatusCode::Ok : recomp::d3d::StatusCode::Backend,
                              ok              ? ""
                              : error.empty() ? "invalid native D3D9 state"
                                              : error);
        }
#endif
        const d3d9_gl::BoundDrawRequest state_request{
            request.type,       request.primitive_count, request.indexed, 0, 0,
            request.min_vertex, request.num_vertices};
        return draw_gl_operation(
            lookup, state_request,
            [&](const auto &, const auto &, const auto &vertex_variant, const auto &pixel_variant,
                const auto &prepare_state) {
                return draw_gl_session_inline(*gl_session, request, vertices, indices,
                                              vertex_variant, pixel_variant, prepare_state);
            },
            true, request.stride, request.index_format);
    }
    recomp::d3d::Status draw_primitive(uint32_t primitive, uint32_t start_vertex,
                                       uint32_t primitive_count) {
        if (gl_renderer_enabled())
            return gl_draw_unsupported("DrawPrimitive");
        return recomp::d3d::d3d9_draw_primitive(*value, primitive, start_vertex, primitive_count);
    }
    recomp::d3d::Status draw_indexed_primitive(uint32_t primitive, int32_t base_vertex,
                                               uint32_t min_index, uint32_t num_vertices,
                                               uint32_t start_index, uint32_t primitive_count) {
        if (gl_renderer_enabled())
            return gl_draw_unsupported("DrawIndexedPrimitive");
        return recomp::d3d::d3d9_draw_indexed_primitive(*value, primitive, base_vertex, min_index,
                                                        num_vertices, start_index, primitive_count);
    }
    recomp::d3d::Status draw_primitive_up(uint32_t primitive, uint32_t primitive_count,
                                          rust::Slice<const uint8_t> vertices, uint32_t stride) {
        if (gl_renderer_enabled())
            return gl_draw_unsupported("DrawPrimitiveUP");
        return recomp::d3d::d3d9_draw_primitive_up(*value, primitive, primitive_count, vertices,
                                                   stride);
    }
    recomp::d3d::Status draw_indexed_primitive_up(uint32_t primitive, uint32_t min_vertex,
                                                  uint32_t num_vertices, uint32_t primitive_count,
                                                  rust::Slice<const uint8_t> indices,
                                                  uint32_t index_format,
                                                  rust::Slice<const uint8_t> vertices,
                                                  uint32_t stride) {
        if (gl_renderer_enabled())
            return gl_draw_unsupported("DrawIndexedPrimitiveUP");
        return recomp::d3d::d3d9_draw_indexed_primitive_up(*value, primitive, min_vertex,
                                                           num_vertices, primitive_count, indices,
                                                           index_format, vertices, stride);
    }
    recomp::d3d::Status
    stretch_rect(uint32_t src, rust::Slice<const recomp::d3d::D3d9Rect> src_rect, uint32_t dst,
                 rust::Slice<const recomp::d3d::D3d9Rect> dst_rect, uint32_t filter) {
        return recomp::d3d::d3d9_stretch_rect(*value, src, src_rect, dst, dst_rect, filter);
    }
    recomp::d3d::Status update_surface(D3d9HostResource &source, uint32_t src_face,
                                       uint32_t src_level,
                                       rust::Slice<const recomp::d3d::D3d9Rect> src_rect,
                                       D3d9HostResource &destination, uint32_t dst_face,
                                       uint32_t dst_level, int32_t dst_x, int32_t dst_y);
    recomp::d3d::Status update_texture(D3d9HostResource &source, D3d9HostResource &destination);
    recomp::d3d::Status get_render_target_data(uint32_t src, D3d9HostResource &destination,
                                               uint32_t dst_face, uint32_t dst_level);
    recomp::d3d::Status color_fill(uint32_t dst, rust::Slice<const recomp::d3d::D3d9Rect> rect,
                                   uint32_t color) {
        if (gl_renderer_enabled())
            return gl_draw_unsupported("ColorFill without GL surface view");
        return recomp::d3d::d3d9_color_fill(*value, dst, rect, color);
    }
    recomp::d3d::ValueResult create_query(uint32_t kind) {
        return recomp::d3d::d3d9_create_query(*value, kind);
    }
    recomp::d3d::ValueResult gl_create_query(uint32_t kind) {
        const auto result =
            gl_query_operation("CreateQuery", [kind](auto &device) { return device.create(kind); });
        return {result.status == d3d9_gl::QueryDeviceStatus::ok
                    ? gl_failure(recomp::d3d::StatusCode::Ok, {})
                    : gl_query_status("CreateQuery", result),
                result.value};
    }
    recomp::d3d::Status destroy_query(uint32_t handle) {
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer)
            deko_renderer->release_query(handle);
#endif
        return recomp::d3d::d3d9_destroy_query(*value, handle);
    }
    recomp::d3d::Status gl_destroy_query(uint32_t handle) {
        const auto result = gl_query_operation(
            "DestroyQuery", [handle](auto &device) { return device.destroy(handle); });
        return result.status == d3d9_gl::QueryDeviceStatus::ok
                   ? gl_failure(recomp::d3d::StatusCode::Ok, {})
                   : gl_query_status("DestroyQuery", result);
    }
    recomp::d3d::ValueResult query_type(uint32_t handle) const {
        return recomp::d3d::d3d9_query_type(*value, handle);
    }
    recomp::d3d::ValueResult gl_query_type(uint32_t handle) {
        const auto result =
            gl_query_operation("GetType", [handle](auto &device) { return device.type(handle); });
        return {result.status == d3d9_gl::QueryDeviceStatus::ok
                    ? gl_failure(recomp::d3d::StatusCode::Ok, {})
                    : gl_query_status("GetType", result),
                result.value};
    }
    recomp::d3d::ValueResult query_data_size(uint32_t kind) const {
        return recomp::d3d::d3d9_query_data_size(kind);
    }
    recomp::d3d::Status query_issue(uint32_t handle, uint32_t flags) {
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            const auto kind = recomp::d3d::d3d9_query_type(*value, handle);
            if (kind.status.code != recomp::d3d::StatusCode::Ok)
                return kind.status;
            std::string error;
            if (!deko_renderer->issue_query(handle, kind.value, flags, error))
                return gl_failure(recomp::d3d::StatusCode::InvalidArgument, error);
            return gl_failure(recomp::d3d::StatusCode::Ok, {});
        }
#endif
        return recomp::d3d::d3d9_query_issue(*value, handle, flags);
    }
    recomp::d3d::Status gl_query_issue(uint32_t handle, uint32_t flags) {
        const auto result = gl_query_operation(
            "Issue", [handle, flags](auto &device) { return device.issue(handle, flags); });
        return result.status == d3d9_gl::QueryDeviceStatus::ok
                   ? gl_failure(recomp::d3d::StatusCode::Ok, {})
                   : gl_query_status("Issue", result);
    }
    recomp::d3d::ValueResult query_get_data(uint32_t handle, rust::Slice<uint8_t> data,
                                            uint32_t size, uint32_t flags) {
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            if ((size != 0 && size != 4) || (flags & ~1u) || (size && data.size() < size))
                return {gl_failure(recomp::d3d::StatusCode::InvalidArgument,
                                   "invalid deko3d query data arguments"),
                        0};
            const auto kind = recomp::d3d::d3d9_query_type(*value, handle);
            if (kind.status.code != recomp::d3d::StatusCode::Ok)
                return {kind.status, 0};
            bool ready = false;
            uint32_t result = 0;
            std::string error;
            if (!deko_renderer->query_data(handle, kind.value, (flags & 1u) != 0, ready, result,
                                           error))
                return {gl_failure(recomp::d3d::StatusCode::Backend, error), 0};
            if (ready && size)
                std::memcpy(data.data(), &result, sizeof(result));
            return {gl_failure(recomp::d3d::StatusCode::Ok, {}), ready ? 1u : 0u};
        }
#endif
        return recomp::d3d::d3d9_query_get_data(*value, handle, data, size, flags);
    }
    recomp::d3d::ValueResult gl_query_get_data(uint32_t handle, rust::Slice<uint8_t> data,
                                               uint32_t size, uint32_t flags) {
        if ((size != 0 && size != 4) || (flags & ~1u) || (size && data.size() < size))
            return {
                gl_failure(recomp::d3d::StatusCode::InvalidArgument,
                           "D3D9 GL GetData accepts only a four-byte result and the FLUSH flag"),
                0};
        const auto result = gl_query_operation("GetData", [&](auto &device) {
            const auto poll = device.get_data(handle, (flags & 1u) != 0);
            d3d9_gl::QueryDeviceResult converted{poll.status, poll.ready ? 1u : 0u, poll.gl_error};
            if (poll.status == d3d9_gl::QueryDeviceStatus::ok && poll.ready && size == 4) {
                data[0] = uint8_t(poll.value);
                data[1] = uint8_t(poll.value >> 8);
                data[2] = uint8_t(poll.value >> 16);
                data[3] = uint8_t(poll.value >> 24);
            }
            return converted;
        });
        return {result.status == d3d9_gl::QueryDeviceStatus::ok
                    ? gl_failure(recomp::d3d::StatusCode::Ok, {})
                    : gl_query_status("GetData", result),
                result.value};
    }
    recomp::d3d::D3d9ResetResult reset(const recomp::d3d::D3d9ResetRequest &request) {
        auto result = recomp::d3d::d3d9_reset(*value, request);
        if (result.status.code == recomp::d3d::StatusCode::Ok) {
            native_sync_pending = false;
            native_device.clear_state_blocks();
            native_device.state() = d3d9_gl::NativeDeviceState{};
            native_device.resources().erase(d3d9_gl::native_implicit_depth_descriptor_id);
            native_device.state().set_target_size(request.present.width, request.present.height);
            native_uniform_state_valid = true;
            native_shader_state_valid = true;
            native_geometry_state_valid = true;
            native_target_state_valid = true;
#if defined(RECOMP_D3D9_DEKO3D)
            if (deko_renderer) {
                std::string error;
                const auto &p = result.present;
                if (!enable_deko_renderer(
                        p.width, p.height, p.format,
                        p.enable_auto_depth_stencil ? p.auto_depth_stencil_format : 0, error))
                    result.status = gl_failure(recomp::d3d::StatusCode::Backend, error);
            }
#endif
        }
        return result;
    }
    recomp::d3d::ValueResult test_cooperative_level() {
        return recomp::d3d::d3d9_test_cooperative_level(*value);
    }
    recomp::d3d::ValuesResult registered_resource_ids() const {
        return recomp::d3d::d3d9_registered_resource_ids(*value);
    }
    recomp::d3d::Status prepare_resource_reset(uint32_t id, const D3d9HostResource &resource);
    recomp::d3d::Status reset_ready() {
        return recomp::d3d::d3d9_reset_ready(*value);
    }
    void commit_resource_reset(uint32_t id, D3d9HostResource &resource);
    recomp::d3d::D3d9ResetResult finish_reset() {
        return recomp::d3d::d3d9_finish_reset(*value);
    }
    recomp::d3d::Status abort_reset() {
        return recomp::d3d::d3d9_abort_reset(*value);
    }
    recomp::d3d::D3d9FrameResult present(rust::Slice<const recomp::d3d::D3d9Rect> src_rect,
                                         rust::Slice<const recomp::d3d::D3d9Rect> dst_rect,
                                         bool *direct_presented = nullptr) {
        bool direct = false;
        if (direct_presented)
            *direct_presented = false;
#if defined(RECOMP_D3D9_DEKO3D)
        if (deko_renderer) {
            recomp::d3d::D3d9FrameResult frame{};
            std::string error;
            const bool ok = src_rect.empty() && dst_rect.empty() && deko_renderer->present(error);
            if (!src_rect.empty() || !dst_rect.empty())
                error = "deko3d present rectangles unsupported";
            frame.status = gl_failure(
                ok ? recomp::d3d::StatusCode::Ok : recomp::d3d::StatusCode::Backend, error);
            const auto params = effective_present();
            frame.width = params.width;
            frame.height = params.height;
            if (ok) {
                recomp::d3d::d3d9_note_gl_present(*value);
                if (direct_presented)
                    *direct_presented = true;
            }
            return frame;
        }
#endif
        if (gl_renderer_enabled()) {
            auto frame = gl_present(src_rect, dst_rect, direct);
            if (direct_presented)
                *direct_presented = direct;
            return frame;
        }
        return recomp::d3d::d3d9_present(*value, src_rect, dst_rect);
    }
    recomp::d3d::FrameHandoffResult
    present_handoff(rust::Slice<const recomp::d3d::D3d9Rect> src_rect,
                    rust::Slice<const recomp::d3d::D3d9Rect> dst_rect) {
        return recomp::d3d::d3d9_present_handoff(*value, src_rect, dst_rect);
    }
    recomp::d3d::D3d9FrameResult
    present_deferred(rust::Slice<const recomp::d3d::D3d9Rect> src_rect,
                     rust::Slice<const recomp::d3d::D3d9Rect> dst_rect) {
        return recomp::d3d::d3d9_present_deferred(*value, src_rect, dst_rect);
    }
    recomp::d3d::D3d9FrameResult present_readback() const {
        return recomp::d3d::d3d9_present_readback(*value);
    }
    void commit_present() {
        recomp::d3d::d3d9_commit_present(*value);
    }

    recomp::d3d::D3dxSurfaceReadResult d3dx_surface_read(D3d9HostResource &resource, uint32_t face,
                                                         uint32_t level,
                                                         const recomp::d3d::D3d9Rect &rect,
                                                         bool rect_present, uint32_t color_key);
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    bool d3dx_surface_share(D3d9HostResource &target, uint32_t face, uint32_t level,
                            const D3d9HostResource &source, uint32_t source_face,
                            uint32_t source_level);
#endif
    recomp::d3d::Status d3dx_surface_store(D3d9HostResource &resource, uint32_t face,
                                           uint32_t level, const recomp::d3d::D3d9Rect &rect,
                                           bool rect_present,
                                           const recomp::d3d::D3dxSurfaceData &snapshot,
                                           uint32_t filter);
    recomp::d3d::D3dxBytesResult d3dx_save_surface(D3d9HostResource &resource, uint32_t face,
                                                   uint32_t level,
                                                   const recomp::d3d::D3d9Rect &rect,
                                                   bool rect_present, uint32_t format);
    recomp::d3d::D3dxBytesResult d3dx_save_texture(D3d9HostResource &resource, uint32_t format);
    recomp::d3d::D3d9SurfaceDescriptorResult backbuffer_descriptor() const {
        return recomp::d3d::d3d9_backbuffer_descriptor(*value);
    }
    recomp::d3d::D3d9SurfaceDescriptorResult depthbuffer_descriptor() const {
        return recomp::d3d::d3d9_depthbuffer_descriptor(*value);
    }
    recomp::d3d::ValueResult number_of_swap_chains() const {
        return recomp::d3d::d3d9_number_of_swap_chains(*value);
    }
    recomp::d3d::ValueResult available_texture_mem() const {
        return recomp::d3d::d3d9_available_texture_mem(*value);
    }
    recomp::d3d::D3d9DisplayModeResult
    display_mode(const recomp::d3d::D3d9DisplayModeRequest &request) const {
        return recomp::d3d::d3d9_display_mode(*value, request);
    }
    recomp::d3d::D3d9PresentParams effective_present() const {
        return recomp::d3d::d3d9_effective_present(*value);
    }
    recomp::d3d::D3d9CapsResult caps() const {
        return recomp::d3d::d3d9_device_caps(*value);
    }
    recomp::d3d::Status set_render_state(uint32_t state, uint32_t v) {
        auto result = recomp::d3d::d3d9_set_render_state(*value, state, v);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_render_state(state, v))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult render_state(uint32_t state) const {
        return recomp::d3d::d3d9_get_render_state(*value, state);
    }
    recomp::d3d::Status set_texture_stage_state(uint32_t stage, uint32_t state, uint32_t v) {
        auto result = recomp::d3d::d3d9_set_texture_stage_state(*value, stage, state, v);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_texture_stage_state(stage, state, v))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult texture_stage_state(uint32_t stage, uint32_t state) const {
        return recomp::d3d::d3d9_get_texture_stage_state(*value, stage, state);
    }
    recomp::d3d::Status set_sampler_state(uint32_t sampler, uint32_t state, uint32_t v) {
        auto result = recomp::d3d::d3d9_set_sampler_state(*value, sampler, state, v);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_sampler_state(sampler, state, v))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult sampler_state(uint32_t sampler, uint32_t state) const {
        return recomp::d3d::d3d9_get_sampler_state(*value, sampler, state);
    }
    recomp::d3d::Status set_transform(uint32_t state, rust::Slice<const float> values) {
        auto result = recomp::d3d::d3d9_set_transform(*value, state, values);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_transform(state, values.data(), values.size()))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::FloatValuesResult transform(uint32_t state) const {
        return recomp::d3d::d3d9_get_transform(*value, state);
    }
    recomp::d3d::Status multiply_transform(uint32_t state, rust::Slice<const float> values) {
        auto result = recomp::d3d::d3d9_multiply_transform(*value, state, values);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror) {
            const auto transformed = recomp::d3d::d3d9_get_transform(*value, state);
            if (transformed.status.code != recomp::d3d::StatusCode::Ok ||
                transformed.values.size() != 16 ||
                !native_device.state().set_transform(state, transformed.values.data(),
                                                     transformed.values.size()))
                native_uniform_state_valid = false;
        }
        return result;
    }
    recomp::d3d::Status set_viewport(const recomp::d3d::Viewport &viewport) {
        auto result = recomp::d3d::d3d9_set_viewport(*value, viewport);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror) {
            const d3d9_gl::NativeViewport native{static_cast<int32_t>(viewport.x),
                                                 static_cast<int32_t>(viewport.y),
                                                 viewport.width,
                                                 viewport.height,
                                                 viewport.min_z,
                                                 viewport.max_z};
            if (!native_device.state().set_viewport(native))
                native_uniform_state_valid = false;
        }
        return result;
    }
    recomp::d3d::ViewportResult viewport() const {
        return recomp::d3d::d3d9_get_viewport(*value);
    }
    recomp::d3d::Status set_scissor(int32_t l, int32_t t, int32_t r, int32_t b) {
        auto result = recomp::d3d::d3d9_set_scissor(*value, l, t, r, b);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_scissor({l, t, r, b}))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::D3d9ScissorResult scissor() const {
        return recomp::d3d::d3d9_get_scissor(*value);
    }
    recomp::d3d::Status set_material(rust::Slice<const float> values) {
        auto result = recomp::d3d::d3d9_set_material(*value, values);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_material(values.data(), values.size()))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::FloatValuesResult material() const {
        return recomp::d3d::d3d9_get_material(*value);
    }
    recomp::d3d::Status set_light(uint32_t index, uint32_t type, rust::Slice<const float> values) {
        auto result = recomp::d3d::d3d9_set_light(*value, index, type, values);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_light(index, type, values.data(), values.size()))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::D3d9LightResult light(uint32_t index) const {
        return recomp::d3d::d3d9_get_light(*value, index);
    }
    recomp::d3d::Status set_light_enable(uint32_t index, bool enable) {
        auto result = recomp::d3d::d3d9_set_light_enable(*value, index, enable);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_light_enable(index, enable))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult light_enable(uint32_t index) const {
        return recomp::d3d::d3d9_get_light_enable(*value, index);
    }
    recomp::d3d::Status set_clip_plane(uint32_t index, rust::Slice<const float> values) {
        auto result = recomp::d3d::d3d9_set_clip_plane(*value, index, values);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_clip_plane(index, values.data(), values.size()))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::FloatValuesResult clip_plane(uint32_t index) const {
        return recomp::d3d::d3d9_get_clip_plane(*value, index);
    }
    recomp::d3d::Status set_texture(uint32_t stage, uint32_t id) {
        auto result = recomp::d3d::d3d9_set_texture(*value, stage, id);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_texture(stage, id))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult texture(uint32_t stage) const {
        return recomp::d3d::d3d9_get_texture(*value, stage);
    }
    recomp::d3d::Status set_stream_source(uint32_t stream, uint32_t buffer, uint32_t offset,
                                          uint32_t stride) {
        auto result = recomp::d3d::d3d9_set_stream_source(*value, stream, buffer, offset, stride);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror) {
            d3d9_gl::NativeStreamBinding binding;
            if (!native_device.state().get_stream_source(stream, binding)) {
                native_geometry_state_valid = false;
            } else {
                binding.resource = buffer;
                binding.offset = offset;
                binding.stride = stride;
                if (!native_device.state().set_stream_source(stream, binding))
                    native_geometry_state_valid = false;
            }
        }
        return result;
    }
    recomp::d3d::D3d9StreamResult stream_source(uint32_t stream) const {
        return recomp::d3d::d3d9_get_stream_source(*value, stream);
    }
    recomp::d3d::Status set_stream_freq(uint32_t stream, uint32_t divider) {
        auto result = recomp::d3d::d3d9_set_stream_freq(*value, stream, divider);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror) {
            if (!native_device.state().set_stream_frequency(stream, divider))
                native_geometry_state_valid = false;
        }
        return result;
    }
    recomp::d3d::ValueResult stream_freq(uint32_t stream) const {
        return recomp::d3d::d3d9_get_stream_freq(*value, stream);
    }
    recomp::d3d::Status set_indices(uint32_t id) {
        auto result = recomp::d3d::d3d9_set_indices(*value, id);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_indices(id))
            native_geometry_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult indices() const {
        return recomp::d3d::d3d9_get_indices(*value);
    }
    recomp::d3d::ValueResult create_fvf_declaration(uint32_t fvf) {
        return recomp::d3d::d3d9_create_fvf_declaration(*value, fvf);
    }
    recomp::d3d::Status set_fvf_binding(uint32_t handle, uint32_t fvf) {
        auto result = recomp::d3d::d3d9_set_fvf_binding(*value, handle, fvf);
        if (result.code != recomp::d3d::StatusCode::Ok)
            return result;
        const auto elements = recomp::d3d::d3d9_declaration_elements(*value, handle);
        std::vector<d3d9_gl::NativeVertexElement> native_elements;
        try {
            native_elements.reserve(elements.elements.size());
            for (const auto &element : elements.elements)
                native_elements.push_back({element.stream, element.offset, element.element_type,
                                           element.method, element.usage, element.usage_index});
        } catch (const std::bad_alloc &) {
            native_geometry_state_valid = false;
            return result;
        }
        if (elements.status.code != recomp::d3d::StatusCode::Ok ||
            !native_device.state().register_vertex_declaration(handle, native_elements.data(),
                                                               native_elements.size()) ||
            !native_device.state().set_fvf_declaration(handle, fvf))
            native_geometry_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult fvf() const {
        return recomp::d3d::d3d9_get_fvf(*value);
    }
    recomp::d3d::ValueResult
    create_vertex_declaration(rust::Slice<const recomp::d3d::D3d9VertexElement> elements) {
        auto result = recomp::d3d::d3d9_create_vertex_declaration(*value, elements);
        if (result.status.code != recomp::d3d::StatusCode::Ok || !result.value)
            return result;
        std::vector<d3d9_gl::NativeVertexElement> native_elements;
        try {
            native_elements.reserve(elements.size());
            for (const auto &element : elements)
                native_elements.push_back({element.stream, element.offset, element.element_type,
                                           element.method, element.usage, element.usage_index});
        } catch (const std::bad_alloc &) {
            native_geometry_state_valid = false;
            return result;
        }
        if (!native_device.state().register_vertex_declaration(result.value, native_elements.data(),
                                                               native_elements.size()))
            native_geometry_state_valid = false;
        return result;
    }
    recomp::d3d::Status destroy_declaration(uint32_t handle) {
        auto result = recomp::d3d::d3d9_destroy_declaration(*value, handle);
        if (result.code == recomp::d3d::StatusCode::Ok && handle &&
            !native_device.state().destroy_vertex_declaration(handle))
            native_geometry_state_valid = false;
        return result;
    }
    recomp::d3d::D3d9DeclarationResult declaration_elements(uint32_t handle) const {
        return recomp::d3d::d3d9_declaration_elements(*value, handle);
    }
    recomp::d3d::Status set_vertex_declaration(uint32_t handle) {
        auto result = recomp::d3d::d3d9_set_vertex_declaration(*value, handle);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_fvf_declaration(handle, 0))
            native_geometry_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult vertex_declaration() const {
        return recomp::d3d::d3d9_get_vertex_declaration(*value);
    }
    recomp::d3d::ValueResult create_shader(bool pixel, rust::Slice<const uint32_t> code) {
        auto result = recomp::d3d::d3d9_create_shader(*value, pixel, code);
        if (result.status.code == recomp::d3d::StatusCode::Ok && result.value &&
            !native_device.state().set_shader(pixel, result.value, code.data(), code.size()))
            LOGW("d3d9: native shader shadow rejected shader handle %u", result.value);
        return result;
    }
    recomp::d3d::Status destroy_shader(bool pixel, uint32_t handle) {
        const bool was_active = native_device.state().get_shader(pixel) == handle;
        auto result = recomp::d3d::d3d9_destroy_shader(*value, pixel, handle);
        if (result.code == recomp::d3d::StatusCode::Ok && handle &&
            !native_device.state().destroy_shader(pixel, handle) && was_active)
            native_shader_state_valid = false;
        return result;
    }
    recomp::d3d::Status set_shader(bool pixel, uint32_t handle) {
        auto result = recomp::d3d::d3d9_set_shader(*value, pixel, handle);
        if (result.code != recomp::d3d::StatusCode::Ok)
            return result;
        if (handle && !native_device.state().bind_shader(pixel, handle)) {
            const auto code = recomp::d3d::d3d9_shader_function(*value, pixel, handle);
            if (code.status.code != recomp::d3d::StatusCode::Ok || code.values.empty() ||
                !native_device.state().set_shader(pixel, handle, code.values.data(),
                                                  code.values.size()) ||
                !native_device.state().bind_shader(pixel, handle)) {
                native_shader_state_valid = false;
                return result;
            }
        }
        if (!handle && !native_device.state().bind_shader(pixel, 0))
            native_shader_state_valid = false;
        return result;
    }
    recomp::d3d::ValueResult shader(bool pixel) const {
        return recomp::d3d::d3d9_get_shader(*value, pixel);
    }
    recomp::d3d::ValuesResult shader_function(bool pixel, uint32_t handle) const {
        return recomp::d3d::d3d9_shader_function(*value, pixel, handle);
    }
    recomp::d3d::ValueResult shader_size(bool pixel, uint32_t handle) const {
        return recomp::d3d::d3d9_shader_size(*value, pixel, handle);
    }
    recomp::d3d::Status set_shader_constants_f(bool pixel, uint32_t start,
                                               rust::Slice<const float> values) {
        auto result = recomp::d3d::d3d9_set_shader_constants_f(*value, pixel, start, values);
        if (result.code == recomp::d3d::StatusCode::Ok && values.size() % 4 == 0) {
            const uint32_t limit = pixel ? 224u : 512u;
            const size_t count =
                start < limit ? std::min(values.size() / 4, size_t(limit - start)) : 0;
            if (count &&
                !native_device.state().set_float_constants(pixel, start, values.data(), count))
                native_uniform_state_valid = false;
        }
        return result;
    }
    recomp::d3d::FloatValuesResult shader_constants_f(bool pixel, uint32_t start,
                                                      uint32_t count) const {
        return recomp::d3d::d3d9_get_shader_constants_f(*value, pixel, start, count);
    }
    recomp::d3d::Status set_shader_constants_i(bool pixel, uint32_t start,
                                               rust::Slice<const int32_t> values) {
        auto result = recomp::d3d::d3d9_set_shader_constants_i(*value, pixel, start, values);
        if (result.code == recomp::d3d::StatusCode::Ok && values.size() % 4 == 0 &&
            !native_device.state().set_int_constants(pixel, start, values.data(),
                                                     values.size() / 4))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::ValuesResult shader_constants_i(bool pixel, uint32_t start, uint32_t count) const {
        return recomp::d3d::d3d9_get_shader_constants_i(*value, pixel, start, count);
    }
    recomp::d3d::Status set_shader_constants_b(bool pixel, uint32_t start,
                                               rust::Slice<const uint32_t> values) {
        auto result = recomp::d3d::d3d9_set_shader_constants_b(*value, pixel, start, values);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.state().set_bool_constants(pixel, start, values.data(), values.size()))
            native_uniform_state_valid = false;
        return result;
    }
    recomp::d3d::ValuesResult shader_constants_b(bool pixel, uint32_t start, uint32_t count) const {
        return recomp::d3d::d3d9_get_shader_constants_b(*value, pixel, start, count);
    }
    // The GL uniform block consumes the native CPU shadow; state-block application refreshes it.
    bool capture_gl_uniforms(uint32_t target_height, d3d9_gl::UniformSnapshot &out) const {
        return native_uniform_state_valid &&
               d3d9_gl::capture_uniforms(native_device.draw_view(), target_height, out);
    }

    recomp::d3d::ValueResult create_state_block(uint32_t type) {
        flush_native_state();
        auto result = recomp::d3d::d3d9_create_state_block(*value, type);
        if (result.status.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.create_state_block(result.value, type)) {
            native_uniform_state_valid = false;
            native_geometry_state_valid = false;
        }
        return result;
    }
    recomp::d3d::Status begin_state_block() {
        flush_native_state();
        auto result = recomp::d3d::d3d9_begin_state_block(*value);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.begin_state_block()) {
            native_uniform_state_valid = false;
            native_geometry_state_valid = false;
        }
        return result;
    }
    recomp::d3d::ValueResult end_state_block() {
        flush_native_state();
        auto result = recomp::d3d::d3d9_end_state_block(*value);
        if (result.status.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.end_state_block(result.value)) {
            native_uniform_state_valid = false;
            native_geometry_state_valid = false;
        }
        return result;
    }
    recomp::d3d::Status capture_state_block(uint32_t handle) {
        flush_native_state();
        auto result = recomp::d3d::d3d9_capture_state_block(*value, handle);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.capture_state_block(handle)) {
            native_uniform_state_valid = false;
            native_geometry_state_valid = false;
        }
        return result;
    }
    recomp::d3d::Status apply_state_block(uint32_t handle) {
        flush_native_state();
        auto result = recomp::d3d::d3d9_apply_state_block(*value, handle);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror) {
            if (!native_device.apply_state_block(handle)) {
                native_uniform_state_valid = false;
                native_geometry_state_valid = false;
            }
            sync_native_state_from_bridge();
        }
        return result;
    }
    recomp::d3d::Status destroy_state_block(uint32_t handle) {
        auto result = recomp::d3d::d3d9_destroy_state_block(*value, handle);
        if (result.code == recomp::d3d::StatusCode::Ok && native_mirror &&
            !native_device.destroy_state_block(handle)) {
            native_uniform_state_valid = false;
            native_geometry_state_valid = false;
        }
        return result;
    }
    recomp::d3d::D3d9BlockBindingsResult state_block_bindings(uint32_t handle) const {
        return recomp::d3d::d3d9_state_block_bindings(*value, handle);
    }
    recomp::d3d::D3d9BindingSnapshot current_bindings() const {
        return recomp::d3d::d3d9_current_bindings(*value);
    }

    // Effect passes rewrite the state several times between two draws and mostly
    // undo it again, so the copy is brought up to date when something reads it.
    void sync_native_state_from_bridge() {
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
        static const bool deferred = [] {
            const char *value = os_getenv("RECOMP_D3D9_DEFERRED_SYNC");
            return !value || value[0] != '0';
        }();
        native_sync_pending = true;
        if (!deferred || native_device.state().recording_state_block())
            flush_native_state();
#else
        native_uniform_state_valid = sync_native_uniform_state_from_bridge();
        native_shader_state_valid = sync_native_shader_state_from_bridge();
        native_geometry_state_valid = sync_native_geometry_state_from_bridge();
#endif
    }
    void flush_native_state() {
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
        if (!native_sync_pending)
            return;
        native_sync_pending = false;
        if (!native_mirror)
            return;
        recomp::d3d::d3d9_native_sync_state(*value, native_device);
        native_uniform_state_valid = true;
        native_shader_state_valid = true;
        native_geometry_state_valid = true;
#endif
    }

    bool sync_native_shader_state_from_bridge() {
        for (const bool pixel : {false, true}) {
            const auto active = recomp::d3d::d3d9_get_shader(*value, pixel);
            if (active.status.code != recomp::d3d::StatusCode::Ok)
                return false;
            if (!active.value) {
                if (!native_device.state().bind_shader(pixel, 0))
                    return false;
                continue;
            }
            const auto code = recomp::d3d::d3d9_shader_function(*value, pixel, active.value);
            if (code.status.code != recomp::d3d::StatusCode::Ok || code.values.empty() ||
                !native_device.state().set_shader(pixel, active.value, code.values.data(),
                                                  code.values.size()) ||
                !native_device.state().bind_shader(pixel, active.value))
                return false;
        }
        return true;
    }

    bool sync_native_geometry_state_from_bridge() {
        for (uint32_t stream = 0; stream < 16; ++stream) {
            const auto binding = recomp::d3d::d3d9_get_stream_source(*value, stream);
            const auto frequency = recomp::d3d::d3d9_get_stream_freq(*value, stream);
            if (binding.status.code != recomp::d3d::StatusCode::Ok ||
                frequency.status.code != recomp::d3d::StatusCode::Ok ||
                !native_device.state().set_stream_source(
                    stream, {binding.buffer, binding.offset, binding.stride, frequency.value}))
                return false;
        }
        const auto indices = recomp::d3d::d3d9_get_indices(*value);
        const auto declaration = recomp::d3d::d3d9_get_vertex_declaration(*value);
        const auto fvf = recomp::d3d::d3d9_get_fvf(*value);
        if (indices.status.code != recomp::d3d::StatusCode::Ok ||
            declaration.status.code != recomp::d3d::StatusCode::Ok ||
            fvf.status.code != recomp::d3d::StatusCode::Ok ||
            !native_device.state().set_indices(indices.value))
            return false;
        if (declaration.value) {
            const auto elements = recomp::d3d::d3d9_declaration_elements(*value, declaration.value);
            if (elements.status.code != recomp::d3d::StatusCode::Ok || elements.elements.empty())
                return false;
            std::vector<d3d9_gl::NativeVertexElement> native_elements;
            try {
                native_elements.reserve(elements.elements.size());
                for (const auto &element : elements.elements)
                    native_elements.push_back({element.stream, element.offset, element.element_type,
                                               element.method, element.usage, element.usage_index});
            } catch (const std::bad_alloc &) {
                return false;
            }
            if (!native_device.state().register_vertex_declaration(
                    declaration.value, native_elements.data(), native_elements.size()))
                return false;
        }
        return native_device.state().set_fvf_declaration(declaration.value, fvf.value);
    }

    bool sync_native_uniform_state_from_bridge() {
        const auto viewport_result = recomp::d3d::d3d9_get_viewport(*value);
        if (viewport_result.status.code != recomp::d3d::StatusCode::Ok)
            return false;
        const auto &viewport = viewport_result.viewport;
        if (!native_device.state().set_viewport({static_cast<int32_t>(viewport.x),
                                                 static_cast<int32_t>(viewport.y), viewport.width,
                                                 viewport.height, viewport.min_z, viewport.max_z}))
            return false;

        const auto scissor_result = recomp::d3d::d3d9_get_scissor(*value);
        if (scissor_result.status.code != recomp::d3d::StatusCode::Ok ||
            !native_device.state().set_scissor({scissor_result.left, scissor_result.top,
                                                scissor_result.right, scissor_result.bottom}))
            return false;

        constexpr uint32_t render_states[] = {
            7,   8,   9,   14,  15,  16,  19,  20,  22,  23,  24,  25,  26,  27,  28,
            48,  52,  53,  54,  55,  56,  57,  58,  59,  136, 152, 154, 156, 157, 162,
            163, 167, 168, 170, 171, 174, 175, 176, 178, 179, 180, 181, 183, 184, 185,
            186, 187, 188, 189, 190, 191, 192, 193, 194, 195, 206, 207, 208, 209,
        };
        for (const uint32_t state : render_states) {
            const auto result = recomp::d3d::d3d9_get_render_state(*value, state);
            if (result.status.code != recomp::d3d::StatusCode::Ok ||
                !native_device.state().set_render_state(state, result.value))
                return false;
        }
        for (const auto range : {std::pair<uint32_t, uint32_t>{128, 135}, {198, 205}}) {
            for (uint32_t state = range.first; state <= range.second; ++state) {
                const auto result = recomp::d3d::d3d9_get_render_state(*value, state);
                if (result.status.code != recomp::d3d::StatusCode::Ok ||
                    !native_device.state().set_render_state(state, result.value))
                    return false;
            }
        }
        std::vector<uint32_t> sampler_stages(16);
        for (uint32_t stage = 0; stage < 16; ++stage)
            sampler_stages[stage] = stage;
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
        for (uint32_t index = 0; index < d3d9_gl::native_vertex_sampler_count; ++index)
            sampler_stages.push_back(d3d9_gl::native_vertex_sampler_stage + index);
#endif
        for (const uint32_t stage : sampler_stages) {
            const auto texture = recomp::d3d::d3d9_get_texture(*value, stage);
            if (texture.status.code != recomp::d3d::StatusCode::Ok ||
                !native_device.state().set_texture(stage, texture.value))
                return false;
            for (uint32_t state = 1; state <= 13; ++state) {
                const auto result = recomp::d3d::d3d9_get_sampler_state(*value, stage, state);
                if (result.status.code != recomp::d3d::StatusCode::Ok ||
                    !native_device.state().set_sampler_state(stage, state, result.value))
                    return false;
            }
        }
        const auto sync_float = [&](bool pixel, uint32_t count) {
            const auto result = recomp::d3d::d3d9_get_shader_constants_f(*value, pixel, 0, count);
            const uint32_t native_count = pixel ? 224u : 256u;
            return result.status.code == recomp::d3d::StatusCode::Ok &&
                   result.values.size() == size_t(count) * 4 &&
                   native_device.state().set_float_constants(pixel, 0, result.values.data(),
                                                             native_count);
        };
        const auto sync_integer = [&](bool pixel) {
            const auto result = recomp::d3d::d3d9_get_shader_constants_i(*value, pixel, 0, 16);
            if (result.status.code != recomp::d3d::StatusCode::Ok || result.values.size() != 64)
                return false;
            std::array<int32_t, 64> values{};
            std::transform(result.values.begin(), result.values.end(), values.begin(),
                           [](uint32_t value) { return static_cast<int32_t>(value); });
            return native_device.state().set_int_constants(pixel, 0, values.data(), 16);
        };
        const auto sync_bool = [&](bool pixel) {
            const auto result = recomp::d3d::d3d9_get_shader_constants_b(*value, pixel, 0, 16);
            return result.status.code == recomp::d3d::StatusCode::Ok &&
                   result.values.size() == 16 &&
                   native_device.state().set_bool_constants(pixel, 0, result.values.data(), 16);
        };
        return sync_float(false, 512) && sync_float(true, 224) && sync_integer(false) &&
               sync_integer(true) && sync_bool(false) && sync_bool(true);
    }

    std::unordered_map<uint32_t, uint32_t> shader_views;
    std::unordered_map<uint32_t, uint32_t> decl_views;
    std::set<uint32_t> fvf_decls;
    std::unordered_map<uint32_t, uint32_t> block_views;
    std::array<uint32_t, kD3d9BindingSlots> live_bindings{};
    std::array<uint32_t, kD3d9BindingSlots> recording_bindings{};
    bool recording_block = false;
    std::map<uint32_t, std::set<uint32_t>> block_refs;
};

struct D3dxConstantTableHost {
    rust::Box<recomp::d3d::D3dxConstantTable> value;

    D3dxConstantTableHost() : value(recomp::d3d::new_d3dx_constant_table()) {}
};

struct D3dxEffectPoolHost {
    rust::Box<recomp::d3d::D3dxEffectPool> value;
    std::set<uint32_t> texture_refs;

    D3dxEffectPoolHost() : value(recomp::d3d::new_d3dx_effect_pool()) {}
};

struct D3dxEffectHost {
    rust::Box<recomp::d3d::D3dxEffect> value;
    uint32_t device_id = 0;
    uint32_t pool_obj = 0;
    uint32_t state_manager = 0;
    bool restores_state = false;
    std::set<uint32_t> texture_refs;
    std::set<uint32_t> saved_refs;
    std::set<uint32_t> published_shaders;
    std::map<uint32_t, uint32_t> handle_tokens;
    std::unordered_map<uint32_t, uint32_t> handle_reverse;
    // Recently used entries of handle_reverse.
    std::array<std::pair<uint32_t, uint32_t>, 64> recent_handles{};
    std::map<std::string, uint32_t> strings;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> pass_shaders;
    uint32_t dispatch_scratch = 0;
    uint32_t dispatch_scratch_size = 0;

    D3dxEffectHost() : value(recomp::d3d::new_d3dx_effect()) {}
};

struct D3d9Staging {
    uint32_t addr = 0;
    uint32_t size = 0;
    uint32_t pitch = 0;
    uint32_t slice_pitch = 0;
};

struct D3d9HostResource {
    uint32_t native_buffer_guest_base = 0;
    uint32_t native_buffer_guest_size = 0;
    bool native_buffer_guest_base_valid = false;
    bool native_buffer_lock_writable = false;

    struct NativeShadowEntry {
        std::optional<d3d9_gl::NativeD3d9ResourceView> view;
        std::map<uint64_t, uint64_t> texture_generations;
        bool buffer_dirty = true;
        bool texture_dirty = true;
        bool lod_valid = true;
    };

    rust::Box<recomp::d3d::D3d9Resource> value;
    std::map<uint64_t, D3d9Staging> staging;
    d3d9_gl::NativeGuestBuffer native_guest_buffer;
    std::optional<rust::Box<recomp::d3d::GuestBuffer>> guest_buffer;
    std::optional<rust::Box<recomp::d3d::GuestTexture>> guest_texture;
    std::optional<d3d9_gl::NativeResourceDescriptor> native_descriptor;
    mutable d3d9_gl::CpuShadowResources *native_shadow_resources = nullptr;
    mutable std::map<uint32_t, NativeShadowEntry> native_shadow_entries;

    D3d9HostResource() : value(recomp::d3d::new_d3d9_resource()) {}

    recomp::d3d::Status create_buffer(const D3d9HostDevice &device,
                                      const recomp::d3d::D3d9BufferRequest &request) {
        auto status = recomp::d3d::d3d9_create_buffer(*device.value, *value, request);
        if (status.code == recomp::d3d::StatusCode::Ok) {
            guest_buffer.emplace(recomp::d3d::new_guest_buffer());
            native_descriptor = d3d9_gl::make_native_buffer_descriptor(
                request.kind == recomp::d3d::D3d9BufferKind::Index
                    ? d3d9_gl::NativeResourceKind::index_buffer
                    : d3d9_gl::NativeResourceKind::vertex_buffer,
                request.size, request.format, request.usage, request.pool);
        }
        return status;
    }

    recomp::d3d::D3d9TextureCreateResult
    create_texture(const D3d9HostDevice &device, const recomp::d3d::D3d9TextureRequest &request) {
        auto result = recomp::d3d::d3d9_create_texture(*device.value, *value, request);
        if (result.status.code == recomp::d3d::StatusCode::Ok) {
            d3d9_gl::NativeResourceKind native_kind = d3d9_gl::NativeResourceKind::texture_2d;
            switch (request.kind) {
            case recomp::d3d::D3d9TextureKind::Texture2D:
                break;
            case recomp::d3d::D3d9TextureKind::Cube:
                native_kind = d3d9_gl::NativeResourceKind::cube;
                break;
            case recomp::d3d::D3d9TextureKind::Volume:
                native_kind = d3d9_gl::NativeResourceKind::volume;
                break;
            }
            native_descriptor = d3d9_gl::make_native_texture_descriptor(
                native_kind, request.width, request.height, request.depth, request.levels,
                request.format, request.usage, request.pool);
        }
        return result;
    }

    recomp::d3d::D3dxCreateResult create_d3dx_texture(const D3d9HostDevice &device,
                                                      const recomp::d3d::D3dxCreateRequest &request,
                                                      rust::Slice<const uint8_t> bytes) {
        // D3DX result.info describes the decoded source image, which can differ
        // from the created resource after request size/format/mip conversion.
        // Keep descriptor lookup as a fallback for this uncommon creation path.
        return recomp::d3d::d3d9_d3dx_create_texture(*device.value, *value, request, bytes);
    }

    recomp::d3d::Status create_surface(const D3d9HostDevice &device,
                                       const recomp::d3d::D3d9SurfaceRequest &request) {
        const auto result = recomp::d3d::d3d9_create_surface(*device.value, *value, request);
        if (result.code == recomp::d3d::StatusCode::Ok) {
            native_descriptor = d3d9_gl::make_native_surface_descriptor(
                request.width, request.height, request.format, request.usage, request.pool,
                request.multisample_type);
        }
        return result;
    }

    recomp::d3d::ValueResult resource_type() const {
        return recomp::d3d::d3d9_resource_type(*value);
    }

    recomp::d3d::D3d9BufferDescriptorResult buffer_descriptor() const {
        return recomp::d3d::d3d9_buffer_descriptor(*value);
    }

    bool initialize_native_shadow(d3d9_gl::CpuShadowResources &resources, uint32_t id) const {
        d3d9_gl::NativeResourceDescriptor native{};
        if (native_descriptor) {
            native = *native_descriptor;
        } else {
            const auto buffer = buffer_descriptor();
            if (buffer.status.code == recomp::d3d::StatusCode::Ok) {
                native.kind = buffer.descriptor.kind == recomp::d3d::D3d9BufferKind::Index
                                  ? d3d9_gl::NativeResourceKind::index_buffer
                                  : d3d9_gl::NativeResourceKind::vertex_buffer;
                native.byte_size = buffer.descriptor.size;
                native.format = buffer.descriptor.format;
                native.usage = buffer.descriptor.usage;
                native.pool = buffer.descriptor.pool;
            } else {
                const auto texture = texture_descriptor();
                if (texture.status.code == recomp::d3d::StatusCode::Ok) {
                    switch (texture.descriptor.resource_type) {
                    case 3:
                        native.kind = d3d9_gl::NativeResourceKind::texture_2d;
                        break;
                    case 4:
                        native.kind = d3d9_gl::NativeResourceKind::volume;
                        break;
                    case 5:
                        native.kind = d3d9_gl::NativeResourceKind::cube;
                        break;
                    default:
                        return true;
                    }
                    native.width = texture.descriptor.width;
                    native.height = texture.descriptor.height;
                    native.depth = texture.descriptor.depth;
                    native.levels = texture.descriptor.levels;
                    native.format = texture.descriptor.format;
                    native.usage = texture.descriptor.usage;
                    native.pool = texture.descriptor.pool;
                } else {
                    const auto surface = surface_descriptor();
                    if (surface.status.code != recomp::d3d::StatusCode::Ok)
                        return true;
                    native.kind = d3d9_gl::NativeResourceKind::surface;
                    native.width = surface.descriptor.width;
                    native.height = surface.descriptor.height;
                    native.depth = 1;
                    native.levels = 1;
                    native.format = surface.descriptor.format;
                    native.usage = surface.descriptor.usage;
                    native.pool = surface.descriptor.pool;
                    native.multisample_type = surface.descriptor.multisample_type;
                }
            }
        }
        if (!id || (resources.contains(id) && !resources.erase(id)) ||
            !resources.create(id, native))
            return false;
        native_shadow_resources = &resources;
        native_shadow_entries.erase(id);
        auto &entry = native_shadow_entries[id];
        entry.view.emplace(resources, id);
        d3d9_native_shadow_epoch.fetch_add(1, std::memory_order_relaxed);
        // Render-target/depth-stencil/surface contents live on the GPU unless
        // a CPU write explicitly marks the shadow dirty.
        entry.texture_dirty =
            !native_descriptor ||
            ((native.usage & 3u) == 0 && native.kind != d3d9_gl::NativeResourceKind::surface);
        if (native.kind == d3d9_gl::NativeResourceKind::texture_2d ||
            native.kind == d3d9_gl::NativeResourceKind::cube ||
            native.kind == d3d9_gl::NativeResourceKind::volume) {
            uint32_t lod = 0;
            bool lod_valid = true;
            if (!native_descriptor) {
                const auto current_lod = recomp::d3d::d3d9_lod(*value);
                lod_valid = current_lod.status.code == recomp::d3d::StatusCode::Ok;
                if (lod_valid)
                    lod = current_lod.value;
            }
            uint32_t previous = 0;
            if (!lod_valid || !resources.set_texture_lod(id, lod, previous)) {
                entry.lod_valid = false;
                LOGW("d3d9: could not initialize native texture LOD shadow for resource %u", id);
            }
        }
        return true;
    }

    bool refresh_native_shadows(d3d9_gl::CpuShadowResources &resources, uint32_t id) const {
        if (native_shadow_resources && native_shadow_resources != &resources)
            return false;
        std::vector<uint32_t> ids;
        try {
            ids.reserve(native_shadow_entries.size() + 1);
            for (const auto &entry : native_shadow_entries)
                ids.push_back(entry.first);
            if (std::find(ids.begin(), ids.end(), id) == ids.end())
                ids.push_back(id);
        } catch (const std::bad_alloc &) {
            return false;
        }
        for (const uint32_t resource_id : ids)
            if (!initialize_native_shadow(resources, resource_id))
                return false;
        return true;
    }

    void forget_native_shadow(uint32_t id) const {
        native_shadow_entries.erase(id);
        if (native_shadow_entries.empty())
            native_shadow_resources = nullptr;
    }

    void mark_native_buffer_shadow_dirty() const {
        d3d9_native_buffer_shadow_epoch.fetch_add(1, std::memory_order_relaxed);
        for (auto &[id, entry] : native_shadow_entries) {
            (void)id;
            entry.buffer_dirty = true;
        }
    }

    void mark_native_buffer_shadow_clean(uint32_t id) const {
        const auto entry = native_shadow_entries.find(id);
        d3d9_gl::NativeResourceDescriptor descriptor;
        if (!native_shadow_resources || entry == native_shadow_entries.end() ||
            !entry->second.view || !native_shadow_resources->descriptor(id, descriptor) ||
            (descriptor.kind != d3d9_gl::NativeResourceKind::vertex_buffer &&
             descriptor.kind != d3d9_gl::NativeResourceKind::index_buffer) ||
            !native_shadow_resources->buffer_snapshot(id))
            return;
        if (native_shadow_entries.size() > 1)
            d3d9_native_buffer_shadow_epoch.fetch_add(1, std::memory_order_relaxed);
        for (auto &[resource_id, resource_entry] : native_shadow_entries)
            resource_entry.buffer_dirty = resource_id != id;
    }

    bool write_native_buffer_shadow(uint32_t id, const uint8_t *bytes, size_t size) const {
        auto entry = native_shadow_entries.find(id);
        d3d9_gl::NativeResourceDescriptor descriptor;
        if (!native_shadow_resources || entry == native_shadow_entries.end() ||
            !entry->second.view || !bytes || !size ||
            !native_shadow_resources->descriptor(id, descriptor) ||
            (descriptor.kind != d3d9_gl::NativeResourceKind::vertex_buffer &&
             descriptor.kind != d3d9_gl::NativeResourceKind::index_buffer) ||
            descriptor.byte_size != size ||
            !native_shadow_resources->update_buffer(id, 0, bytes, size))
            return false;
        mark_native_buffer_shadow_clean(id);
        return true;
    }

    void mark_native_texture_shadow_dirty() const {
        d3d9_native_texture_shadow_epoch.fetch_add(1, std::memory_order_relaxed);
        for (auto &[id, entry] : native_shadow_entries) {
            (void)id;
            entry.texture_dirty = true;
            entry.texture_generations.clear();
        }
    }

    bool write_native_texture_shadow(uint32_t id, uint32_t face, uint32_t level, uint32_t pitch,
                                     uint32_t slice_pitch, const uint8_t *bytes,
                                     size_t size) const {
        auto entry = native_shadow_entries.find(id);
        if (!native_shadow_resources || entry == native_shadow_entries.end() ||
            !entry->second.view || !pitch || !slice_pitch || !bytes || !size)
            return false;
        const auto shape = entry->second.view->texture_level_descriptor(face, level);
        if (shape.status.code != d3d9_gl::NativeStatusCode::Ok || !shape.descriptor.width ||
            !shape.descriptor.height || !shape.descriptor.depth)
            return false;
        const d3d9_gl::NativeSubresourceDescriptor subresource{face,
                                                               level,
                                                               shape.descriptor.width,
                                                               shape.descriptor.height,
                                                               shape.descriptor.depth,
                                                               pitch,
                                                               slice_pitch};
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
        // The unlock already merged the locked region into the full level.
        (void)size;
        if (!native_shadow_resources->write_subresource(
                id, subresource, recomp::d3d::d3d9_level_shared_bytes(*value, face, level)))
            return false;
#else
        if (!native_shadow_resources->write_subresource(id, subresource, bytes, size))
            return false;
#endif
        // Other levels may still wait for their first synchronization, so a
        // pending dirty state must survive the update of a single level.
        entry->second.texture_generations.clear();
        return true;
    }

    rust::Slice<const uint8_t> buffer_bytes() const {
        return recomp::d3d::d3d9_buffer_bytes(*value);
    }

    recomp::d3d::D3d9TextureDescriptorResult texture_descriptor() const {
        return recomp::d3d::d3d9_texture_descriptor(*value);
    }

    recomp::d3d::D3d9SurfaceDescriptorResult surface_descriptor() const {
        return recomp::d3d::d3d9_surface_descriptor(*value);
    }

    recomp::d3d::D3d9LevelDescriptorResult texture_level_descriptor(uint32_t face,
                                                                    uint32_t level) const {
        return recomp::d3d::d3d9_texture_level_descriptor(*value, face, level);
    }

    recomp::d3d::D3d9LevelDescriptorResult texture_volume_descriptor(uint32_t level) const {
        return recomp::d3d::d3d9_texture_volume_descriptor(*value, level);
    }

    recomp::d3d::D3d9LevelLockResult
    level_lock_prepare(const recomp::d3d::D3d9LevelLockRequest &request) {
        return recomp::d3d::d3d9_level_lock_prepare(*value, request);
    }

    recomp::d3d::D3d9LevelLockResult
    level_lock_commit(const recomp::d3d::D3d9LevelLockRequest &request) {
        return recomp::d3d::d3d9_level_lock_commit(*value, request);
    }

    d3d9_gl::TextureSnapshotResult resolve_gl_texture(d3d9_gl::TextureSnapshotCache &cache,
                                                      uint32_t id) {
        using SnapshotStatus = d3d9_gl::TextureSnapshotStatus;
        auto entry = native_shadow_entries.find(id);
        if (!native_shadow_resources || entry == native_shadow_entries.end() || !entry->second.view)
            return {SnapshotStatus::readback_failed};
        // A render target starts out clean, so one that is sampled before its
        // first draw has no shadow yet.
        if (entry->second.texture_dirty ||
            entry->second.view->cpu_texture_snapshot_face_level(0, 0).status.code !=
                d3d9_gl::NativeStatusCode::Ok) {
            const auto texture = texture_descriptor();
            if (texture.status.code != recomp::d3d::StatusCode::Ok)
                return {SnapshotStatus::invalid_resource};
            const auto &descriptor = texture.descriptor;
            const uint32_t faces = descriptor.resource_type == 5 ? 6u : 1u;
            if ((descriptor.resource_type == 3 || descriptor.resource_type == 4 ||
                 descriptor.resource_type == 5) &&
                descriptor.levels > 0) {
                for (uint32_t face = 0; face < faces; ++face) {
                    for (uint32_t level = 0; level < descriptor.levels; ++level) {
                        const auto status =
                            recomp::d3d::d3d9_readback_level_if_stale(*value, face, level);
                        if (status.code != recomp::d3d::StatusCode::Ok)
                            return {SnapshotStatus::readback_failed, 0,
                                    static_cast<uint32_t>(status.code), level};
                    }
                }
            }
            if (!sync_native_texture_shadow(id, entry->second))
                return {SnapshotStatus::readback_failed};
            entry->second.texture_dirty = false;
        }
        return cache.resolve(id, *entry->second.view);
    }

    const d3d9_gl::NativeD3d9ResourceView *native_resource_view(uint32_t id) const {
        const auto entry = native_shadow_entries.find(id);
        if (!native_shadow_resources || entry == native_shadow_entries.end() || !entry->second.view)
            return nullptr;
        return &*entry->second.view;
    }

    const d3d9_gl::NativeD3d9ResourceView *native_buffer_view(uint32_t id) const {
        auto entry = native_shadow_entries.find(id);
        if (!native_shadow_resources || entry == native_shadow_entries.end() || !entry->second.view)
            return nullptr;
        if (entry->second.buffer_dirty) {
            const auto descriptor = buffer_descriptor();
            if (descriptor.status.code != recomp::d3d::StatusCode::Ok)
                return nullptr;
            const auto bytes = buffer_bytes();
            if (bytes.size() != descriptor.descriptor.size ||
                !native_shadow_resources->update_buffer(id, 0, bytes.data(), bytes.size()))
                return nullptr;
            entry->second.buffer_dirty = false;
        }
        return &*entry->second.view;
    }

    const d3d9_gl::NativeD3d9ResourceView *native_texture_view(uint32_t id) const {
        auto entry = native_shadow_entries.find(id);
        if (!native_shadow_resources || entry == native_shadow_entries.end() ||
            !entry->second.view || !entry->second.lod_valid)
            return nullptr;
        d3d9_gl::NativeResourceDescriptor descriptor;
        if (!native_shadow_resources->descriptor(id, descriptor) ||
            descriptor.kind == d3d9_gl::NativeResourceKind::vertex_buffer ||
            descriptor.kind == d3d9_gl::NativeResourceKind::index_buffer ||
            descriptor.kind == d3d9_gl::NativeResourceKind::surface)
            return nullptr;
        return &*entry->second.view;
    }

    bool sync_native_texture_if_dirty(uint32_t id) const {
        auto entry = native_shadow_entries.find(id);
        if (!native_shadow_resources || entry == native_shadow_entries.end() || !entry->second.view)
            return true;
        if (!entry->second.texture_dirty)
            return true;
        d3d9_gl::NativeResourceDescriptor descriptor;
        if (!native_shadow_resources->descriptor(id, descriptor) ||
            descriptor.kind == d3d9_gl::NativeResourceKind::vertex_buffer ||
            descriptor.kind == d3d9_gl::NativeResourceKind::index_buffer ||
            descriptor.kind == d3d9_gl::NativeResourceKind::surface)
            return true;
        if (!sync_native_texture_shadow(id, entry->second))
            return false;
        entry->second.texture_dirty = false;
        return true;
    }

    bool sync_native_texture_shadow(uint32_t id, NativeShadowEntry &entry) const {
        if (!native_shadow_resources || !entry.view)
            return false;
        const auto texture = texture_descriptor();
        if (texture.status.code != recomp::d3d::StatusCode::Ok)
            return false;
        const uint32_t faces = texture.descriptor.resource_type == 5 ? 6u : 1u;
        for (uint32_t face = 0; face < faces; ++face) {
            for (uint32_t level = 0; level < texture.descriptor.levels; ++level) {
                const auto cpu = texture.descriptor.resource_type == 4
                                     ? cpu_texture_snapshot_level(level)
                                     : cpu_texture_snapshot_face_level(face, level);
                if (cpu.status.code != recomp::d3d::StatusCode::Ok || !cpu.pitch || !cpu.size)
                    return false;
                const uint64_t key = (uint64_t(face) << 32) | level;
                const auto previous = entry.texture_generations.find(key);
                if (previous != entry.texture_generations.end() &&
                    previous->second == cpu.generation)
                    continue;
                const auto shape = texture.descriptor.resource_type == 4
                                       ? texture_volume_descriptor(level)
                                       : texture_level_descriptor(face, level);
                const auto bytes = level_bytes(face, level);
                if (shape.status.code != recomp::d3d::StatusCode::Ok || bytes.size() != cpu.size ||
                    !shape.descriptor.depth || cpu.size % shape.descriptor.depth != 0)
                    return false;
                const d3d9_gl::NativeSubresourceDescriptor subresource{
                    face,
                    level,
                    shape.descriptor.width,
                    shape.descriptor.height,
                    shape.descriptor.depth,
                    cpu.pitch,
                    cpu.size / shape.descriptor.depth,
                };
                const auto existing = native_shadow_resources->texture_snapshot(id, face, level);
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
                const auto shared = recomp::d3d::d3d9_level_shared_bytes(*value, face, level);
                if (existing && existing.bytes == shared) {
                    entry.texture_generations[key] = cpu.generation;
                    continue;
                }
#endif
                if (existing && existing.bytes && existing.bytes->size() == bytes.size() &&
                    existing.subresource.width == subresource.width &&
                    existing.subresource.height == subresource.height &&
                    existing.subresource.depth == subresource.depth &&
                    existing.subresource.row_pitch == subresource.row_pitch &&
                    existing.subresource.slice_pitch == subresource.slice_pitch &&
                    std::memcmp(existing.bytes->data(), bytes.data(), bytes.size()) == 0) {
                    entry.texture_generations[key] = cpu.generation;
                    continue;
                }
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
                if (!native_shadow_resources->write_subresource(id, subresource, shared))
#else
                if (!native_shadow_resources->write_subresource(id, subresource, bytes.data(),
                                                                bytes.size()))
#endif
                    return false;
                entry.texture_generations[key] = cpu.generation;
            }
        }
        return true;
    }

    recomp::d3d::D3d9CpuTextureLevelResult cpu_texture_snapshot_level(uint32_t level) const {
        return recomp::d3d::d3d9_cpu_texture_snapshot_level(*value, level);
    }

    recomp::d3d::D3d9CpuTextureLevelResult cpu_texture_snapshot_face_level(uint32_t face,
                                                                           uint32_t level) const {
        return recomp::d3d::d3d9_cpu_texture_snapshot_face_level(*value, face, level);
    }

    rust::Slice<const uint8_t> level_bytes(uint32_t face, uint32_t level) const {
        return recomp::d3d::d3d9_level_bytes(*value, face, level);
    }

    recomp::d3d::D3d9BufferUnlockResult level_unlock(uint32_t face, uint32_t level,
                                                     rust::Slice<const uint8_t> bytes) {
        const auto result = recomp::d3d::d3d9_level_unlock(*value, face, level, bytes);
        if (result.status.code == recomp::d3d::StatusCode::Ok)
            mark_native_texture_shadow_dirty();
        return result;
    }

    recomp::d3d::ValueResult set_priority(uint32_t priority) {
        return recomp::d3d::d3d9_set_priority(*value, priority);
    }
    recomp::d3d::ValueResult priority() const {
        return recomp::d3d::d3d9_priority(*value);
    }
    recomp::d3d::ValueResult set_lod(uint32_t lod) {
        auto result = recomp::d3d::d3d9_set_lod(*value, lod);
        if (result.status.code == recomp::d3d::StatusCode::Ok && native_shadow_resources) {
            for (auto &[id, entry] : native_shadow_entries) {
                d3d9_gl::NativeResourceDescriptor descriptor;
                uint32_t previous = 0;
                if (native_shadow_resources->descriptor(id, descriptor) &&
                    descriptor.kind != d3d9_gl::NativeResourceKind::surface &&
                    descriptor.kind != d3d9_gl::NativeResourceKind::vertex_buffer &&
                    descriptor.kind != d3d9_gl::NativeResourceKind::index_buffer &&
                    !native_shadow_resources->set_texture_lod(id, lod, previous)) {
                    entry.lod_valid = false;
                    LOGW("d3d9: native texture LOD shadow update failed for resource %u", id);
                }
            }
        }
        return result;
    }
    recomp::d3d::ValueResult lod() const {
        return recomp::d3d::d3d9_lod(*value);
    }
    recomp::d3d::Status set_private_data(uint32_t view, rust::Slice<const uint8_t> guid,
                                         rust::Slice<const uint8_t> data, uint32_t flags) {
        return recomp::d3d::d3d9_set_private_data(*value, view, guid, data, flags);
    }
    recomp::d3d::D3d9PrivateDataResult get_private_data(uint32_t view,
                                                        rust::Slice<const uint8_t> guid) const {
        return recomp::d3d::d3d9_get_private_data(*value, view, guid);
    }
    recomp::d3d::Status free_private_data(uint32_t view, rust::Slice<const uint8_t> guid) {
        return recomp::d3d::d3d9_free_private_data(*value, view, guid);
    }
    recomp::d3d::Status add_dirty_rect(uint32_t face, uint32_t level, bool full_region,
                                       const recomp::d3d::D3d9LockRect &rect) {
        return recomp::d3d::d3d9_add_dirty_rect(*value, face, level, full_region, rect);
    }
    recomp::d3d::Status add_dirty_box(uint32_t level, bool full_region,
                                      const recomp::d3d::D3d9LockBox &bounds) {
        return recomp::d3d::d3d9_add_dirty_box(*value, level, full_region, bounds);
    }
    recomp::d3d::Status preload() {
        return recomp::d3d::d3d9_preload(*value);
    }
    recomp::d3d::Status set_autogen_filter(uint32_t filter) {
        return recomp::d3d::d3d9_set_autogen_filter(*value, filter);
    }
    recomp::d3d::ValueResult autogen_filter() const {
        return recomp::d3d::d3d9_get_autogen_filter(*value);
    }
    recomp::d3d::Status generate_mips() {
        const auto result = recomp::d3d::d3d9_generate_mips(*value);
        if (result.code == recomp::d3d::StatusCode::Ok)
            mark_native_texture_shadow_dirty();
        return result;
    }
    recomp::d3d::Status upload_buffer() {
        return recomp::d3d::d3d9_upload_buffer(*value);
    }
    recomp::d3d::Status upload_level(uint32_t face, uint32_t level) {
        return recomp::d3d::d3d9_upload_level(*value, face, level);
    }
    recomp::d3d::Status readback_level(uint32_t face, uint32_t level) {
        const auto result = recomp::d3d::d3d9_readback_level(*value, face, level);
        if (result.code == recomp::d3d::StatusCode::Ok)
            mark_native_texture_shadow_dirty();
        return result;
    }
};

inline recomp::d3d::Status D3d9HostDevice::register_resource(uint32_t id,
                                                             const D3d9HostResource &resource) {
    auto result = recomp::d3d::d3d9_register_resource(*value, id, *resource.value);
    if (result.code == recomp::d3d::StatusCode::Ok && gl_renderer_enabled() &&
        !resource.initialize_native_shadow(native_device.resources(), id))
        return gl_failure(recomp::d3d::StatusCode::OutOfMemory,
                          "D3D9 GL native CPU shadow allocation failed");
    return result;
}

inline void D3d9HostDevice::unregister_resource(uint32_t id, D3d9HostResource &resource) {
#if defined(RECOMP_D3D9_DEKO3D)
    if (deko_renderer)
        deko_renderer->release(id);
#endif
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
    std::lock_guard<std::mutex> lock(gl_device_mutex);
    for (auto &binding : gl_color_target_bindings)
        if (binding.view_id == id || binding.resource_id == id)
            binding = {};
    if (gl_depth_target_binding.view_id == id || gl_depth_target_binding.resource_id == id)
        gl_depth_target_binding = {};
#endif
    recomp::d3d::d3d9_unregister_resource(*value, id);
    native_device.resources().erase(id);
    resource.forget_native_shadow(id);
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
    queue_gl_texture_release_unlocked(id);
    queue_gl_buffer_release_unlocked(id);
#endif
}

inline recomp::d3d::Status
D3d9HostDevice::prepare_resource_reset(uint32_t id, const D3d9HostResource &resource) {
    return recomp::d3d::d3d9_prepare_resource_reset(*value, id, *resource.value);
}

inline void D3d9HostDevice::commit_resource_reset(uint32_t id, D3d9HostResource &resource) {
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
    std::lock_guard<std::mutex> lock(gl_device_mutex);
#endif
    recomp::d3d::d3d9_commit_resource_reset(*value, id, *resource.value);
#if defined(RECOMP_D3D9_GL_CONTEXT_AVAILABLE)
    if ((gl_renderer || deko_enabled()) &&
        !resource.refresh_native_shadows(native_device.resources(), id))
        LOGW("d3d9: could not refresh native GL CPU shadow after resource reset id=%u", id);
    queue_gl_texture_release_unlocked(id);
#endif
}

inline recomp::d3d::Status D3d9HostDevice::register_resource_view(uint32_t id,
                                                                  const D3d9HostResource &resource,
                                                                  uint32_t face, uint32_t level,
                                                                  bool volume) {
    auto result =
        recomp::d3d::d3d9_register_resource_view(*value, id, *resource.value, face, level, volume);
    if (result.code == recomp::d3d::StatusCode::Ok && gl_renderer_enabled() &&
        !resource.initialize_native_shadow(native_device.resources(), id))
        return gl_failure(recomp::d3d::StatusCode::OutOfMemory,
                          "D3D9 GL native CPU shadow allocation failed");
    return result;
}

inline recomp::d3d::Status
D3d9HostDevice::update_surface(D3d9HostResource &source, uint32_t src_face, uint32_t src_level,
                               rust::Slice<const recomp::d3d::D3d9Rect> src_rect,
                               D3d9HostResource &destination, uint32_t dst_face, uint32_t dst_level,
                               int32_t dst_x, int32_t dst_y) {
    const auto result =
        recomp::d3d::d3d9_update_surface(*value, *source.value, src_face, src_level, src_rect,
                                         *destination.value, dst_face, dst_level, dst_x, dst_y);
    if (result.code == recomp::d3d::StatusCode::Ok)
        destination.mark_native_texture_shadow_dirty();
    return result;
}

inline recomp::d3d::Status D3d9HostDevice::update_texture(D3d9HostResource &source,
                                                          D3d9HostResource &destination) {
    const auto result = recomp::d3d::d3d9_update_texture(*value, *source.value, *destination.value);
    if (result.code == recomp::d3d::StatusCode::Ok)
        destination.mark_native_texture_shadow_dirty();
    return result;
}

inline recomp::d3d::Status D3d9HostDevice::get_render_target_data(uint32_t src,
                                                                  D3d9HostResource &destination,
                                                                  uint32_t dst_face,
                                                                  uint32_t dst_level) {
    const auto result = recomp::d3d::d3d9_get_render_target_data(*value, src, *destination.value,
                                                                 dst_face, dst_level);
    if (result.code == recomp::d3d::StatusCode::Ok)
        destination.mark_native_texture_shadow_dirty();
    return result;
}

#if defined(RECOMP_D3D9_DEKO3D)
inline recomp::d3d::Status
D3d9HostDevice::deko_get_render_target_data(const d3d9_gl::D3d9ColorView *source,
                                            D3d9HostResource &destination, uint32_t face,
                                            uint32_t level) {
    using Code = recomp::d3d::StatusCode;
    std::lock_guard<std::mutex> lock(gl_device_mutex);
    if (!deko_renderer)
        return gl_failure(Code::Unsupported, "deko3d renderer unavailable");
    recomp::d3d::D3dxSurfaceData pixels;
    uint32_t format = 0;
    std::string error;
    if (!deko_renderer->read_color(source, pixels.width, pixels.height, format, pixels.argb, error))
        return gl_failure(Code::Backend, error);
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    const auto result = recomp::d3d::d3d9_store_render_target_data(
        *destination.value, face, level, pixels.width, pixels.height, format, pixels.argb);
#else
    if (format != 21 && format != 22)
        return gl_failure(Code::Unsupported, "deko3d readback format unavailable on this bridge");
    pixels.format = 21;
    const auto result = recomp::d3d::d3d9_d3dx_surface_store(*value, *destination.value, face,
                                                             level, {}, false, pixels, 0);
#endif
    if (result.code == Code::Ok)
        destination.mark_native_texture_shadow_dirty();
    return result;
}
#endif

inline recomp::d3d::D3dxSurfaceReadResult
D3d9HostDevice::d3dx_surface_read(D3d9HostResource &resource, uint32_t face, uint32_t level,
                                  const recomp::d3d::D3d9Rect &rect, bool rect_present,
                                  uint32_t color_key) {
    return recomp::d3d::d3d9_d3dx_surface_read(*value, *resource.value, face, level, rect,
                                               rect_present, color_key);
}

#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
inline bool D3d9HostDevice::d3dx_surface_share(D3d9HostResource &target, uint32_t face,
                                               uint32_t level, const D3d9HostResource &source,
                                               uint32_t source_face, uint32_t source_level) {
    if (!recomp::d3d::d3d9_d3dx_surface_share(*target.value, face, level, *source.value,
                                              source_face, source_level))
        return false;
    target.mark_native_texture_shadow_dirty();
    return true;
}
#endif

inline recomp::d3d::Status
D3d9HostDevice::d3dx_surface_store(D3d9HostResource &resource, uint32_t face, uint32_t level,
                                   const recomp::d3d::D3d9Rect &rect, bool rect_present,
                                   const recomp::d3d::D3dxSurfaceData &snapshot, uint32_t filter) {
    const auto result = recomp::d3d::d3d9_d3dx_surface_store(*value, *resource.value, face, level,
                                                             rect, rect_present, snapshot, filter);
    if (result.code == recomp::d3d::StatusCode::Ok)
        resource.mark_native_texture_shadow_dirty();
    return result;
}

inline recomp::d3d::D3dxBytesResult
D3d9HostDevice::d3dx_save_surface(D3d9HostResource &resource, uint32_t face, uint32_t level,
                                  const recomp::d3d::D3d9Rect &rect, bool rect_present,
                                  uint32_t format) {
    return recomp::d3d::d3d9_d3dx_save_surface(*value, *resource.value, face, level, rect,
                                               rect_present, format);
}

inline recomp::d3d::D3dxBytesResult D3d9HostDevice::d3dx_save_texture(D3d9HostResource &resource,
                                                                      uint32_t format) {
    return recomp::d3d::d3d9_d3dx_save_texture(*value, *resource.value, format);
}

inline recomp::d3d::D3dxImageInfoResult d3dx_image_info(rust::Slice<const uint8_t> bytes) {
    return recomp::d3d::d3d9_d3dx_image_info(bytes);
}

#if !defined(RECOMP_D3D9_GL_NATIVE_ONLY)
struct D3dHostStorage {
    rust::Box<recomp::d3d::Storage> value;

    D3dHostStorage() : value(recomp::d3d::new_storage()) {}

    rust::Slice<const uint8_t> bytes() const {
        return recomp::d3d::storage_bytes(*value);
    }

    rust::Slice<uint8_t> bytes_mut() {
        return recomp::d3d::storage_bytes_mut(*value);
    }
};

struct D3dHostResource {
    rust::Box<recomp::d3d::Resource> value;

    D3dHostResource() : value(recomp::d3d::new_resource()) {}

    void set_flags(uint32_t usage, uint32_t pool, bool depth, bool gpu_target, uint32_t buffer_fvf,
                   uint32_t index_format, uint32_t buffer_usage, uint32_t buffer_pool) {
        recomp::d3d::set_resource_flags(*value, usage, pool, depth, gpu_target, buffer_fvf,
                                        index_format, buffer_usage, buffer_pool);
    }

    recomp::d3d::ResourceInfo info() const {
        return recomp::d3d::resource_info(*value);
    }

    recomp::d3d::ValueResult set_lod(uint32_t lod) {
        return recomp::d3d::set_resource_lod(*value, lod);
    }
    recomp::d3d::ValueResult set_priority(uint32_t priority) {
        return recomp::d3d::set_resource_priority(*value, priority);
    }
    void set_generation(uint64_t generation) {
        recomp::d3d::set_resource_generation(*value, generation);
    }
    uint64_t generation() const {
        return recomp::d3d::resource_generation(*value);
    }

    recomp::d3d::Status set_level(uint32_t level, uint32_t width, uint32_t height, uint32_t pitch,
                                  uint32_t byte_len, uint64_t generation) {
        return recomp::d3d::set_resource_level(*value, level, width, height, pitch, byte_len,
                                               generation);
    }

    recomp::d3d::ResourceLevelResult level(uint32_t index) const {
        return recomp::d3d::resource_level(*value, index);
    }

    recomp::d3d::ResourceConfigurationResult configure_texture(uint32_t width, uint32_t height,
                                                               uint32_t levels, uint32_t format) {
        return recomp::d3d::configure_texture_resource(*value, width, height, levels, format);
    }

    uint64_t bump_generation() {
        return recomp::d3d::bump_resource_generation(*value);
    }
    recomp::d3d::ResourceGenerationResult bump_level_generation(uint32_t level) {
        return recomp::d3d::bump_resource_level_generation(*value, level);
    }
};

struct D3dHostDevice7State {
    rust::Box<recomp::d3d::Device7State> value;
    uint32_t d3d_obj = 0;
    uint8_t device_guid[16] = {};
    bool tnl = false;

    D3dHostDevice7State() : value(recomp::d3d::new_device7_state()) {}
};
#else
struct D3dHostStorage {};
struct D3dHostResource {
    uint64_t bump_generation() {
        return 0;
    }
};
struct D3dHostDevice7State {
    uint32_t d3d_obj = 0;
    uint8_t device_guid[16] = {};
    bool tnl = false;
};
#endif

inline bool d3d_bridge_ok(const recomp::d3d::Status &status) {
    return status.code == recomp::d3d::StatusCode::Ok;
}
