#pragma once

#include "d3d9_program_cache.h"
#include "geometry_device.h"
#include "gl_program_binary_disk_cache.h"
#include "render_target.h"
#include "uniform_buffers.h"

#include <stdexcept>
#include <string_view>

namespace d3d9_gl {

#if defined(_WIN32)
#define D9_SESSION_CALL __stdcall
#else
#define D9_SESSION_CALL
#endif
struct SessionApi {
    GeometryApi geometry;
    UniformApi uniforms;
    RenderTargetApi targets;
    ProgramApi programs;
    void(D9_SESSION_CALL *use_program)(uint32_t) = nullptr;
    uint32_t(D9_SESSION_CALL *get_error)() = nullptr;
};
#undef D9_SESSION_CALL

inline bool load_session_api(GlProcResolver resolve, void *context, SessionApi &out,
                             std::string &error) {
    SessionApi api;
    if (!load_geometry_api(resolve, context, api.geometry, error) ||
        !load_uniform_api(resolve, context, api.uniforms, error) ||
        !load_render_target_api(resolve, context, api.targets, error) ||
        !load_program_api(resolve, context, api.programs, error))
        return false;
    api.use_program = reinterpret_cast<decltype(api.use_program)>(resolve(context, "glUseProgram"));
    api.get_error = reinterpret_cast<decltype(api.get_error)>(resolve(context, "glGetError"));
    if (!api.use_program || !api.get_error) {
        error = "missing session GL entry point";
        return false;
    }
    out = api;
    error.clear();
    return true;
}

enum class SessionStatus {
    ok,
    wrong_context,
    not_ready,
    already_initialized,
    invalid_request,
    allocation_failed,
    geometry_failed,
    uniforms_failed,
    target_failed,
    shader_failed,
    state_failed,
    driver_error,
    faulted,
};

struct SessionResult {
    SessionStatus status = SessionStatus::ok;
    GeometryDeviceResult geometry{};
    UniformResult uniforms{};
    RenderTargetStatus target = RenderTargetStatus::ok;
    uint32_t gl_error = 0;
    bool program_cache_hit = false;
    // Conservative: the geometry submitter was entered. Do not retry on a
    // different backend, including on an error after this point.
    bool may_have_submitted = false;
    std::string message;
    explicit operator bool() const {
        return status == SessionStatus::ok;
    }
};

inline SessionResult session_result(SessionStatus status) {
    SessionResult result;
    result.status = status;
    return result;
}

struct SessionConfig {
    uint32_t width = 0, height = 0, color_format = 21, depth_format = 0;
    size_t arena_bytes = 0, arena_alignment = 16, buffer_entries = 0, program_entries = 0;
};

template <class Input> struct SessionShaders {
    std::string_view vertex, pixel;
    const Input *inputs = nullptr;
    size_t input_count = 0;
    bool uses_viewport_size = false, uses_vpos = false;
};

// One executable programmable drawing session with a single owned
// backbuffer/depth target. A host may lend an existing target so draw, clear,
// and presentation share the same framebuffer. No WGPU calls or implicit fallback. The host
// supplies the context, live resource lookup, translated source/metadata and
// complete raster/sampler application (including rejecting unsupported
// features). All calls are serialized on its owning context thread.
// The state callback may bind additional texture units and set raster state,
// but must not switch context, submit draws, or replace this target/program.
// No implicit swap, resource/view registry, fixed function or UP support.
// A successful shutdown must precede context destruction. On loss, call
// abandon_context once the context's objects no longer exist. A borrowed
// target must outlive the session and be shut down by its owner.
class ProgrammableSession {
  public:
    using Current = GeometryDevice::Current;
    ProgrammableSession(SessionApi api, Current current, void *context,
                        RenderTarget *borrowed_target = nullptr)
        : api_(api), current_(current), context_(context), borrowed_target_(borrowed_target) {}
    ProgrammableSession(const ProgrammableSession &) = delete;
    ProgrammableSession &operator=(const ProgrammableSession &) = delete;
    ~ProgrammableSession() {
        // Avoid issuing driver calls on a foreign thread/context. Failing to
        // explicitly shut down leaves GL names alive until context destruction.
        if (is_current())
            shutdown();
        else
            abandon_context();
    }

