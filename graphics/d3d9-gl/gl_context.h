#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace d3d9_gl {

class GlContext {
  public:
    virtual ~GlContext() = default;

    virtual bool initialize(uint32_t width, uint32_t height, std::string &error) = 0;
    virtual bool make_current(std::string &error) = 0;
    virtual bool release_current(std::string &error) = 0;
    virtual bool version(int &major, int &minor, std::string &error) const = 0;
    virtual void *proc_address(const char *name) const = 0;
    virtual bool current() const = 0;
};

std::unique_ptr<GlContext> create_platform_gl_context();

} // namespace d3d9_gl
