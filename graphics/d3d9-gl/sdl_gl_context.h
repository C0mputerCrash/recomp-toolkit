#pragma once

#include "gl_context.h"

#include <cstdint>
#include <string>
#include <thread>

namespace d3d9_gl {

enum class SdlGlAttribute : int {
    MajorVersion = 0,
    MinorVersion = 1,
    ProfileCore = 2,
    DoubleBuffer = 3,
    DepthSize = 4,
    StencilSize = 5,
    RedSize = 6,
    GreenSize = 7,
    BlueSize = 8,
    AlphaSize = 9,
};

struct SdlGlConfig {
    const char *title = "";
    int width = 1280;
    int height = 720;
    int major_version = 4;
    int minor_version = 3;
    int depth_bits = 24;
    int stencil_bits = 8;
    bool hidden = false;
    bool fullscreen = false;
    bool double_buffer = true;
};

struct SdlGlOps {
    bool (*init_video)(void *user, bool &owned, std::string &error) = nullptr;
    void (*quit_video)(void *user) = nullptr;
    bool (*set_gl_attribute)(void *user, SdlGlAttribute attr, int value,
                             std::string &error) = nullptr;
    void *(*create_window)(void *user, const SdlGlConfig &config, std::string &error) = nullptr;
    void (*destroy_window)(void *user, void *window) = nullptr;
    void *(*create_context)(void *user, void *window, std::string &error) = nullptr;
    void (*destroy_context)(void *user, void *context) = nullptr;
    bool (*make_current)(void *user, void *window, void *context, std::string &error) = nullptr;
    void *(*current_context)(void *user) = nullptr;
    void (*swap_window)(void *user, void *window) = nullptr;
    bool (*set_swap_interval)(void *user, int interval, std::string &error) = nullptr;
    void (*drawable_size)(void *user, void *window, int &width, int &height) = nullptr;
    void *(*proc_address)(void *user, const char *name) = nullptr;
    void *user = nullptr;
};

SdlGlOps default_sdl_gl_ops();

class SdlGlContext final : public GlContext {
  public:
    SdlGlContext() = default;
    ~SdlGlContext() override;

    SdlGlContext(const SdlGlContext &) = delete;
    SdlGlContext &operator=(const SdlGlContext &) = delete;
    SdlGlContext(SdlGlContext &&) = delete;
    SdlGlContext &operator=(SdlGlContext &&) = delete;

    bool initialize(uint32_t width, uint32_t height, std::string &error) override;
    bool initialize(const SdlGlConfig &config, std::string &error);
    bool initialize(const SdlGlConfig &config, const SdlGlOps &ops, std::string &error);
    bool shutdown(std::string &error);

    bool make_current(std::string &error) override;
    bool release_current(std::string &error) override;
    bool swap_buffers(std::string &error) override;
    bool set_swap_interval(int interval, std::string &error);
    bool drawable_size(int &width, int &height, std::string &error) const override;
    bool direct_present() const override {
        return true;
    }
    bool version(int &major, int &minor, std::string &error) const override;
    void *proc_address(const char *name) const override;
    bool current() const override;
    bool initialized() const {
        return context_ != nullptr;
    }
    void *window() const {
        return window_;
    }
    void *native_context() const {
        return context_;
    }

  private:
    SdlGlOps ops_{};
    void *window_ = nullptr;
    void *context_ = nullptr;
    bool owns_video_ = false;
    std::thread::id owner_thread_;

    bool check_owner_thread(std::string &error) const;
    void rollback_init();
};

void set_shared_sdl_gl_context(SdlGlContext *context);

} // namespace d3d9_gl