    SessionResult initialize(const SessionConfig &config) {
        using S = SessionStatus;
        if (!is_current())
            return session_result(S::wrong_context);
        if (ready_ || programs_ || uniforms_ || geometry_ || owned_target_)
            return session_result(S::already_initialized);
        if (!api_.use_program || !api_.get_error || !config.width || !config.height ||
            !config.arena_bytes || !config.arena_alignment || !config.buffer_entries ||
            !config.program_entries)
            return session_result(S::invalid_request);
        if (auto e = api_.get_error())
            return driver_error(e);
        try {
            if (!borrowed_target_)
                owned_target_ = std::make_unique<RenderTarget>(api_.targets);
            programs_ = std::make_unique<D3d9ProgramCache>(api_.programs, config.program_entries);
            if (binary_disk_cache_)
                programs_->configure_binary_disk_cache(binary_disk_cache_, binary_api_,
                                                       driver_vendor_, driver_renderer_,
                                                       driver_version_);
            uniforms_ = std::make_unique<UniformBuffers>(api_.uniforms);
            geometry_ = std::make_unique<GeometryDevice>(api_.geometry, current_, context_);
        } catch (const std::bad_alloc &) {
            shutdown();
            return session_result(S::allocation_failed);
        } catch (const std::invalid_argument &) {
            shutdown();
            return session_result(S::invalid_request);
        }
        SessionResult r;
        RenderTarget *render_target = active_target();
        if (!render_target ||
            (borrowed_target_ &&
             (render_target->framebuffer() == 0 || render_target->width() != config.width ||
              render_target->height() != config.height ||
              render_target->color_format() != config.color_format ||
              render_target->depth_format() != config.depth_format))) {
            r.status = S::target_failed;
        } else if (owned_target_) {
            r.target = render_target->create(config.width, config.height, config.color_format,
                                             config.depth_format);
            if (r.target != RenderTargetStatus::ok)
                r.status = S::target_failed;
        }
        if (r.status == S::ok && (r.gl_error = api_.get_error()) != 0) {
            r.status = S::driver_error;
        } else if (r.status == S::ok) {
            r.uniforms = uniforms_->initialize();
            if (r.uniforms.status != UniformStatus::ok) {
                r.status = S::uniforms_failed;
            } else {
                r.geometry = geometry_->initialize(config.arena_bytes, config.arena_alignment,
                                                   config.buffer_entries);
                if (r.geometry.status != GeometryDeviceStatus::ok)
                    r.status = S::geometry_failed;
            }
        }
        if (!r)
            shutdown();
        else
            ready_ = true;
        return r;
    }

    // Snapshot live uniform registers before driver work. Program cache key
    // includes both complete specialized GLSL sources, not guest shader IDs.
    // State callback returns false on unsupported/failed raster/sampler setup.
    template <class Device, class Lookup, class Input, class PrepareState>
    SessionResult draw(const Device &device, Lookup lookup, const BoundDrawRequest &request,
                       const SessionShaders<Input> &shaders, PrepareState prepare_state) {
        using S = SessionStatus;
        auto r = check();
        if (!r)
            return r;
        if (!request.primitive_count)
            return {};
        if (shaders.vertex.empty() || shaders.pixel.empty() ||
            (!shaders.inputs && shaders.input_count))
            return session_result(S::invalid_request);
        UniformSnapshot snapshot;
        if (!capture_uniforms(device, active_target()->height(), snapshot))
            return session_result(S::uniforms_failed);
        BoundGeometry validation;
        r.geometry.preparation = prepare_bound_geometry(device, lookup, request, shaders.inputs,
                                                        shaders.input_count, nullptr, validation);
        if (r.geometry.preparation.status != BoundGeometryStatus::ok) {
            r.status = S::geometry_failed;
            return r;
        }
        if (auto e = api_.get_error())
            return driver_error(e);
        const auto linked = programs_->get_or_create(shaders.vertex, shaders.pixel);
        if (auto e = api_.get_error())
            return driver_error(e);
        if (!linked) {
            r.status = S::shader_failed;
            r.message = linked.error;
            return r;
        }
        r.program_cache_hit = linked.cache_hit;
        r.target = active_target()->bind();
        if (r.target != RenderTargetStatus::ok) {
            r.status = S::target_failed;
            return r;
        }
        // State planning must be complete, including texture/sampler binds.
        const bool prepared = prepare_state(*active_target(), linked.program);
        if (!is_current()) {
            faulted_ = true;
            return session_result(S::wrong_context);
        }
        if (auto e = api_.get_error())
            return driver_error(e);
        if (!prepared) {
            r.status = S::state_failed;
            return r;
        }
        api_.use_program(linked.program);
        if (auto e = api_.get_error())
            return driver_error(e);
        r.uniforms =
            uniforms_->bind(linked.program, snapshot, shaders.uses_viewport_size, shaders.uses_vpos,
                            shaders.pixel.find("d9_alpha_test_enable") != std::string_view::npos);
        if (r.uniforms.status != UniformStatus::ok) {
            r.status = S::uniforms_failed;
            faulted_ = r.uniforms.gl_error != 0;
            return r;
        }
        r.may_have_submitted = true;
        r.geometry = geometry_->draw(device, lookup, request, shaders.inputs, shaders.input_count);
        if (r.geometry.status != GeometryDeviceStatus::ok) {
            r.status = S::geometry_failed;
            faulted_ = r.geometry.gl_error != 0 || !geometry_->ready();
        }
        return r;
    }

