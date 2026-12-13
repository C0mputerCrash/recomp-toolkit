#include "gl_shader_diagnostics.h"

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace d3d9_gl {
namespace {

constexpr GlEnum gl_vertex_shader = 0x8b31;
constexpr GlEnum gl_fragment_shader = 0x8b30;
constexpr GlEnum gl_compile_status = 0x8b81;
constexpr GlEnum gl_info_log_length = 0x8b84;

void *resolve_proc(void *context, const char *name) {
    return static_cast<WglContext *>(context)->proc_address(name);
}

std::string shader_log(const ProgramApi &api, GlUInt shader) {
    GlInt length = 0;
    api.get_shader_iv(shader, gl_info_log_length, &length);
    if (length <= 1)
        return {};
    std::vector<char> buffer(static_cast<size_t>(length), '\0');
    GlSize written = 0;
    api.get_shader_info_log(shader, length, &written, buffer.data());
    return std::string(buffer.data(), static_cast<size_t>(std::max<GlSize>(0, written)));
}

const char *uniform_status_name(UniformStatus status) {
    switch (status) {
    case UniformStatus::ok:
        return "ok";
    case UniformStatus::invalid_request:
        return "invalid request";
    case UniformStatus::missing_entrypoint:
        return "missing entry point";
    case UniformStatus::creation_failed:
        return "buffer creation failed";
    case UniformStatus::driver_error:
        return "driver error";
    }
    return "unknown status";
}

std::string uniform_error(const char *operation, UniformResult result) {
    std::string error = std::string(operation) + ": " + uniform_status_name(result.status);
    if (result.gl_error)
        error += " (GL error " + std::to_string(result.gl_error) + ")";
    return error;
}

} // namespace

ShaderDiagnostics::~ShaderDiagnostics() {
    std::lock_guard lock(mutex_);
    if (!initialized_)
        return;
    std::string error;
    if ((!context_.current() && wglGetCurrentContext()) ||
        (!context_.current() && !context_.make_current(error))) {
        if (programs_)
            programs_->forget_context_objects();
        // UniformBuffers has no GL-calling destructor; the dying context reclaims its names.
        uniform_buffers_.reset();
        programs_.reset();
        return;
    }
    if (uniform_buffers_)
        (void)uniform_buffers_->shutdown();
    uniform_buffers_.reset();
    programs_.reset();
    context_.release_current(error);
}

bool ShaderDiagnostics::activate(std::string &error) {
    if (wglGetCurrentContext() && !context_.current()) {
        error = "another WGL context is current; shader diagnostic skipped";
        return false;
    }
    if (!initialized_) {
        if (!context_.initialize(error))
            return false;
        initialized_ = true;
    } else if (!context_.make_current(error)) {
        return false;
    }
    if (!api_loaded_) {
        if (!load_program_api(resolve_proc, &context_, api_, error)) {
            std::string release_error;
            context_.release_current(release_error);
            if (!release_error.empty())
                error += "; " + release_error;
            return false;
        }
        api_loaded_ = true;
    }
    return true;
}

bool ShaderDiagnostics::release(std::string &error) {
    std::string release_error;
    if (!context_.release_current(release_error)) {
        if (error.empty())
            error = std::move(release_error);
        else
            error += "; " + release_error;
        return false;
    }
    return true;
}

bool ShaderDiagnostics::compile(bool pixel, std::string_view source, std::string &error) {
    std::lock_guard lock(mutex_);
    if (source.empty()) {
        error = "GLSL source is empty";
        return false;
    }
    if (source.size() > static_cast<size_t>(std::numeric_limits<GlInt>::max())) {
        error = "GLSL source exceeds the GLsizei limit";
        return false;
    }
    if (!activate(error))
        return false;

    const GlUInt shader = api_.create_shader(pixel ? gl_fragment_shader : gl_vertex_shader);
    if (!shader) {
        error = "glCreateShader returned zero";
    } else {
        const char *text = source.data();
        const GlInt length = static_cast<GlInt>(source.size());
        api_.shader_source(shader, 1, &text, &length);
        api_.compile_shader(shader);
        GlInt compiled = 0;
        api_.get_shader_iv(shader, gl_compile_status, &compiled);
        if (compiled) {
            error.clear();
        } else {
            error = shader_log(api_, shader);
            if (error.empty())
                error = "GLSL shader compilation failed without an info log";
        }
        api_.delete_shader(shader);
    }

    const bool released = release(error);
    return released && error.empty();
}

ProgramResult ShaderDiagnostics::link(std::string_view vertex_source,
                                      std::string_view fragment_source) {
    std::lock_guard lock(mutex_);
    if (vertex_source.empty() || fragment_source.empty())
        return {0, false, "both GLSL shader stages must have source"};
    if (vertex_source.size() > static_cast<size_t>(std::numeric_limits<GlSize>::max()) ||
        fragment_source.size() > static_cast<size_t>(std::numeric_limits<GlSize>::max()))
        return {0, false, "GLSL source exceeds the GLsizei limit"};
    std::string error;
    if (!activate(error))
        return {0, false, std::move(error)};
    ProgramResult result{};
    try {
        if (!programs_)
            programs_ = std::make_unique<ProgramCache>(api_);
        result = programs_->get_or_create(vertex_source, fragment_source);
    } catch (const std::exception &exception) {
        error = exception.what();
        result.error = error;
    } catch (...) {
        error = "unexpected exception while linking OpenGL shader pair";
        result.error = error;
    }
    const bool released = release(error);
    if (!released || !error.empty()) {
        if (result.error.empty())
            result.error = std::move(error);
        else if (!released)
            result.error += "; " + error;
        result.program = 0;
    }
    return result;
}

bool ShaderDiagnostics::bind_uniforms(GlUInt program, const UniformSnapshot &uniforms,
                                      bool uses_viewport_size, bool uses_vpos, std::string &error) {
    std::lock_guard lock(mutex_);
    if (!program) {
        error = "OpenGL shader program handle is zero";
        return false;
    }
    if (!activate(error))
        return false;

    bool bound = false;
    try {
        if (!uniform_buffers_) {
            UniformApi uniform_api{};
            if (!load_uniform_api(resolve_proc, &context_, uniform_api, error)) {
                release(error);
                return false;
            }
            uniform_buffers_ = std::make_unique<UniformBuffers>(uniform_api);
            const auto initialized = uniform_buffers_->initialize();
            if (initialized.status != UniformStatus::ok) {
                error =
                    uniform_error("OpenGL D3D9 uniform-buffer initialization failed", initialized);
                uniform_buffers_.reset();
                release(error);
                return false;
            }
        }
        const auto result =
            uniform_buffers_->bind(program, uniforms, uses_viewport_size, uses_vpos);
        bound = result.status == UniformStatus::ok;
        if (!bound)
            error = uniform_error("OpenGL D3D9 uniform-buffer binding failed", result);
    } catch (const std::exception &exception) {
        error = exception.what();
    } catch (...) {
        error = "unexpected exception while binding OpenGL shader uniform blocks";
    }

    const bool released = release(error);
    return bound && released && error.empty();
}

} // namespace d3d9_gl

#endif
