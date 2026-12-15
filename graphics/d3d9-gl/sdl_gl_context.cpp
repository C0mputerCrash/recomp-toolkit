#include "sdl_gl_context.h"

#include <cassert>
#include <cstdint>
#include <limits>
#include <memory>

#if defined(__SWITCH__) || defined(RECOMP_D3D9_GL_WITH_SDL2)
#include <SDL2/SDL.h>
#endif

namespace d3d9_gl {
namespace {

constexpr uint32_t gl_major_version_enum = 0x821bu;
constexpr uint32_t gl_minor_version_enum = 0x821cu;

#if defined(_WIN32)
using GlGetIntegervProc = void(__stdcall *)(uint32_t, int32_t *);
#else
using GlGetIntegervProc = void (*)(uint32_t, int32_t *);
#endif

bool ops_valid(const SdlGlOps &ops, std::string &error) {
    if (!ops.init_video || !ops.quit_video || !ops.set_gl_attribute || !ops.create_window ||
        !ops.destroy_window || !ops.create_context || !ops.destroy_context || !ops.make_current ||
        !ops.current_context || !ops.swap_window || !ops.set_swap_interval || !ops.drawable_size ||
        !ops.proc_address) {
        error = "SDL GL backend operations table is incomplete";
        return false;
    }
    return true;
}

bool config_valid(const SdlGlConfig &config, std::string &error) {
    if (config.width <= 0 || config.height <= 0) {
        error = "SDL GL window dimensions must be positive";
        return false;
    }
    if (config.major_version < 4 || (config.major_version == 4 && config.minor_version < 3)) {
        error = "SDL GL context requires OpenGL 4.3 or newer";
        return false;
    }
    if (config.depth_bits < 0 || config.stencil_bits < 0) {
        error = "SDL GL depth/stencil bit counts must be non-negative";
        return false;
    }
    return true;
}

#if defined(__SWITCH__) || defined(RECOMP_D3D9_GL_WITH_SDL2)

std::string sdl_error(const char *operation) {
    const char *msg = SDL_GetError();
    return std::string(operation) + " failed: " + (msg && *msg ? msg : "unknown SDL error");
}

bool sdl_init_video(void *, bool &owned, std::string &error) {
    owned = false;
    if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0)
        return true;
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        error = sdl_error("SDL_InitSubSystem(SDL_INIT_VIDEO)");
        return false;
    }
    owned = true;
    return true;
}

void sdl_quit_video(void *) {
    if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) != 0)
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

bool sdl_set_gl_attribute(void *, SdlGlAttribute attr, int value, std::string &error) {
    SDL_GLattr sdl_attr = SDL_GL_CONTEXT_MAJOR_VERSION;
    switch (attr) {
    case SdlGlAttribute::MajorVersion:
        sdl_attr = SDL_GL_CONTEXT_MAJOR_VERSION;
        break;
    case SdlGlAttribute::MinorVersion:
        sdl_attr = SDL_GL_CONTEXT_MINOR_VERSION;
        break;
    case SdlGlAttribute::ProfileCore:
        sdl_attr = SDL_GL_CONTEXT_PROFILE_MASK;
        value = value ? SDL_GL_CONTEXT_PROFILE_CORE : 0;
        break;
    case SdlGlAttribute::DoubleBuffer:
        sdl_attr = SDL_GL_DOUBLEBUFFER;
        break;
    case SdlGlAttribute::DepthSize:
        sdl_attr = SDL_GL_DEPTH_SIZE;
        break;
    case SdlGlAttribute::StencilSize:
        sdl_attr = SDL_GL_STENCIL_SIZE;
        break;
    case SdlGlAttribute::RedSize:
        sdl_attr = SDL_GL_RED_SIZE;
        break;
    case SdlGlAttribute::GreenSize:
        sdl_attr = SDL_GL_GREEN_SIZE;
        break;
    case SdlGlAttribute::BlueSize:
        sdl_attr = SDL_GL_BLUE_SIZE;
        break;
    case SdlGlAttribute::AlphaSize:
        sdl_attr = SDL_GL_ALPHA_SIZE;
        break;
    }
    if (SDL_GL_SetAttribute(sdl_attr, value) != 0) {
        error = sdl_error("SDL_GL_SetAttribute");
        return false;
    }
    return true;
}

