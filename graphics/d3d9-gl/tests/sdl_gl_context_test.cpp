#include "sdl_gl_context.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>

namespace {

int32_t g_fake_major = 4;
int32_t g_fake_minor = 3;

#if defined(_WIN32)
void __stdcall fake_get_integerv(uint32_t pname, int32_t *out) {
#else
void fake_get_integerv(uint32_t pname, int32_t *out) {
#endif
    if (!out)
        return;
    if (pname == 0x821bu)
        *out = g_fake_major;
    else if (pname == 0x821cu)
        *out = g_fake_minor;
}

struct FakeSdlState {
    bool video_initialized = false;
    int video_init_calls = 0;
    int video_quit_calls = 0;
    int window_creates = 0;
    int window_destroys = 0;
    int context_creates = 0;
    int context_destroys = 0;
    int swap_calls = 0;
    int swap_interval = -99;
    int drawable_w = 1280;
    int drawable_h = 720;
    void *active_window = nullptr;
    void *active_context = nullptr;
    std::map<d3d9_gl::SdlGlAttribute, int> attributes;

    bool fail_init_video = false;
    bool fail_create_window = false;
    bool fail_create_context = false;
    bool fail_make_current = false;
    bool fail_swap_interval = false;
    bool omit_get_integerv = false;
};

d3d9_gl::SdlGlOps make_fake_ops(FakeSdlState &state) {
    d3d9_gl::SdlGlOps ops{};
    ops.user = &state;
    ops.init_video = [](void *u, bool &owned, std::string &err) -> bool {
        auto &s = *static_cast<FakeSdlState *>(u);
        ++s.video_init_calls;
        if (s.fail_init_video) {
            err = "fake init_video failed";
            return false;
        }
        owned = !s.video_initialized;
        s.video_initialized = true;
        return true;
    };
    ops.quit_video = [](void *u) {
        auto &s = *static_cast<FakeSdlState *>(u);
        ++s.video_quit_calls;
        s.video_initialized = false;
    };
    ops.set_gl_attribute = [](void *u, d3d9_gl::SdlGlAttribute attr, int value,
                              std::string &) -> bool {
        auto &s = *static_cast<FakeSdlState *>(u);
        s.attributes[attr] = value;
        return true;
    };
    ops.create_window = [](void *u, const d3d9_gl::SdlGlConfig &cfg, std::string &err) -> void * {
        auto &s = *static_cast<FakeSdlState *>(u);
        ++s.window_creates;
        if (s.fail_create_window) {
            err = "fake create_window failed";
            return nullptr;
        }
        s.drawable_w = cfg.width;
        s.drawable_h = cfg.height;
        s.active_window =
            reinterpret_cast<void *>(static_cast<uintptr_t>(0x1000u + s.window_creates));
        return s.active_window;
    };
    ops.destroy_window = [](void *u, void *win) {
        auto &s = *static_cast<FakeSdlState *>(u);
        if (win == s.active_window)
            s.active_window = nullptr;
        ++s.window_destroys;
    };
    ops.create_context = [](void *u, void *, std::string &err) -> void * {
        auto &s = *static_cast<FakeSdlState *>(u);
        ++s.context_creates;
        if (s.fail_create_context) {
            err = "fake create_context failed";
            return nullptr;
        }
        return reinterpret_cast<void *>(static_cast<uintptr_t>(0x2000u + s.context_creates));
    };
    ops.destroy_context = [](void *u, void *ctx) {
        auto &s = *static_cast<FakeSdlState *>(u);
        if (ctx == s.active_context)
            s.active_context = nullptr;
        ++s.context_destroys;
    };
    ops.make_current = [](void *u, void *, void *ctx, std::string &err) -> bool {
        auto &s = *static_cast<FakeSdlState *>(u);
        if (s.fail_make_current && ctx != nullptr) {
            err = "fake make_current failed";
            return false;
        }
        s.active_context = ctx;
        return true;
    };
    ops.current_context = [](void *u) -> void * {
        return static_cast<FakeSdlState *>(u)->active_context;
    };
    ops.swap_window = [](void *u, void *) { ++static_cast<FakeSdlState *>(u)->swap_calls; };
    ops.set_swap_interval = [](void *u, int interval, std::string &err) -> bool {
        auto &s = *static_cast<FakeSdlState *>(u);
        if (s.fail_swap_interval) {
            err = "fake swap_interval failed";
            return false;
        }
        s.swap_interval = interval;
        return true;
    };
    ops.drawable_size = [](void *u, void *, int &w, int &h) {
        const auto &s = *static_cast<FakeSdlState *>(u);
        w = s.drawable_w;
        h = s.drawable_h;
    };
    ops.proc_address = [](void *u, const char *name) -> void * {
        const auto &s = *static_cast<FakeSdlState *>(u);
        if (!s.omit_get_integerv && std::strcmp(name, "glGetIntegerv") == 0)
            return reinterpret_cast<void *>(&fake_get_integerv);
        if (std::strcmp(name, "glClear") == 0)
            return reinterpret_cast<void *>(static_cast<uintptr_t>(0xdeadbeefu));
        return nullptr;
    };
    return ops;
}

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                   \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

} // namespace

int main() {
    g_fake_major = 4;
    g_fake_minor = 3;

    {
        FakeSdlState state;
        d3d9_gl::SdlGlContext ctx;
        d3d9_gl::SdlGlConfig cfg{};
        cfg.title = "Switch GL";
        cfg.width = 1920;
        cfg.height = 1080;
        cfg.fullscreen = true;
        std::string err;

        CHECK(ctx.initialize(cfg, make_fake_ops(state), err));
        CHECK(ctx.initialized());
        CHECK(ctx.current());
        CHECK(state.attributes[d3d9_gl::SdlGlAttribute::MajorVersion] == 4);
        CHECK(state.attributes[d3d9_gl::SdlGlAttribute::MinorVersion] == 3);
        CHECK(state.attributes[d3d9_gl::SdlGlAttribute::ProfileCore] == 1);
        CHECK(state.attributes[d3d9_gl::SdlGlAttribute::DepthSize] == 24);
        CHECK(state.attributes[d3d9_gl::SdlGlAttribute::StencilSize] == 8);

        int maj = 0, min = 0;
        CHECK(ctx.version(maj, min, err));
        CHECK(maj == 4 && min == 3);

        int w = 0, h = 0;
        CHECK(ctx.drawable_size(w, h, err));
        CHECK(w == 1920 && h == 1080);

        CHECK(ctx.set_swap_interval(1, err));
        CHECK(state.swap_interval == 1);
        CHECK(ctx.swap_buffers(err));
        CHECK(state.swap_calls == 1);
        CHECK(ctx.proc_address("glClear") != nullptr);

        std::string thread_err;
        bool wrong_thread_ok = true;
        std::thread other([&]() { wrong_thread_ok = ctx.swap_buffers(thread_err); });
        other.join();
        CHECK(!wrong_thread_ok);
        CHECK(thread_err.find("owner thread") != std::string::npos);

        CHECK(ctx.release_current(err));
        CHECK(!ctx.current());
        CHECK(!ctx.swap_buffers(err));
        CHECK(ctx.make_current(err));
        CHECK(ctx.current());
        CHECK(ctx.shutdown(err));
        CHECK(!ctx.initialized());
        CHECK(state.context_destroys == 1);
        CHECK(state.window_destroys == 1);
        CHECK(state.video_quit_calls == 1);
    }

    {
        FakeSdlState state;
        state.video_initialized = true;
        d3d9_gl::SdlGlContext ctx;
        std::string err;
        CHECK(ctx.initialize(d3d9_gl::SdlGlConfig{}, make_fake_ops(state), err));
        CHECK(ctx.shutdown(err));
        CHECK(state.video_quit_calls == 0);
        CHECK(state.video_initialized);
    }

    {
        FakeSdlState state;
        g_fake_major = 4;
        g_fake_minor = 1;
        d3d9_gl::SdlGlContext ctx;
        std::string err;
        CHECK(!ctx.initialize(d3d9_gl::SdlGlConfig{}, make_fake_ops(state), err));
        CHECK(err.find("4.1") != std::string::npos);
        CHECK(!ctx.initialized());
        CHECK(state.context_destroys == 1);
        CHECK(state.window_destroys == 1);
        CHECK(state.video_quit_calls == 1);
        g_fake_major = 4;
        g_fake_minor = 3;
    }

    {
        FakeSdlState state;
        state.fail_create_context = true;
        d3d9_gl::SdlGlContext ctx;
        std::string err;
        CHECK(!ctx.initialize(d3d9_gl::SdlGlConfig{}, make_fake_ops(state), err));
        CHECK(state.window_creates == 1 && state.window_destroys == 1);
        CHECK(state.context_destroys == 0);
        CHECK(state.video_quit_calls == 1);
    }

    {
        FakeSdlState state;
        d3d9_gl::SdlGlContext ctx;
        d3d9_gl::SdlGlConfig bad{};
        bad.width = 0;
        std::string err;
        CHECK(!ctx.initialize(bad, make_fake_ops(state), err));
        CHECK(state.video_init_calls == 0);

        d3d9_gl::SdlGlConfig old_gl{};
        old_gl.major_version = 3;
        old_gl.minor_version = 3;
        CHECK(!ctx.initialize(old_gl, make_fake_ops(state), err));
        CHECK(state.video_init_calls == 0);
    }

    return 0;
}
