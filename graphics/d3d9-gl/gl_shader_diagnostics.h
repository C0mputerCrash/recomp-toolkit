#pragma once

#if defined(_WIN32)

#include "gl_program_cache.h"
#include "uniform_buffers.h"
#include "wgl_context.h"

#include <mutex>
#include <memory>
#include <string>
#include <string_view>

namespace d3d9_gl {

class ShaderDiagnostics {
  public:
    ShaderDiagnostics() = default;
    ~ShaderDiagnostics();

    ShaderDiagnostics(const ShaderDiagnostics &) = delete;
    ShaderDiagnostics &operator=(const ShaderDiagnostics &) = delete;

    bool compile(bool pixel, std::string_view source, std::string &error);
    ProgramResult link(std::string_view vertex_source, std::string_view fragment_source);
    bool bind_uniforms(GlUInt program, const UniformSnapshot &uniforms, bool uses_viewport_size,
                       bool uses_vpos, std::string &error);

  private:
    WglContext context_;
    ProgramApi api_{};
    std::unique_ptr<ProgramCache> programs_;
    std::unique_ptr<UniformBuffers> uniform_buffers_;
    bool initialized_ = false;
    bool api_loaded_ = false;
    std::mutex mutex_;

    bool activate(std::string &error);
    bool release(std::string &error);
};

} // namespace d3d9_gl

#endif