void *sdl_create_window(void *, const SdlGlConfig &config, std::string &error) {
    Uint32 flags = SDL_WINDOW_OPENGL;
    if (config.fullscreen)
        flags |= SDL_WINDOW_FULLSCREEN;
    if (config.hidden)
        flags |= SDL_WINDOW_HIDDEN;
#if defined(__SWITCH__)
    flags &= ~static_cast<Uint32>(SDL_WINDOW_HIDDEN);
    flags |= SDL_WINDOW_FULLSCREEN;
#endif
    const char *title = config.title ? config.title : "";
    SDL_Window *window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          config.width, config.height, flags);
    if (!window) {
        error = sdl_error("SDL_CreateWindow");
        return nullptr;
    }
    return window;
}

void sdl_destroy_window(void *, void *window) {
    if (window)
        SDL_DestroyWindow(static_cast<SDL_Window *>(window));
}

void *sdl_create_context(void *, void *window, std::string &error) {
    SDL_GLContext ctx = SDL_GL_CreateContext(static_cast<SDL_Window *>(window));
    if (!ctx) {
        error = sdl_error("SDL_GL_CreateContext");
        return nullptr;
    }
    return ctx;
}

void sdl_destroy_context(void *, void *context) {
    if (context)
        SDL_GL_DeleteContext(context);
}

bool sdl_make_current(void *, void *window, void *context, std::string &error) {
    if (SDL_GL_MakeCurrent(static_cast<SDL_Window *>(window), context) != 0) {
        error = sdl_error("SDL_GL_MakeCurrent");
        return false;
    }
    return true;
}

void *sdl_current_context(void *) {
    return SDL_GL_GetCurrentContext();
}

void sdl_swap_window(void *, void *window) {
    SDL_GL_SwapWindow(static_cast<SDL_Window *>(window));
}

bool sdl_set_swap_interval(void *, int interval, std::string &error) {
    if (SDL_GL_SetSwapInterval(interval) != 0) {
        error = sdl_error("SDL_GL_SetSwapInterval");
        return false;
    }
    return true;
}

void sdl_drawable_size(void *, void *window, int &width, int &height) {
    SDL_GL_GetDrawableSize(static_cast<SDL_Window *>(window), &width, &height);
}

void *sdl_proc_address(void *, const char *name) {
    return SDL_GL_GetProcAddress(name);
}

#endif

SdlGlContext *g_shared_sdl_gl_context = nullptr;

class SharedSdlGlContext final : public GlContext {
  public:
    explicit SharedSdlGlContext(SdlGlContext *owner) : owner_(owner) {}

    bool initialize(uint32_t, uint32_t, std::string &error) override {
        if (!owner_ || !owner_->initialized()) {
            error = "Shared SDL GL context is not initialized";
            return false;
        }
        return owner_->make_current(error);
    }
    bool make_current(std::string &error) override {
        return owner_->make_current(error);
    }
    bool release_current(std::string &error) override {
        return owner_->release_current(error);
    }
    bool version(int &major, int &minor, std::string &error) const override {
        return owner_->version(major, minor, error);
    }
    void *proc_address(const char *name) const override {
        return owner_->proc_address(name);
    }
    bool current() const override {
        return owner_->current();
    }
    bool direct_present() const override {
        return true;
    }
    bool swap_buffers(std::string &error) override {
        return owner_->swap_buffers(error);
    }
    bool drawable_size(int &width, int &height, std::string &error) const override {
        return owner_->drawable_size(width, height, error);
    }

  private:
    SdlGlContext *owner_;
};

} // namespace

void set_shared_sdl_gl_context(SdlGlContext *context) {
    g_shared_sdl_gl_context = context;
}

#if defined(RECOMP_D3D9_GL_SDL2_CONTEXT)
std::unique_ptr<GlContext> create_platform_gl_context() {
    if (g_shared_sdl_gl_context)
        return std::make_unique<SharedSdlGlContext>(g_shared_sdl_gl_context);
    return std::make_unique<SdlGlContext>();
}
#endif