    SessionResult select_target(RenderTarget *target) {
        if (!is_current())
            return session_result(SessionStatus::wrong_context);
        if (!ready_)
            return session_result(SessionStatus::not_ready);
        if (target && !target->framebuffer())
            return session_result(SessionStatus::target_failed);
        target_override_ = target;
        return {};
    }

    template <class Device, class Input, class PrepareState>
    SessionResult draw_inline(const Device &device, const InlineDrawRequest &request,
                              const uint8_t *vertices, size_t vertex_bytes, const uint8_t *indices,
                              size_t index_bytes, const SessionShaders<Input> &shaders,
                              PrepareState prepare_state) {
        using S = SessionStatus;
        auto r = check();
        if (!r)
            return r;
        if (!request.primitive_count)
            return {};
        if (shaders.vertex.empty() || shaders.pixel.empty() ||
            (!shaders.inputs && shaders.input_count))
            return session_result(S::invalid_request);
        UniformSnapshot snapshot;
        if (!capture_uniforms(device, active_target()->height(), snapshot))
            return session_result(S::uniforms_failed);
        BoundGeometry validation;
        r.geometry.preparation =
            prepare_inline_geometry(device, request, vertices, vertex_bytes, indices, index_bytes,
                                    shaders.inputs, shaders.input_count, validation);
        if (r.geometry.preparation.status != BoundGeometryStatus::ok) {
            r.status = S::geometry_failed;
            return r;
        }
        if (auto e = api_.get_error())
            return driver_error(e);
        const auto linked = programs_->get_or_create(shaders.vertex, shaders.pixel);
        if (auto e = api_.get_error())
            return driver_error(e);
        if (!linked) {
            r.status = S::shader_failed;
            r.message = linked.error;
            return r;
        }
        r.program_cache_hit = linked.cache_hit;
        r.target = active_target()->bind();
        if (r.target != RenderTargetStatus::ok) {
            r.status = S::target_failed;
            return r;
        }
        const bool prepared = prepare_state(*active_target(), linked.program);
        if (!is_current()) {
            faulted_ = true;
            return session_result(S::wrong_context);
        }
        if (auto e = api_.get_error())
            return driver_error(e);
        if (!prepared) {
            r.status = S::state_failed;
            return r;
        }
        api_.use_program(linked.program);
        if (auto e = api_.get_error())
            return driver_error(e);
        r.uniforms =
            uniforms_->bind(linked.program, snapshot, shaders.uses_viewport_size, shaders.uses_vpos,
                            shaders.pixel.find("d9_alpha_test_enable") != std::string_view::npos);
        if (r.uniforms.status != UniformStatus::ok) {
            r.status = S::uniforms_failed;
            faulted_ = r.uniforms.gl_error != 0;
            return r;
        }
        r.may_have_submitted = true;
        r.geometry = geometry_->draw_inline(device, request, vertices, vertex_bytes, indices,
                                            index_bytes, shaders.inputs, shaders.input_count);
        if (r.geometry.status != GeometryDeviceStatus::ok) {
            r.status = S::geometry_failed;
            faulted_ = r.geometry.gl_error != 0 || !geometry_->ready();
        }
        return r;
    }

    SessionResult clear(uint32_t flags, uint32_t argb, float depth, uint32_t stencil,
                        const ClearViewport &viewport, const ClearRect *rects, size_t count) {
        auto r = check();
        if (!r)
            return r;
        r.target = active_target()->clear_d3d9(flags, argb, depth, stencil, viewport, rects, count);
        return target_result(r);
    }

    // Submit the owned RT0 to the host default framebuffer; the platform
    // still owns SwapBuffers/SDL_GL_SwapWindow and window selection.
    SessionResult present_blit(uint32_t width, uint32_t height) {
        auto r = check();
        if (!r)
            return r;
        r.target = active_target()->blit_to_default(width, height);
        return target_result(r);
    }

    SessionResult release_buffer(uint32_t id) {
        auto r = check();
        if (!r)
            return r;
        r.geometry.draw.arena = geometry_->release_resource(id);
        if (r.geometry.draw.arena.status != BufferArenaStatus::ok) {
            r.status = SessionStatus::geometry_failed;
            faulted_ = r.geometry.draw.arena.gl_error != 0;
        }
        return r;
    }

