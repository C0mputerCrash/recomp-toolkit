#pragma once

#if defined(_WIN32)

#include <string>
#include <thread>

namespace d3d9_gl {

class WglContext {
  public:
    WglContext() = default;
    ~WglContext();

    WglContext(const WglContext &) = delete;
    WglContext &operator=(const WglContext &) = delete;
    WglContext(WglContext &&) = delete;
    WglContext &operator=(WglContext &&) = delete;

    bool initialize(std::string &error);
    bool make_current(std::string &error);
    bool release_current(std::string &error);
    bool version(int &major, int &minor, std::string &error) const;
    void *proc_address(const char *name) const;
    bool current() const;

  private:
    void *window_ = nullptr;
    void *device_context_ = nullptr;
    void *rendering_context_ = nullptr;
    std::thread::id owner_thread_;

    bool destroy(std::string &error);
};

} // namespace d3d9_gl

#endif