SdlGlOps default_sdl_gl_ops() {
    SdlGlOps ops{};
#if defined(__SWITCH__) || defined(RECOMP_D3D9_GL_WITH_SDL2)
    ops.init_video = sdl_init_video;
    ops.quit_video = sdl_quit_video;
    ops.set_gl_attribute = sdl_set_gl_attribute;
    ops.create_window = sdl_create_window;
    ops.destroy_window = sdl_destroy_window;
    ops.create_context = sdl_create_context;
    ops.destroy_context = sdl_destroy_context;
    ops.make_current = sdl_make_current;
    ops.current_context = sdl_current_context;
    ops.swap_window = sdl_swap_window;
    ops.set_swap_interval = sdl_set_swap_interval;
    ops.drawable_size = sdl_drawable_size;
    ops.proc_address = sdl_proc_address;
#endif
    return ops;
}

SdlGlContext::~SdlGlContext() {
    std::string error;
    const bool closed = shutdown(error);
    assert(closed && "SDL GL context must be destroyed on its owner thread");
    (void)closed;
}

bool SdlGlContext::initialize(uint32_t width, uint32_t height, std::string &error) {
    if (!width || !height || width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        height > static_cast<uint32_t>(std::numeric_limits<int>::max())) {
        error = "SDL GL context dimensions must be positive and fit SDL's integer range";
        return false;
    }
    SdlGlConfig config{};
    config.title = "Recomp D3D9 GL";
    config.width = static_cast<int>(width);
    config.height = static_cast<int>(height);
    config.hidden = true;
    config.double_buffer = false;
    return initialize(config, error);
}

bool SdlGlContext::check_owner_thread(std::string &error) const {
    if (std::this_thread::get_id() != owner_thread_) {
        error = "SDL GL context must be used on its owner thread";
        return false;
    }
    return true;
}

void SdlGlContext::rollback_init() {
    if (context_) {
        if (ops_.current_context && ops_.current_context(ops_.user) == context_ &&
            ops_.make_current) {
            std::string ignored;
            ops_.make_current(ops_.user, nullptr, nullptr, ignored);
        }
        if (ops_.destroy_context)
            ops_.destroy_context(ops_.user, context_);
        context_ = nullptr;
    }
    if (window_) {
        if (ops_.destroy_window)
            ops_.destroy_window(ops_.user, window_);
        window_ = nullptr;
    }
    if (owns_video_) {
        if (ops_.quit_video)
            ops_.quit_video(ops_.user);
        owns_video_ = false;
    }
    ops_ = SdlGlOps{};
    owner_thread_ = std::thread::id{};
}

bool SdlGlContext::initialize(const SdlGlConfig &config, std::string &error) {
    return initialize(config, default_sdl_gl_ops(), error);
}

bool SdlGlContext::initialize(const SdlGlConfig &config, const SdlGlOps &ops, std::string &error) {
    if (context_) {
        error = "SDL GL context is already initialized";
        return false;
    }
    if (!config_valid(config, error) || !ops_valid(ops, error))
        return false;

    ops_ = ops;
    owner_thread_ = std::this_thread::get_id();

    bool owns_video = false;
    if (!ops_.init_video(ops_.user, owns_video, error)) {
        rollback_init();
        return false;
    }
    owns_video_ = owns_video;

    const struct {
        SdlGlAttribute attr;
        int value;
    } attributes[] = {
        {SdlGlAttribute::MajorVersion, config.major_version},
        {SdlGlAttribute::MinorVersion, config.minor_version},
        {SdlGlAttribute::ProfileCore, 1},
        {SdlGlAttribute::DoubleBuffer, config.double_buffer ? 1 : 0},
        {SdlGlAttribute::RedSize, 8},
        {SdlGlAttribute::GreenSize, 8},
        {SdlGlAttribute::BlueSize, 8},
        {SdlGlAttribute::AlphaSize, 8},
        {SdlGlAttribute::DepthSize, config.depth_bits},
        {SdlGlAttribute::StencilSize, config.stencil_bits},
    };
    for (const auto &entry : attributes) {
        if (!ops_.set_gl_attribute(ops_.user, entry.attr, entry.value, error)) {
            rollback_init();
            return false;
        }
    }

    window_ = ops_.create_window(ops_.user, config, error);
    if (!window_) {
        rollback_init();
        return false;
    }

    context_ = ops_.create_context(ops_.user, window_, error);
    if (!context_) {
        rollback_init();
        return false;
    }

    if (!ops_.make_current(ops_.user, window_, context_, error)) {
        rollback_init();
        return false;
    }

    int major = 0;
    int minor = 0;
    if (!version(major, minor, error)) {
        rollback_init();
        return false;
    }
    if (major < config.major_version ||
        (major == config.major_version && minor < config.minor_version)) {
        error = "SDL GL context version " + std::to_string(major) + "." + std::to_string(minor) +
                " is older than requested " + std::to_string(config.major_version) + "." +
                std::to_string(config.minor_version);
        rollback_init();
        return false;
    }

    return true;
}

