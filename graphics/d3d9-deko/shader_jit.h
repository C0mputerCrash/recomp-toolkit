#pragma once

#include "shader_specialize.h"

#include <memory>

namespace d3d9_deko {

class ShaderJit {
  public:
    enum class Status { unsupported, pending, ready, failed };

    ShaderJit();
    ~ShaderJit();
    ShaderJit(const ShaderJit &) = delete;
    ShaderJit &operator=(const ShaderJit &) = delete;

    Status request(const ShaderProgram &program, bool pixel, std::vector<std::uint8_t> &dksh,
                   std::string &error, bool samplers_2d = false, bool simple_output = false,
                   const PixelState *state = nullptr,
                   const std::vector<std::uint16_t> *merged = nullptr);
    std::uint64_t cache_hits();
    std::uint64_t cache_misses();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace d3d9_deko
