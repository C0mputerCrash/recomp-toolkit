#pragma once

#if defined(_WIN32)

#include "gl_context.h"

#include <string>
#include <thread>

namespace d3d9_gl {

class WglContext final : public GlContext {
  public:
    WglContext() = default;
    ~WglContext() override;

    WglContext(const WglContext &) = delete;
    WglContext &operator=(const WglContext &) = delete;
    WglContext(WglContext &&) = delete;
    WglContext &operator=(WglContext &&) = delete;

    bool initialize(uint32_t width, uint32_t height, std::string &error) override;
    bool initialize(std::string &error) {
        return initialize(1, 1, error);
    }
    bool make_current(std::string &error) override;
    bool release_current(std::string &error) override;
    bool version(int &major, int &minor, std::string &error) const override;
    void *proc_address(const char *name) const override;
    bool current() const override;

  private:
    void *window_ = nullptr;
    void *device_context_ = nullptr;
    void *rendering_context_ = nullptr;
    std::thread::id owner_thread_;

    bool destroy(std::string &error);
};

} // namespace d3d9_gl

#endif