bool SdlGlContext::shutdown(std::string &error) {
    if (!context_ && !window_ && !owns_video_)
        return true;
    if (!check_owner_thread(error))
        return false;
    rollback_init();
    return true;
}

bool SdlGlContext::make_current(std::string &error) {
    if (!context_ || !window_) {
        error = "SDL GL context is not initialized";
        return false;
    }
    if (!check_owner_thread(error))
        return false;
    return ops_.make_current(ops_.user, window_, context_, error);
}

bool SdlGlContext::release_current(std::string &error) {
    if (!context_)
        return true;
    if (!check_owner_thread(error))
        return false;
    if (!current())
        return true;
    return ops_.make_current(ops_.user, nullptr, nullptr, error);
}

bool SdlGlContext::swap_buffers(std::string &error) {
    if (!context_ || !window_) {
        error = "SDL GL context is not initialized";
        return false;
    }
    if (!check_owner_thread(error))
        return false;
    if (!current()) {
        error = "SDL GL context is not current";
        return false;
    }
    ops_.swap_window(ops_.user, window_);
    return true;
}

bool SdlGlContext::set_swap_interval(int interval, std::string &error) {
    if (!context_) {
        error = "SDL GL context is not initialized";
        return false;
    }
    if (!check_owner_thread(error))
        return false;
    if (!current()) {
        error = "SDL GL context is not current";
        return false;
    }
    return ops_.set_swap_interval(ops_.user, interval, error);
}

bool SdlGlContext::drawable_size(int &width, int &height, std::string &error) const {
    if (!window_) {
        error = "SDL GL context is not initialized";
        return false;
    }
    if (!check_owner_thread(error))
        return false;
    int w = 0;
    int h = 0;
    ops_.drawable_size(ops_.user, window_, w, h);
    if (w <= 0 || h <= 0) {
        error = "SDL GL drawable size is non-positive";
        return false;
    }
    width = w;
    height = h;
    return true;
}

bool SdlGlContext::version(int &major, int &minor, std::string &error) const {
    if (!context_) {
        error = "SDL GL context is not initialized";
        return false;
    }
    if (!check_owner_thread(error))
        return false;
    if (!current()) {
        error = "SDL GL context is not current";
        return false;
    }
    auto get_integer = reinterpret_cast<GlGetIntegervProc>(proc_address("glGetIntegerv"));
    if (!get_integer) {
        error = "SDL GL backend could not resolve glGetIntegerv";
        return false;
    }
    int32_t maj = 0;
    int32_t min = 0;
    get_integer(gl_major_version_enum, &maj);
    get_integer(gl_minor_version_enum, &min);
    if (maj <= 0 || min < 0) {
        error = "SDL GL backend returned an invalid OpenGL version";
        return false;
    }
    major = maj;
    minor = min;
    return true;
}

void *SdlGlContext::proc_address(const char *name) const {
    if (!current() || !name || !*name || !ops_.proc_address)
        return nullptr;
    return ops_.proc_address(ops_.user, name);
}

bool SdlGlContext::current() const {
    if (!context_ || owner_thread_ != std::this_thread::get_id() || !ops_.current_context)
        return false;
    return ops_.current_context(ops_.user) == context_;
}

} // namespace d3d9_gl
