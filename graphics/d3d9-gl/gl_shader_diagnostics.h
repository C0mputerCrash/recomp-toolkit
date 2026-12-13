#pragma once

#if defined(_WIN32)

#include "gl_program_cache.h"
#include "wgl_context.h"

#include <mutex>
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

  private:
    WglContext context_;
    ProgramApi api_{};
    bool initialized_ = false;
    bool api_loaded_ = false;
    std::mutex mutex_;
};

} // namespace d3d9_gl

#endif
