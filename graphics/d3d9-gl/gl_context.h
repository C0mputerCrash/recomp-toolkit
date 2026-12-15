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
    virtual bool direct_present() const {
        return false;
    }
    virtual bool swap_buffers(std::string &error) {
        (void)error;
        return true;
    }
    virtual bool drawable_size(int &width, int &height, std::string &error) const {
        (void)width;
        (void)height;
        error = "drawable size is unavailable for this GL context";
        return false;
    }
};

std::unique_ptr<GlContext> create_platform_gl_context();

} // namespace d3d9_gl
