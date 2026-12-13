#pragma once

#include "gl_program_cache.h"
#include "shader_uniforms.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#define D3D9_GL_UBO_APIENTRY __stdcall
#else
#define D3D9_GL_UBO_APIENTRY
#endif

namespace d3d9_gl {

using UniformGlEnum = uint32_t;
using UniformGlUInt = uint32_t;
using UniformGlInt = int32_t;
using UniformGlSize = ptrdiff_t;

struct UniformBufferApi {
    void(D3D9_GL_UBO_APIENTRY *gen_buffers)(UniformGlInt, UniformGlUInt *) = nullptr;
    void(D3D9_GL_UBO_APIENTRY *delete_buffers)(UniformGlInt, const UniformGlUInt *) = nullptr;
    void(D3D9_GL_UBO_APIENTRY *bind_buffer)(UniformGlEnum, UniformGlUInt) = nullptr;
    void(D3D9_GL_UBO_APIENTRY *buffer_data)(UniformGlEnum, UniformGlSize, const void *,
                                            UniformGlEnum) = nullptr;
    void(D3D9_GL_UBO_APIENTRY *buffer_sub_data)(UniformGlEnum, UniformGlSize, UniformGlSize,
                                                const void *) = nullptr;
    void(D3D9_GL_UBO_APIENTRY *bind_buffer_base)(UniformGlEnum, UniformGlUInt,
                                                 UniformGlUInt) = nullptr;
    UniformGlEnum(D3D9_GL_UBO_APIENTRY *get_error)() = nullptr;
    void(D3D9_GL_UBO_APIENTRY *use_program)(UniformGlUInt) = nullptr;
    void(D3D9_GL_UBO_APIENTRY *uniform_1f)(UniformGlInt, float) = nullptr;
    void(D3D9_GL_UBO_APIENTRY *uniform_2f)(UniformGlInt, float, float) = nullptr;
};

inline bool load_uniform_buffer_api(GlProcResolver resolver, void *context, UniformBufferApi &api,
                                    std::string &error) {
    api = {};
    if (!resolver) {
        error = "OpenGL function resolver is null";
        return false;
    }
#define D3D9_GL_LOAD_UBO_PROC(field, name)                                                         \
    api.field = reinterpret_cast<decltype(api.field)>(resolver(context, name));                    \
    if (!api.field) {                                                                              \
        error = std::string("missing OpenGL entry point ") + name;                                 \
        api = {};                                                                                  \
        return false;                                                                              \
    }
    D3D9_GL_LOAD_UBO_PROC(gen_buffers, "glGenBuffers")
    D3D9_GL_LOAD_UBO_PROC(delete_buffers, "glDeleteBuffers")
    D3D9_GL_LOAD_UBO_PROC(bind_buffer, "glBindBuffer")
    D3D9_GL_LOAD_UBO_PROC(buffer_data, "glBufferData")
    D3D9_GL_LOAD_UBO_PROC(buffer_sub_data, "glBufferSubData")
    D3D9_GL_LOAD_UBO_PROC(bind_buffer_base, "glBindBufferBase")
    D3D9_GL_LOAD_UBO_PROC(get_error, "glGetError")
    D3D9_GL_LOAD_UBO_PROC(use_program, "glUseProgram")
    D3D9_GL_LOAD_UBO_PROC(uniform_1f, "glUniform1f")
    D3D9_GL_LOAD_UBO_PROC(uniform_2f, "glUniform2f")
#undef D3D9_GL_LOAD_UBO_PROC
    error.clear();
    return true;
}

class ShaderUniformBuffers {
  public:
    explicit ShaderUniformBuffers(UniformBufferApi api) : api_(api) {}
    ~ShaderUniformBuffers() {
        clear();
    }

    ShaderUniformBuffers(const ShaderUniformBuffers &) = delete;
    ShaderUniformBuffers &operator=(const ShaderUniformBuffers &) = delete;