    SessionResult clear_buffers() {
        auto r = check();
        if (!r)
            return r;
        r.geometry = geometry_->clear_resources();
        if (r.geometry.status != GeometryDeviceStatus::ok) {
            r.status = SessionStatus::geometry_failed;
            faulted_ = r.geometry.gl_error != 0;
        }
        return r;
    }

    SessionResult shutdown() {
        using S = SessionStatus;
        if (!is_current())
            return session_result(S::wrong_context);
        SessionResult r;
        if (programs_ && api_.use_program)
            api_.use_program(0);
        if (geometry_) {
            r.geometry = geometry_->shutdown();
            if (r.geometry.status != GeometryDeviceStatus::ok)
                r.status = S::geometry_failed;
        }
        if (uniforms_) {
            r.uniforms = uniforms_->shutdown();
            if (r.uniforms.status != UniformStatus::ok && r)
                r.status = S::uniforms_failed;
        }
        if (programs_)
            programs_->clear();
        if (owned_target_)
            owned_target_->release();
        if (api_.get_error && (r.gl_error = api_.get_error()) != 0 && r)
            r.status = S::driver_error;
        RenderTarget *borrowed_target = borrowed_target_;
        abandon_context();
        borrowed_target_ = borrowed_target;
        return r;
    }

    // Explicit full reset, not D3D9 managed-resource preservation. Caller
    // reestablishes any external resources and bindings after success.
    SessionResult reset(const SessionConfig &config) {
        const auto stopped = shutdown();
        if (!stopped)
            return stopped;
        return initialize(config);
    }

    void abandon_context() noexcept {
        if (programs_)
            programs_->forget_context_objects();
        if (owned_target_)
            owned_target_->forget_context_objects();
        if (geometry_)
            geometry_->abandon_context();
        geometry_.reset();
        uniforms_.reset();
        programs_.reset();
        owned_target_.reset();
        target_override_ = nullptr;
        borrowed_target_ = nullptr;
        ready_ = faulted_ = false;
    }

    bool ready() const {
        return ready_ && !faulted_;
    }

    void configure_program_binary_disk_cache(ProgramBinaryDiskCache *cache,
                                             const ProgramBinaryApi *api,
                                             std::string_view driver_vendor,
                                             std::string_view driver_renderer,
                                             std::string_view driver_version) {
        binary_disk_cache_ = cache;
        binary_api_ = api;
        driver_vendor_.assign(driver_vendor);
        driver_renderer_.assign(driver_renderer);
        driver_version_.assign(driver_version);
        if (programs_)
            programs_->configure_binary_disk_cache(cache, api, driver_vendor, driver_renderer,
                                                   driver_version);
    }

    uint32_t width() const {
        const auto *target = active_target();
        return ready_ && target ? target->width() : 0;
    }
    uint32_t height() const {
        const auto *target = active_target();
        return ready_ && target ? target->height() : 0;
    }
    uint32_t framebuffer() const {
        const auto *target = active_target();
        return ready_ && target ? target->framebuffer() : 0;
    }

  private:
    RenderTarget *active_target() const {
        if (target_override_)
            return target_override_;
        return owned_target_ ? owned_target_.get() : borrowed_target_;
    }
    bool is_current() const {
        return current_ && current_(context_);
    }
    SessionResult check() const {
        if (!is_current())
            return session_result(SessionStatus::wrong_context);
        if (!ready_)
            return session_result(SessionStatus::not_ready);
        if (faulted_)
            return session_result(SessionStatus::faulted);
        return {};
    }
    SessionResult driver_error(uint32_t e) {
        faulted_ = true;
        SessionResult r;
        r.status = SessionStatus::driver_error;
        r.gl_error = e;
        return r;
    }
    SessionResult target_result(SessionResult r) {
        if (auto e = api_.get_error())
            return driver_error(e);
        if (r.target != RenderTargetStatus::ok) {
            r.status = SessionStatus::target_failed;
            faulted_ = r.target == RenderTargetStatus::driver_error;
        }
        return r;
    }
    SessionApi api_;
    Current current_;
    void *context_;
    std::unique_ptr<RenderTarget> owned_target_;
    RenderTarget *borrowed_target_ = nullptr;
    RenderTarget *target_override_ = nullptr;
    std::unique_ptr<D3d9ProgramCache> programs_;
    ProgramBinaryDiskCache *binary_disk_cache_ = nullptr;
    const ProgramBinaryApi *binary_api_ = nullptr;
    std::string driver_vendor_, driver_renderer_, driver_version_;
    std::unique_ptr<UniformBuffers> uniforms_;
    std::unique_ptr<GeometryDevice> geometry_;
    bool ready_ = false, faulted_ = false;
};

} // namespace d3d9_gl
