#include "gl_shader_diagnostics.h"

#if defined(_WIN32)

#include <algorithm>
#include <limits>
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

} // namespace

ShaderDiagnostics::~ShaderDiagnostics() {
    std::lock_guard lock(mutex_);
    if (initialized_ && context_.current()) {
        std::string error;
        context_.release_current(error);
    }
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

    std::string release_error;
    if (!context_.release_current(release_error)) {
        if (error.empty())
            error = release_error;
        else
            error += "; " + release_error;
        return false;
    }
    return error.empty();
}

} // namespace d3d9_gl

#endif