    bool initialize(std::string &error) {
        if (!complete_api()) {
            error = "OpenGL shader uniform buffer API is incomplete";
            return false;
        }
        if (buffers_[0]) {
            error = "OpenGL shader uniform buffers are already initialized";
            return false;
        }
        api_.gen_buffers(static_cast<UniformGlInt>(buffers_.size()), buffers_.data());
        if (!check_gl_error("glGenBuffers", error)) {
            clear();
            return false;
        }
        if (std::any_of(buffers_.begin(), buffers_.end(), [](UniformGlUInt id) { return !id; })) {
            clear();
            error = "glGenBuffers returned a zero shader uniform buffer";
            return false;
        }
        error.clear();
        return true;
    }

    bool bind(UniformGlUInt program, const ShaderUniformBlocks &blocks, bool uses_vpos,
              bool uses_viewport_size, uint32_t viewport_width, uint32_t viewport_height,
              std::string &error) {
        if (!complete_api() || !buffers_[0] || !program || !viewport_width || !viewport_height) {
            error = "OpenGL shader uniform buffers are not ready to bind";
            return false;
        }
        if (!check_gl_error("before shader uniform binding", error))
            return false;
        api_.use_program(program);
        if (!check_gl_error("glUseProgram", error))
            return false;
        constexpr UniformGlEnum uniform_buffer = 0x8a11;
        constexpr UniformGlEnum dynamic_draw = 0x88e8;
        for (uint32_t binding = 0; binding < buffers_.size(); ++binding) {
            const auto *data = static_cast<const uint8_t *>(blocks.data(binding));
            const size_t size = blocks.size(binding);
            if (!data || !size || size > static_cast<size_t>(PTRDIFF_MAX)) {
                error = "invalid D3D9 shader uniform block";
                return false;
            }
            auto &cached = snapshots_[binding];
            api_.bind_buffer(uniform_buffer, buffers_[binding]);
            if (cached.size() != size) {
                api_.buffer_data(uniform_buffer, static_cast<UniformGlSize>(size), data,
                                 dynamic_draw);
                cached.assign(data, data + size);
            } else if (std::memcmp(cached.data(), data, size) != 0) {
                api_.buffer_sub_data(uniform_buffer, 0, static_cast<UniformGlSize>(size), data);
                std::copy(data, data + size, cached.begin());
            }
            api_.bind_buffer_base(uniform_buffer, binding, buffers_[binding]);
            if (!check_gl_error("uniform buffer upload or binding", error))
                return false;
        }
        if (uses_vpos)
            api_.uniform_1f(0, static_cast<float>(viewport_height));
        if (uses_viewport_size)
            api_.uniform_2f(1, static_cast<float>(viewport_width),
                            static_cast<float>(viewport_height));
        if (!check_gl_error("shader viewport uniform upload", error))
            return false;
        error.clear();
        return true;
    }

    void clear() {
        const bool has_buffers =
            std::any_of(buffers_.begin(), buffers_.end(), [](UniformGlUInt id) { return id != 0; });
        if (has_buffers && api_.delete_buffers)
            api_.delete_buffers(static_cast<UniformGlInt>(buffers_.size()), buffers_.data());
        buffers_ = {};
        for (auto &snapshot : snapshots_)
            snapshot.clear();
    }

    void forget_context_objects() noexcept {
        buffers_ = {};
        for (auto &snapshot : snapshots_)
            snapshot.clear();
    }

    const std::array<UniformGlUInt, 8> &buffers() const {
        return buffers_;
    }

  private:
    UniformBufferApi api_;
    std::array<UniformGlUInt, 8> buffers_{};
    std::array<std::vector<uint8_t>, 8> snapshots_{};

    bool complete_api() const {
        return api_.gen_buffers && api_.delete_buffers && api_.bind_buffer && api_.buffer_data &&
               api_.buffer_sub_data && api_.bind_buffer_base && api_.use_program &&
               api_.get_error && api_.uniform_1f && api_.uniform_2f;
    }

    bool check_gl_error(const char *operation, std::string &error) const {
        const auto code = api_.get_error();
        if (code == 0)
            return true;
        error = std::string(operation) + " returned OpenGL error " + std::to_string(code);
        return false;
    }
};

} // namespace d3d9_gl

#undef D3D9_GL_UBO_APIENTRY
