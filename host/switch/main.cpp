// switch/main.cpp - Nintendo Switch SDL2 + OpenGL 4.3 Core host entry point.
#include <switch.h>
#include <unistd.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>

#include "game_config.h"
#include "version.h"
#include "../../dx/dx.h"
#include "../../dx/host_api.h"
#include "../../graphics/d3d9-gl/sdl_gl_context.h"
#include "../../platform/os.h"
#include "../../platform/frame_metrics.h"
#include "../../platform/os_switch_paths.h"
#include "../../platform/os_switch_sampler.h"
#include "../../platform/os_switch_thread.h"
#include "../../platform/switch_code_pages.h"
#include "../../platform/switch_memory.h"
#include "../../runtime/layout.h"
#include "../../runtime/loader.h"
#include "../../runtime/memory.h"
#include "../../runtime/profile.h"
#include "../../runtime/win32.h"
#include "../boot.h"
#include "../audio.h"
#include "system.h"
#include "cursor_overlay.h"
#include "startup_splash.h"
#include "../input.h"
#include "../input_gate.h"
#include "../present.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

enum {
    WM_CLOSE_ = 0x0010,
    WM_KEYDOWN_ = 0x0100,
    WM_KEYUP_ = 0x0101,
    WM_MOUSEMOVE_ = 0x0200,
    WM_LBUTTONDOWN_ = 0x0201,
    WM_LBUTTONUP_ = 0x0202,
    WM_RBUTTONDOWN_ = 0x0204,
    WM_RBUTTONUP_ = 0x0205,
    WM_MBUTTONDOWN_ = 0x0207,
    WM_MBUTTONUP_ = 0x0208,
    WM_MOUSEWHEEL_ = 0x020a,
};

constexpr int kDefaultWidth = 1280;
constexpr int kDefaultHeight = 720;

FILE *g_log = nullptr;
std::atomic<const char *> g_hid_guard_api{nullptr};
bool g_hid_guard_reported = false;
std::string g_app_dir;
std::string g_gamefiles_dir;
std::string g_exe_path;
std::string g_log_path;

d3d9_gl::SdlGlContext g_gl;
SDL_Window *switch_window() {
#if defined(RECOMP_D3D9_DEKO3D)
    return nullptr;
#else
    return static_cast<SDL_Window *>(g_gl.window());
#endif
}
SDL_GameController *g_controller = nullptr;
#if defined(RECOMP_D3D9_DEKO3D)
PadState g_native_pad{};
std::atomic<bool> g_native_pad_connected{false};
std::atomic<int> g_cursor_draw_x{kDefaultWidth / 2}, g_cursor_draw_y{kDefaultHeight / 2};
std::atomic<bool> g_cursor_used{false};
#endif
std::atomic<bool> g_close_requested{false};
bool g_close_sent = false;
int g_guest_w = kDefaultWidth;
int g_guest_h = kDefaultHeight;
double g_cursor_x = kDefaultWidth * 0.5;
double g_cursor_y = kDefaultHeight * 0.5;
uint8_t g_mouse_buttons = 0;
uint32_t g_last_tick_ms = 0;
uint32_t g_last_log_sync_ms = 0;
uint32_t g_last_log_flush_ms = 0;
long g_last_log_sync_position = -1;
uint64_t g_present_count = 0;
bool g_sample_timeline_clocks = false;
bool g_finger_active = false;
SDL_TouchID g_touch_id = 0;
SDL_FingerID g_finger_id = 0;
unsigned g_input_sources_seen = 0;
unsigned g_button_trace_count = 0;

// GDI/DirectDraw fallback texture upload state (used if guest presents before D3D9-GL).
struct FallbackGl {
    bool loaded = false;
    bool failed = false;
    GLuint tex = 0;
    GLuint fbo = 0;
    int tex_w = 0;
    int tex_h = 0;
    std::vector<uint8_t> rgba;
    decltype(&glGenTextures) gen_textures = nullptr;
    decltype(&glDeleteTextures) delete_textures = nullptr;
    decltype(&glBindTexture) bind_texture = nullptr;
    decltype(&glTexImage2D) tex_image_2d = nullptr;
    decltype(&glTexSubImage2D) tex_sub_image_2d = nullptr;
    decltype(&glTexParameteri) tex_parameteri = nullptr;
    PFNGLGENFRAMEBUFFERSPROC gen_framebuffers = nullptr;
    PFNGLDELETEFRAMEBUFFERSPROC delete_framebuffers = nullptr;
    PFNGLBINDFRAMEBUFFERPROC bind_framebuffer = nullptr;
    PFNGLFRAMEBUFFERTEXTURE2DPROC framebuffer_texture_2d = nullptr;
    PFNGLBLITFRAMEBUFFERPROC blit_framebuffer = nullptr;
} g_fallback_gl;

void log_line(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    std::vprintf(fmt, args);
    va_end(args);
    std::printf("\n");
    std::fflush(stdout);
    if (g_log) {
        va_start(args, fmt);
        std::vfprintf(g_log, fmt, args);
        va_end(args);
        std::fprintf(g_log, "\n");
        std::fflush(g_log);
    }
}

void log_memory_info(const char *stage) {
    u64 total = 0, used = 0;
    const Result a = svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    const Result b = svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    log_line("[switch] memory %s total=%" PRIu64 " MiB used=%" PRIu64 " MiB rc=%08x/%08x", stage,
             uint64_t(total / (1024ull * 1024ull)), uint64_t(used / (1024ull * 1024ull)),
             unsigned(a), unsigned(b));
}

bool file_exists(const std::string &path) {
    OsStat st{};
    return os_stat(path.c_str(), &st) == 0 && st.is_regular;
}

bool setting_enabled(const char *name, const char *flag) {
    if (const char *value = os_getenv(name))
        return value[0] == '1' && value[1] == '\0';
    return file_exists(g_app_dir + "/" + flag);
}

void set_default_env(const char *name, const char *value) {
    if (!os_getenv(name))
        os_setenv(name, value);
}

bool dir_exists(const std::string &path) {
    OsStat st{};
    return os_stat(path.c_str(), &st) == 0 && st.is_dir;
}

void ensure_dir(const std::string &path) {
    if (!path.empty() && !dir_exists(path))
        os_mkdir(path.c_str());
}

std::string dirname_of(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string stem_of(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    const std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
    const size_t dot = base.find_last_of('.');
    return dot == std::string::npos ? base : base.substr(0, dot);
}

void resolve_switch_paths(int argc, char **argv) {
    std::vector<std::string> candidates;
    if (const char *env_dir = os_getenv("RECOMP_SWITCH_DIR"); env_dir && *env_dir)
        candidates.emplace_back(env_dir);
    if (argc > 0 && argv && argv[0] && *argv[0]) {
        const std::string argv0 = argv[0];
        const std::string dir = dirname_of(argv0);
        const std::string stem = stem_of(argv0);
        if (!dir.empty() && dir != "sdmc:/switch" && dir != "sdmc:")
            candidates.push_back(dir);
        if (!stem.empty())
            candidates.push_back(std::string("sdmc:/switch/") + stem);
    }
    candidates.push_back(std::string("sdmc:/switch/") + RECOMP_APP_NAME);
    candidates.push_back(std::string("sdmc:/switch/") + RECOMP_GAME_ID);

    for (const auto &cand : candidates) {
        const std::string gf = cand + "/gamefiles";
        const std::string exe_gf = gf + "/" + RECOMP_EXECUTABLE;
        const std::string exe_root = cand + "/" + RECOMP_EXECUTABLE;
        if (file_exists(exe_gf)) {
            g_app_dir = cand;
            g_gamefiles_dir = gf;
            g_exe_path = exe_gf;
            return;
        }
        if (file_exists(exe_root)) {
            g_app_dir = cand;
            g_gamefiles_dir = cand;
            g_exe_path = exe_root;
            return;
        }
    }

    g_app_dir = candidates.front();
    g_gamefiles_dir = g_app_dir + "/gamefiles";
    g_exe_path = g_gamefiles_dir + "/" + RECOMP_EXECUTABLE;
}

void init_sd_logging() {
    ensure_dir("sdmc:/switch");
    ensure_dir(g_app_dir);
    ensure_dir(g_app_dir + "/profile");
    ensure_dir(g_app_dir + "/shader-cache");
    g_log_path = g_app_dir + "/switch-latest.log";
    if (std::freopen(g_log_path.c_str(), "w", stderr)) {
        // Flush the stream every 500 ms; sync changed data periodically.
        static char log_buffer[16384];
        std::setvbuf(stderr, log_buffer, _IOFBF, sizeof log_buffer);
        g_log = stderr;
    }
    log_line("== Switch host start (%s, version %s) ==", RECOMP_GAME_NAME, RECOMP_VERSION);
    log_line("[switch] app_dir=%s", g_app_dir.c_str());
    log_line("[switch] gamefiles_dir=%s", g_gamefiles_dir.c_str());
    log_line("[switch] exe_path=%s (exists=%d)", g_exe_path.c_str(),
             file_exists(g_exe_path) ? 1 : 0);
}

void apply_switch_defaults() {
    if (file_exists(g_app_dir + "/render-uncapped.flag"))
        os_setenv("RECOMP_RENDER_UNCAPPED", "1");
    if (!os_getenv("RECOMP_NATIVE_INFLATE"))
        os_setenv("RECOMP_NATIVE_INFLATE",
                  file_exists(g_app_dir + "/no-native-inflate.flag") ? "0" : "1");
    if (!os_getenv("RECOMP_SKIP_BINK"))
        os_setenv("RECOMP_SKIP_BINK", file_exists(g_app_dir + "/bink-playback.flag") ? "0" : "1");
    if (!os_getenv("RECOMP_PRESENT_YIELD_MS"))
        os_setenv("RECOMP_PRESENT_YIELD_MS",
                  file_exists(g_app_dir + "/no-load-yield.flag") ? "0" : "250");
    if (!os_getenv("RECOMP_SKIP_STARTUP_BINK"))
        os_setenv("RECOMP_SKIP_STARTUP_BINK",
                  file_exists(g_app_dir + "/startup-movies.flag") ? "0" : "1");
#if defined(RECOMP_D3D9_DEKO3D)
    os_setenv("RECOMP_D3D9_BACKEND", "deko3d");
    if (file_exists(g_app_dir + "/deko-metrics.flag") ||
        file_exists(g_app_dir + "/render-metrics.flag"))
        os_setenv("RECOMP_DEKO3D_METRICS", "1");
    if (file_exists(g_app_dir + "/deko-jit.flag"))
        os_setenv("RECOMP_DEKO3D_JIT", "1");
    if (file_exists(g_app_dir + "/deko-capture.flag"))
        os_setenv("RECOMP_DEKO3D_CAPTURE", "1");
    if (file_exists(g_app_dir + "/deko-pipeline-check.flag"))
        os_setenv("RECOMP_DEKO3D_PIPELINE_CHECK", "1");
    if (file_exists(g_app_dir + "/deko-direct-present.flag"))
        os_setenv("RECOMP_DEKO3D_DIRECT_PRESENT", "1");
    if (file_exists(g_app_dir + "/deko-conservative-flush.flag"))
        os_setenv("RECOMP_DEKO3D_CONSERVATIVE_FLUSH", "1");
    if (file_exists(g_app_dir + "/deko-full-texture-barrier.flag"))
        os_setenv("RECOMP_DEKO3D_FULL_TEXTURE_BARRIER", "1");
    if (file_exists(g_app_dir + "/deko-runtime-uam.flag"))
        os_setenv("RECOMP_DEKO3D_RUNTIME_UAM", "1");
    if (file_exists(g_app_dir + "/deko-shader-dump.flag"))
        os_setenv("RECOMP_DEKO3D_SHADER_DUMP", "1");
    if (file_exists(g_app_dir + "/deko-draw-trace.flag"))
        os_setenv("RECOMP_DEKO3D_DRAW_TRACE", "1");
    if (file_exists(g_app_dir + "/no-deko-bisect.flag"))
        os_setenv("RECOMP_DEKO3D_BISECT", "0");
    else if (file_exists(g_app_dir + "/deko-bisect-128.flag"))
        os_setenv("RECOMP_DEKO3D_BISECT", "2");
    else if (file_exists(g_app_dir + "/deko-bisect.flag"))
        os_setenv("RECOMP_DEKO3D_BISECT", "1");
    else
        os_setenv("RECOMP_DEKO3D_BISECT", "0");
#else
    if (!os_getenv("RECOMP_D3D9_BACKEND"))
        os_setenv("RECOMP_D3D9_BACKEND", "gl");
#endif
    if (!os_getenv("RECOMP_D3D9_LIMIT_DISPLAY_MODES"))
        os_setenv("RECOMP_D3D9_LIMIT_DISPLAY_MODES", "1");
    os_setenv("RECOMP_PROFILE_DIR", (g_app_dir + "/profile").c_str());
    os_setenv("RECOMP_RESOURCES_DIR", g_app_dir.c_str());
    os_setenv("RECOMP_D3D9_GL_PROGRAM_CACHE_DIR", (g_app_dir + "/shader-cache").c_str());
    const std::string fxo_dir = g_app_dir + "/fxo_cache";
    if (!os_getenv("RECOMP_D3DX_NATIVE_FXO_REPLAY_DIR") && dir_exists(fxo_dir))
        os_setenv("RECOMP_D3DX_NATIVE_FXO_REPLAY_DIR", fxo_dir.c_str());
    if (!os_getenv("RECOMP_D3DX_NATIVE_FXO_REPLAY_ID"))
        os_setenv("RECOMP_D3DX_NATIVE_FXO_REPLAY_ID", "anno-fxo-v1");
    const std::string fx_failure_dir = g_app_dir + "/d3dx-failures";
    if (!os_getenv("RECOMP_D3DX_FAILURE_DIR") && dir_exists(fx_failure_dir)) {
        os_setenv("RECOMP_D3DX_FAILURE_DIR", fx_failure_dir.c_str());
        log_line("[switch] bounded D3DX failure capture enabled: %s", fx_failure_dir.c_str());
    }
    const std::string fx_source_dir = g_app_dir + "/fxo-sources";
    if (!os_getenv("RECOMP_D3DX_FXO_SOURCE_DIR") && dir_exists(fx_source_dir)) {
        os_setenv("RECOMP_D3DX_FXO_SOURCE_DIR", fx_source_dir.c_str());
        log_line("[switch] bounded FXO source capture enabled: %s", fx_source_dir.c_str());
    }
    const std::string fx_trace_flag = g_app_dir + "/d3dx-trace.flag";
    if (!os_getenv("RECOMP_D3DX_TRACE_SOURCE") && file_exists(fx_trace_flag)) {
        os_setenv("RECOMP_D3DX_TRACE_SOURCE", "1");
        log_line("[switch] D3DX include/source tracing enabled");
    }
    const std::string present_trace_flag = g_app_dir + "/d3d9-present-trace.flag";
    if (!os_getenv("RECOMP_D3D9_GL_PRESENT_TRACE") && file_exists(present_trace_flag)) {
        os_setenv("RECOMP_D3D9_GL_PRESENT_TRACE", "1");
        if (!os_getenv("RECOMP_D3D9_GL_PRESENT_TRACE_STRIDE"))
            os_setenv("RECOMP_D3D9_GL_PRESENT_TRACE_STRIDE", "120");
        if (!os_getenv("RECOMP_D3D9_GL_PRESENT_TRACE_LIMIT"))
            os_setenv("RECOMP_D3D9_GL_PRESENT_TRACE_LIMIT", "40");
        log_line("[switch] bounded GL present readback trace enabled");
    }
    const std::string draw_trace_flag = g_app_dir + "/d3d9-draw-trace.flag";
    if (!os_getenv("RECOMP_D3D9_GL_DRAW_TRACE") && file_exists(draw_trace_flag)) {
        // One present frame: per-draw state and target pixels, backbuffer
        // mutations, and the GLSL sources of its shader pairs.
        os_setenv("RECOMP_D3D9_GL_DRAW_TRACE", "1");
        if (!os_getenv("RECOMP_D3D9_GL_DRAW_TRACE_FRAME"))
            os_setenv("RECOMP_D3D9_GL_DRAW_TRACE_FRAME", "600");
        if (!os_getenv("RECOMP_D3D9_GL_MUTATION_TRACE")) {
            os_setenv("RECOMP_D3D9_GL_MUTATION_TRACE", "1");
            os_setenv("RECOMP_D3D9_GL_MUTATION_TRACE_FRAME",
                      os_getenv("RECOMP_D3D9_GL_DRAW_TRACE_FRAME"));
        }
        log_line("[switch] single-frame GL draw trace enabled (frame %s)",
                 os_getenv("RECOMP_D3D9_GL_DRAW_TRACE_FRAME"));
    }
    os_setenv("RECOMP_EXE", g_exe_path.c_str());
    recomp_env_apply_file((g_app_dir + "/switches.txt").c_str());
    log_line("[switch] env RECOMP_SKIP_BINK=%s RECOMP_SKIP_STARTUP_BINK=%s "
             "RECOMP_NATIVE_INFLATE=%s RECOMP_PRESENT_YIELD_MS=%s RECOMP_D3D9_BACKEND=%s",
             os_getenv("RECOMP_SKIP_BINK"), os_getenv("RECOMP_SKIP_STARTUP_BINK"),
             os_getenv("RECOMP_NATIVE_INFLATE"), os_getenv("RECOMP_PRESENT_YIELD_MS"),
             os_getenv("RECOMP_D3D9_BACKEND"));
}

// Sets the elements of `text` (Tag=Value[;Tag=Value]) from `first` on in one file.
void apply_profile_settings(const std::string &path, const std::string &text, size_t first) {
    const std::string backup = path + ".bak";
    if (!file_exists(path) && file_exists(backup))
        std::rename(backup.c_str(), path.c_str());
    std::string data;
    if (FILE *in = std::fopen(path.c_str(), "rb")) {
        char chunk[4096];
        for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, in)) > 0;)
            data.append(chunk, n);
        std::fclose(in);
    }
    if (data.empty()) {
        log_line("[switch] profile settings: no %s yet", path.c_str());
        return;
    }
    bool changed = false;
    for (size_t at = first; at < text.size();) {
        size_t end = std::min(text.find(';', at), text.size());
        for (size_t next; end < text.size(); end = next) {
            next = std::min(text.find(';', end + 1), text.size());
            if (next == end + 1 || text.find('=', end) < next)
                break;
        }
        const std::string item = text.substr(at, end - at);
        at = end + 1;
        const size_t equals = item.find('=');
        if (equals == std::string::npos)
            continue;
        const std::string tag = item.substr(0, equals), value = item.substr(equals + 1);
        const std::string open = "<" + tag + ">";
        const size_t from = data.find(open);
        const size_t to = from == std::string::npos ? from : data.find("</" + tag + ">", from);
        if (to == std::string::npos) {
            log_line("[switch] profile settings: no element %s", tag.c_str());
            continue;
        }
        const size_t start = from + open.size();
        const std::string old = data.substr(start, to - start);
        log_line("[switch] profile settings: %s %s -> %s", tag.c_str(), old.c_str(), value.c_str());
        if (old != value) {
            data.replace(start, to - start, value);
            changed = true;
        }
    }
    if (!changed)
        return;
    const std::string temporary = path + ".new";
    FILE *out = std::fopen(temporary.c_str(), "wb");
    bool ok = out && std::fwrite(data.data(), 1, data.size(), out) == data.size();
    if (out)
        ok = std::fclose(out) == 0 && ok;
    // rename() does not replace an existing file on the SD card.
    if (ok) {
        std::remove(backup.c_str());
        ok = std::rename(path.c_str(), backup.c_str()) == 0;
        if (ok && std::rename(temporary.c_str(), path.c_str()) != 0) {
            std::rename(backup.c_str(), path.c_str());
            ok = false;
        }
    }
    if (!ok)
        log_line("[switch] profile settings: cannot write %s", path.c_str());
}

// RECOMP_PROFILE_SETTINGS=path/in/profile.xml[,path]|Tag=Value[;Tag=Value] sets elements
// of settings files the guest keeps in its profile, before the guest reads them.
void apply_profile_settings() {
    const char *spec = os_getenv("RECOMP_PROFILE_SETTINGS");
    if (!spec || !*spec)
        return;
    const std::string text = spec;
    const size_t bar = text.find('|');
    if (bar == std::string::npos || text.find("..") != std::string::npos) {
        log_line("[switch] profile settings: expected path|Tag=Value, got %s", spec);
        return;
    }
    for (size_t at = 0; at < bar;) {
        const size_t end = std::min(text.find(',', at), bar);
        apply_profile_settings(g_app_dir + "/profile/" + text.substr(at, end - at), text, bar + 1);
        at = end + 1;
    }
}

void switch_swap_window(void *, void *window) {
    if (!switch_draw_startup_splash(window, false))
        switch_draw_cursor(window, g_cursor_x, g_cursor_y, g_guest_w, g_guest_h,
                           g_input_sources_seen != 0 || g_button_trace_count != 0);
    SDL_GL_SwapWindow(static_cast<SDL_Window *>(window));
}

void post_mouse_move(double x, double y, const char *source, unsigned source_bit) {
    const int32_t old_x = int32_t(std::lround(g_cursor_x));
    const int32_t old_y = int32_t(std::lround(g_cursor_y));
    g_cursor_x = std::clamp(x, 0.0, double(std::max(1, g_guest_w) - 1));
    g_cursor_y = std::clamp(y, 0.0, double(std::max(1, g_guest_h) - 1));
    const int32_t gx = int32_t(std::lround(g_cursor_x));
    const int32_t gy = int32_t(std::lround(g_cursor_y));
#if defined(RECOMP_D3D9_DEKO3D)
    g_cursor_draw_x.store(gx, std::memory_order_relaxed);
    g_cursor_draw_y.store(gy, std::memory_order_relaxed);
    g_cursor_used.store(true, std::memory_order_relaxed);
#endif
    if (gx == old_x && gy == old_y)
        return;
    if (!(g_input_sources_seen & source_bit)) {
        g_input_sources_seen |= source_bit;
        log_line("[switch-input] first %s motion at %d,%d delta=%d,%d reads=%u", source, gx, gy,
                 gx - old_x, gy - old_y, host_input_read_count());
    }
    host_input_motion(gx, gy, gx - old_x, gy - old_y);
    host_post_client_mouse_message(host_main_window(), WM_MOUSEMOVE_, g_mouse_buttons, gx, gy);
}

void post_mouse_button(int button, bool down, const char *source) {
    static const uint8_t masks[] = {0x01u, 0x02u, 0x10u};
    static const uint32_t messages[][2] = {{WM_LBUTTONUP_, WM_LBUTTONDOWN_},
                                           {WM_RBUTTONUP_, WM_RBUTTONDOWN_},
                                           {WM_MBUTTONUP_, WM_MBUTTONDOWN_}};
    if (button < 0 || button >= 3)
        return;
    const uint8_t mask = masks[button];
    if (bool(g_mouse_buttons & mask) == down)
        return;
    if (down)
        g_mouse_buttons |= mask;
    else
        g_mouse_buttons &= ~mask;
    host_input_button(button, down);
    host_post_client_mouse_message(host_main_window(), messages[button][down ? 1 : 0],
                                   g_mouse_buttons, int32_t(std::lround(g_cursor_x)),
                                   int32_t(std::lround(g_cursor_y)));
    if (g_button_trace_count++ < 128)
        log_line("[switch-input] %s button=%d %s at %d,%d reads=%u", source, button,
                 down ? "down" : "up", int(std::lround(g_cursor_x)), int(std::lround(g_cursor_y)),
                 host_input_read_count());
}

void post_mouse_wheel(int notches) {
    const int32_t delta = notches * 120;
    host_input_wheel(delta);
    // The routed mouse queue takes moves and buttons only.
    const uint32_t x = uint16_t(std::lround(g_cursor_x)), y = uint16_t(std::lround(g_cursor_y));
    if (const uint32_t window = host_main_window())
        host_post_message(window, WM_MOUSEWHEEL_, (uint32_t(delta) << 16) | g_mouse_buttons,
                          (y << 16) | x);
}

// Zooms one notch at once and keeps going while the button is held.
void hold_zoom(int direction) {
    static int held = 0;
    static uint32_t next_ms = 0;
    const uint32_t now_ms = SDL_GetTicks();
    if (direction && (direction != held || int32_t(now_ms - next_ms) >= 0)) {
        post_mouse_wheel(direction);
        next_ms = now_ms + (direction == held ? 90 : 220);
    }
    held = direction;
}

// The right stick holds the arrow keys, two of them on a diagonal. x points right, y down.
void hold_arrows(double x, double y) {
    struct Arrow {
        uint16_t key;
        double x, y;
        bool held;
    };
    static Arrow arrows[] = {{0x7B /* kVK_LeftArrow */, -1, 0, false},
                             {0x7C /* kVK_RightArrow */, 1, 0, false},
                             {0x7D /* kVK_DownArrow */, 0, 1, false},
                             {0x7E /* kVK_UpArrow */, 0, -1, false}};
    const double length = std::hypot(x, y);
    for (Arrow &arrow : arrows) {
        const double along = x * arrow.x + y * arrow.y;
        // A held key lets go later than it is pressed, so the edge does not flicker.
        const bool hold =
            length > (arrow.held ? 0.25 : 0.35) && along > length * (arrow.held ? 0.30 : 0.42);
        if (hold == arrow.held)
            continue;
        arrow.held = hold;
        const HostKeyMapping mapping = host_key_mapping(arrow.key);
        host_input_key(arrow.key, hold);
        host_post_key_message(hold ? WM_KEYDOWN_ : WM_KEYUP_, mapping.vk,
                              host_key_lparam(mapping, hold, false, !hold));
    }
}

void post_sdl_mouse_position(int x, int y) {
    auto *window = switch_window();
    int w = 0, h = 0;
    if (window)
        SDL_GetWindowSize(window, &w, &h);
    if (w > 0 && h > 0)
        post_mouse_move(double(x) * g_guest_w / w, double(y) * g_guest_h / h, "mouse", 4);
}

int sdl_mouse_button(Uint8 button) {
    switch (button) {
    case SDL_BUTTON_LEFT:
        return 0;
    case SDL_BUTTON_RIGHT:
        return 1;
    case SDL_BUTTON_MIDDLE:
        return 2;
    default:
        return -1;
    }
}

void open_first_controller() {
    if (g_controller)
        return;
    const int count = SDL_NumJoysticks();
    for (int i = 0; i < count; ++i) {
        if (SDL_IsGameController(i)) {
            g_controller = SDL_GameControllerOpen(i);
            if (g_controller) {
                log_line("[switch] controller opened: %s", SDL_GameControllerName(g_controller));
                break;
            }
        }
    }
}

#if defined(RECOMP_D3D9_DEKO3D)
// Read the current Npad directly. SDL's controller can retain the handheld
// device across docking, even after the active input source changes.
void poll_deko_pad() {
    static bool left = false, right = false, plus = false;
    padUpdate(&g_native_pad);
    const bool connected = padIsConnected(&g_native_pad);
    const bool was_connected = g_native_pad_connected.exchange(connected);
    if (connected != was_connected)
        log_line("[switch-input] native pad connected=%d handheld=%d style=%x", int(connected),
                 int(padIsHandheld(&g_native_pad)), unsigned(padGetStyleSet(&g_native_pad)));
    const u64 buttons = connected ? padGetButtons(&g_native_pad) : 0;
    const bool new_left = (buttons & HidNpadButton_A) != 0;
    const bool new_right = (buttons & HidNpadButton_B) != 0;
    const bool new_plus = (buttons & HidNpadButton_Plus) != 0;
    if (new_left != left)
        post_mouse_button(0, new_left, "native-pad");
    if (new_right != right)
        post_mouse_button(1, new_right, "native-pad");
    if (new_plus != plus) {
        host_input_key(0x35, new_plus);
        host_post_key_message(new_plus ? WM_KEYDOWN_ : WM_KEYUP_, 0x1B, 0);
    }
    left = new_left;
    right = new_right;
    plus = new_plus;
    hold_zoom(int((buttons & HidNpadButton_ZR) != 0) - int((buttons & HidNpadButton_ZL) != 0));
    const HidAnalogStickState stick =
        connected ? padGetStickPos(&g_native_pad, 1) : HidAnalogStickState{};
    hold_arrows(stick.x / 32767.0, -stick.y / 32767.0);
}

// SDL's Switch video driver creates an EGL surface for every SDL window.
// The deko3d swapchain owns the native window, so poll touch directly.
void poll_deko_touch() {
    HidTouchScreenState state{};
    const auto count = hidGetTouchScreenStates(&state, 1);
    const HidTouchState *touch = nullptr;
    if (count) {
        for (int n = 0; n < std::min(state.count, 16); ++n) {
            if (!g_finger_active || state.touches[n].finger_id == g_finger_id) {
                touch = &state.touches[n];
                break;
            }
        }
    }
    if (touch) {
        if (!g_finger_active) {
            g_finger_active = true;
            g_finger_id = touch->finger_id;
        }
        post_mouse_move(double(touch->x) * g_guest_w / 1280.0, double(touch->y) * g_guest_h / 720.0,
                        "touch", 2);
        post_mouse_button(0, true, "touch");
    } else if (g_finger_active) {
        post_mouse_button(0, false, "touch");
        g_finger_active = false;
    }
}

void poll_deko_mouse() {
    static u64 last_sample = 0;
    static u32 last_buttons = 0;
    HidMouseState state{};
    if (!hidGetMouseStates(&state, 1) || state.sampling_number == last_sample)
        return;
    last_sample = state.sampling_number;
    if (state.delta_x || state.delta_y)
        post_mouse_move(g_cursor_x + double(state.delta_x) * 2.0 * g_guest_w / 1280.0,
                        g_cursor_y + double(state.delta_y) * 2.0 * g_guest_h / 720.0, "mouse", 4);
    constexpr u32 masks[] = {HidMouseButton_Left, HidMouseButton_Right, HidMouseButton_Middle};
    for (unsigned n = 0; n < std::size(masks); ++n)
        if ((state.buttons ^ last_buttons) & masks[n])
            post_mouse_button(int(n), (state.buttons & masks[n]) != 0, "mouse");
    last_buttons = state.buttons;
    if (state.wheel_delta_y)
        post_mouse_wheel(state.wheel_delta_y > 0 ? 1 : -1);
}
#endif

void pump_sdl_events() {
    if (const char *api = g_hid_guard_api.load(std::memory_order_acquire);
        api && !g_hid_guard_reported) {
        g_hid_guard_reported = true;
        log_line("[switch] input guard: HID shared memory unavailable at %s; returning empty input",
                 api);
    }
    if (!appletMainLoop()) {
        g_close_requested.store(true, std::memory_order_release);
        return;
    }

    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
        case SDL_QUIT:
            g_close_requested.store(true, std::memory_order_release);
            break;
        case SDL_CONTROLLERDEVICEADDED:
            open_first_controller();
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (g_controller && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(
                                    g_controller)) == event.cdevice.which) {
                SDL_GameControllerClose(g_controller);
                g_controller = nullptr;
            }
            break;
        case SDL_MOUSEMOTION:
            post_sdl_mouse_position(event.motion.x, event.motion.y);
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP: {
            const int button = sdl_mouse_button(event.button.button);
            if (button >= 0) {
                post_sdl_mouse_position(event.button.x, event.button.y);
                post_mouse_button(button, event.type == SDL_MOUSEBUTTONDOWN, "mouse");
            }
            break;
        }
        case SDL_MOUSEWHEEL:
            if (event.wheel.y)
                post_mouse_wheel(event.wheel.y);
            break;
        case SDL_FINGERDOWN:
            if (!g_finger_active) {
                g_finger_active = true;
                g_touch_id = event.tfinger.touchId;
                g_finger_id = event.tfinger.fingerId;
                post_mouse_move(event.tfinger.x * g_guest_w, event.tfinger.y * g_guest_h, "touch",
                                2);
                post_mouse_button(0, true, "touch");
            }
            break;
        case SDL_FINGERMOTION:
        case SDL_FINGERUP:
            if (g_finger_active && g_touch_id == event.tfinger.touchId &&
                g_finger_id == event.tfinger.fingerId) {
                post_mouse_move(event.tfinger.x * g_guest_w, event.tfinger.y * g_guest_h, "touch",
                                2);
                if (event.type == SDL_FINGERUP) {
                    post_mouse_button(0, false, "touch");
                    g_finger_active = false;
                }
            }
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP: {
            const bool down = event.type == SDL_CONTROLLERBUTTONDOWN;
            if (event.cbutton.button == SDL_CONTROLLER_BUTTON_A)
                post_mouse_button(0, down, "controller");
            else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_B)
                post_mouse_button(1, down, "controller");
            else if (event.cbutton.button == SDL_CONTROLLER_BUTTON_START) {
                host_input_key(0x35 /* kVK_Escape */, down);
                host_post_key_message(down ? WM_KEYDOWN_ : WM_KEYUP_, 0x1B /* VK_ESCAPE */, 0);
            }
            break;
        }
        default:
            break;
        }
    }

#if defined(RECOMP_D3D9_DEKO3D)
    poll_deko_pad();
    poll_deko_touch();
    poll_deko_mouse();
#endif
    const uint32_t now_ms = SDL_GetTicks();
    const double dt = g_last_tick_ms ? std::min(0.25, (now_ms - g_last_tick_ms) * 0.001) : 0.0;
    g_last_tick_ms = now_ms;
#if defined(RECOMP_D3D9_DEKO3D)
    if (g_native_pad_connected.load() && dt > 0.0) {
        const auto stick = padGetStickPos(&g_native_pad, 0);
        const auto axis = [](int v) {
            const double n = std::clamp(double(v) / 32767.0, -1.0, 1.0);
            return std::abs(n) < 0.18 ? 0.0 : n;
        };
        const double ax = axis(stick.x), ay = -axis(stick.y);
        if (ax || ay)
            post_mouse_move(g_cursor_x + ax * 640.0 * dt, g_cursor_y + ay * 640.0 * dt, "stick", 1);
    }
#else
    if (g_controller && dt > 0.0) {
        const auto norm_axis = [](SDL_GameController *c, SDL_GameControllerAxis axis) -> double {
            const double v = double(SDL_GameControllerGetAxis(c, axis)) / 32767.0;
            return std::abs(v) < 0.18 ? 0.0 : v;
        };
        const double ax = norm_axis(g_controller, SDL_CONTROLLER_AXIS_LEFTX);
        const double ay = norm_axis(g_controller, SDL_CONTROLLER_AXIS_LEFTY);
        hold_zoom(int(norm_axis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 0.5) -
                  int(norm_axis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 0.5));
        hold_arrows(norm_axis(g_controller, SDL_CONTROLLER_AXIS_RIGHTX),
                    norm_axis(g_controller, SDL_CONTROLLER_AXIS_RIGHTY));
        if (ax != 0.0 || ay != 0.0) {
            const double speed = 640.0;
            const double dx = ax * speed * dt;
            const double dy = ay * speed * dt;
            post_mouse_move(g_cursor_x + dx, g_cursor_y + dy, "stick", 1);
        }
        if (SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_START) &&
            SDL_GameControllerGetButton(g_controller, SDL_CONTROLLER_BUTTON_BACK)) {
            g_close_requested.store(true, std::memory_order_release);
        }
    }
#endif
}

// Input changes far less often than the guest's clock reads and baton waits ask for it.
bool poll_due() {
    static uint64_t next_ns = 0;
    const uint64_t now_ns = os_monotonic_ns();
    if (now_ns < next_ns)
        return false;
    next_ns = now_ns + 4000000;
    return true;
}

void on_tick() {
    if (!boot_on_run_thread())
        return;
    // The guest's clock reads drive this up to once per millisecond.
    if (!poll_due())
        return;
    switch_system_poll();
    if (switch_system_exit_requested())
        g_close_requested.store(true, std::memory_order_release);
    static bool was_docked = switch_system_docked();
    const bool docked = switch_system_docked();
    if (was_docked != docked) {
        was_docked = docked;
#if defined(RECOMP_D3D9_DEKO3D)
        log_line("[switch] operation mode changed; deko3d owns the native window");
#else
        auto *window = switch_window();
        if (window) {
            SDL_SetWindowSize(window, docked ? 1920 : 1280, docked ? 1080 : 720);
            int w = 0, h = 0;
#if defined(RECOMP_D3D9_DEKO3D)
            SDL_GetWindowSize(window, &w, &h);
#else
            SDL_GL_GetDrawableSize(window, &w, &h);
#endif
            log_line("[switch] mode change requested %dx%d drawable=%dx%d", docked ? 1920 : 1280,
                     docked ? 1080 : 720, w, h);
        }
#endif
    }
    pump_sdl_events();
    const uint32_t now_ms = SDL_GetTicks();
    if (g_log && now_ms - g_last_log_flush_ms >= 500) {
        g_last_log_flush_ms = now_ms;
        std::fflush(g_log);
        // SD-card sync can stall the game even when no log data changed.
        // Keep the stream current for diagnostics and sync changed data
        // periodically to limit stalls during loading and rendering.
        if (now_ms - g_last_log_sync_ms >= 5000) {
            g_last_log_sync_ms = now_ms;
            const long position = std::ftell(g_log);
            if (position >= 0 && position != g_last_log_sync_position &&
                ::fsync(STDERR_FILENO) == 0)
                g_last_log_sync_position = position;
        }
    }
    if (g_close_requested.load(std::memory_order_acquire) && !g_close_sent) {
        g_close_sent = true;
        boot_request_close("Switch close requested");
    }
}

int on_idle_wait(double seconds) {
    if (!boot_on_run_thread())
        return 0;
    // Zero means the scheduler waits for its baton next and wakes on the handoff itself.
    // Sleeping here would delay every handoff by at least a millisecond.
    if (seconds <= 0.0) {
        if (poll_due())
            pump_sdl_events();
        return g_close_requested.load(std::memory_order_acquire) ? 1 : 0;
    }
    const auto before = host_input_notify_count();
    pump_sdl_events();
    if (g_close_requested.load(std::memory_order_acquire) ||
        host_idle_wait_result(before, host_input_notify_count()))
        return 1;
    const Uint32 ms = Uint32(std::min(16.0, seconds * 1000.0));
    if (ms > 0)
        SDL_Delay(ms);
    return g_close_requested.load(std::memory_order_acquire) ? 1 : 0;
}

void on_report(FILE *out, bool abnormal) {
    log_line("[switch] run report (abnormal=%d, elapsed=%.3f s, presents=%" PRIu64 ")",
             abnormal ? 1 : 0, boot_elapsed(), g_present_count);
    if (out && out != stdout)
        std::fprintf(out, "switch presents=%" PRIu64 " elapsed=%.3f\n", g_present_count,
                     boot_elapsed());
}

bool ensure_fallback_gl() {
    if (g_fallback_gl.loaded)
        return !g_fallback_gl.failed;
    g_fallback_gl.loaded = true;
    auto resolve = [](const char *name) -> void * { return g_gl.proc_address(name); };
    g_fallback_gl.gen_textures =
        reinterpret_cast<decltype(g_fallback_gl.gen_textures)>(resolve("glGenTextures"));
    g_fallback_gl.delete_textures =
        reinterpret_cast<decltype(g_fallback_gl.delete_textures)>(resolve("glDeleteTextures"));
    g_fallback_gl.bind_texture =
        reinterpret_cast<decltype(g_fallback_gl.bind_texture)>(resolve("glBindTexture"));
    g_fallback_gl.tex_image_2d =
        reinterpret_cast<decltype(g_fallback_gl.tex_image_2d)>(resolve("glTexImage2D"));
    g_fallback_gl.tex_sub_image_2d =
        reinterpret_cast<decltype(g_fallback_gl.tex_sub_image_2d)>(resolve("glTexSubImage2D"));
    g_fallback_gl.tex_parameteri =
        reinterpret_cast<decltype(g_fallback_gl.tex_parameteri)>(resolve("glTexParameteri"));
    g_fallback_gl.gen_framebuffers =
        reinterpret_cast<PFNGLGENFRAMEBUFFERSPROC>(resolve("glGenFramebuffers"));
    g_fallback_gl.delete_framebuffers =
        reinterpret_cast<PFNGLDELETEFRAMEBUFFERSPROC>(resolve("glDeleteFramebuffers"));
    g_fallback_gl.bind_framebuffer =
        reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC>(resolve("glBindFramebuffer"));
    g_fallback_gl.framebuffer_texture_2d =
        reinterpret_cast<PFNGLFRAMEBUFFERTEXTURE2DPROC>(resolve("glFramebufferTexture2D"));
    g_fallback_gl.blit_framebuffer =
        reinterpret_cast<PFNGLBLITFRAMEBUFFERPROC>(resolve("glBlitFramebuffer"));
    if (!g_fallback_gl.gen_textures || !g_fallback_gl.bind_texture || !g_fallback_gl.tex_image_2d ||
        !g_fallback_gl.gen_framebuffers || !g_fallback_gl.bind_framebuffer ||
        !g_fallback_gl.framebuffer_texture_2d || !g_fallback_gl.blit_framebuffer) {
        g_fallback_gl.failed = true;
        return false;
    }
    return true;
}

bool g_main_core = false;
bool g_compare_main_core = false; // take turns, so that one run shows the difference
OsSwitchFrameThreads g_frame_threads = OS_SWITCH_FRAME_EQUAL;
OsSwitchFrameThreads g_other_frame_threads = OS_SWITCH_FRAME_EQUAL;

// One line per 10 s of presenting marks load phases without the profiler.
void note_timeline() {
    static double last_t = 0.0;
    static uint64_t last_presents = 0;
    const double t = boot_elapsed();
    if (g_present_count != 1 && t - last_t < 10.0)
        return;
    const double fps = t > last_t ? double(g_present_count - last_presents) / (t - last_t) : 0.0;
    log_line("[timeline] t=%.1fs presents=%" PRIu64 " fps=%.2f main_core=%d frame_threads=%d", t,
             g_present_count, fps, int(g_main_core), int(g_frame_threads));
    if (g_compare_main_core)
        g_main_core = os_switch_reserve_main_core(!g_main_core);
    if (g_other_frame_threads != g_frame_threads) {
        std::swap(g_frame_threads, g_other_frame_threads);
        os_switch_place_frame_threads(g_frame_threads);
    }
    if (g_sample_timeline_clocks && last_presents)
        switch_system_profile_status();
    last_t = t;
    last_presents = g_present_count;
}

} // namespace

extern "C" {

#if defined(RECOMP_D3D9_DEKO3D)
bool switch_deko_cursor_position(int *x, int *y) {
    if (!g_native_pad_connected.load(std::memory_order_relaxed) &&
        !g_cursor_used.load(std::memory_order_relaxed))
        return false;
    *x = g_cursor_draw_x.load(std::memory_order_relaxed);
    *y = g_cursor_draw_y.load(std::memory_order_relaxed);
    return true;
}
#endif

void switch_hid_guard_log_unavailable(const char *api) {
    const char *expected = nullptr;
    g_hid_guard_api.compare_exchange_strong(expected, api ? api : "unknown API",
                                            std::memory_order_release, std::memory_order_relaxed);
}

void host_display_note_d3d9_present(int, int) {
    ++g_present_count;
    frame_timing_present();
    note_timeline();
    switch_system_first_present();
    if (unsigned frames = frame_metrics_present()) {
        switch_system_profile_status();
        profile_report_now(frames);
    }
}

void host_set_display_mode(int w, int h, int bpp) {
    (void)bpp;
    if (w > 0 && h > 0 && (w != g_guest_w || h != g_guest_h)) {
        g_cursor_x = g_cursor_x * w / std::max(1, g_guest_w);
        g_cursor_y = g_cursor_y * h / std::max(1, g_guest_h);
#if defined(RECOMP_D3D9_DEKO3D)
        g_cursor_draw_x.store(int(std::lround(g_cursor_x)), std::memory_order_relaxed);
        g_cursor_draw_y.store(int(std::lround(g_cursor_y)), std::memory_order_relaxed);
#endif
        g_guest_w = w;
        g_guest_h = h;
        host_input_motion(int32_t(std::lround(g_cursor_x)), int32_t(std::lround(g_cursor_y)), 0, 0);
    }
}

void host_present(const void *pixels, int w, int h, int bpp, const uint32_t *palette, int pitch) {
    if (!pixels || w <= 0 || h <= 0 || !g_gl.initialized())
        return;
    std::string error;
    if (!g_gl.make_current(error))
        return;
    if (ensure_fallback_gl()) {
        g_fallback_gl.rgba.resize(size_t(w) * size_t(h) * 4u);
        if (bpp == 8 && palette)
            host_present_expand_indexed(static_cast<const uint8_t *>(pixels), w, h, pitch, palette,
                                        g_fallback_gl.rgba.data());
        else if (bpp == 16)
            host_present_expand_rgb565(static_cast<const uint8_t *>(pixels), w, h, pitch,
                                       g_fallback_gl.rgba.data());
        else if (bpp == 32)
            host_present_expand_xrgb8888(static_cast<const uint8_t *>(pixels), w, h, pitch,
                                         g_fallback_gl.rgba.data());
        if (!g_fallback_gl.tex) {
            g_fallback_gl.gen_textures(1, &g_fallback_gl.tex);
            g_fallback_gl.gen_framebuffers(1, &g_fallback_gl.fbo);
        }
        g_fallback_gl.bind_texture(GL_TEXTURE_2D, g_fallback_gl.tex);
        if (g_fallback_gl.tex_w != w || g_fallback_gl.tex_h != h) {
            g_fallback_gl.tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            g_fallback_gl.tex_parameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            g_fallback_gl.tex_image_2d(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                                       GL_UNSIGNED_BYTE, g_fallback_gl.rgba.data());
            g_fallback_gl.tex_w = w;
            g_fallback_gl.tex_h = h;
        } else {
            g_fallback_gl.tex_sub_image_2d(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                                           g_fallback_gl.rgba.data());
        }
        int dw = kDefaultWidth, dh = kDefaultHeight;
        g_gl.drawable_size(dw, dh, error);
        g_fallback_gl.bind_framebuffer(GL_READ_FRAMEBUFFER, g_fallback_gl.fbo);
        g_fallback_gl.framebuffer_texture_2d(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                             GL_TEXTURE_2D, g_fallback_gl.tex, 0);
        g_fallback_gl.bind_framebuffer(GL_DRAW_FRAMEBUFFER, 0);
        g_fallback_gl.blit_framebuffer(0, 0, w, h, 0, dh, dw, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        g_fallback_gl.bind_framebuffer(GL_READ_FRAMEBUFFER, 0);
        g_gl.swap_buffers(error);
    }
    g_gl.release_current(error);
    ++g_present_count;
    frame_timing_present();
    note_timeline();
    switch_system_first_present();
    if (unsigned frames = frame_metrics_present()) {
        switch_system_profile_status();
        profile_report_now(frames);
    }
}

int host_pad_mode(void) {
    return g_controller ? 1 : 0;
}

int host_pad_native_apis(void) {
    return g_controller ? 1 : 0;
}

uint32_t host_pad_state(HostPadState *out) {
    if (!out)
        return 0;
    std::memset(out, 0, sizeof(*out));
    if (!g_controller)
        return 0;
    out->lx = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTX);
    out->ly = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_LEFTY);
    out->rx = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_RIGHTX);
    out->ry = SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_RIGHTY);
    out->l2 = uint8_t(std::clamp(
        SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7, 0, 255));
    out->r2 = uint8_t(std::clamp(
        SDL_GameControllerGetAxis(g_controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7, 0, 255));
    static uint32_t packet = 0;
    return ++packet;
}

} // extern "C"

// Runs before anything starts a thread, main() only waits meanwhile.
static void enlarge_code_pages() {
    const char *on = os_getenv("RECOMP_SWITCH_LARGE_PAGES");
    if (!on || std::strcmp(on, "1"))
        return;
    SwitchCodePages pages;
    const int moved = switch_code_pages_enlarge(&pages);
    log_line("[switch] large pages for the program: moved=%d mib=%zu ms=%u rc=%08x "
             "read_ns=%.1f->%.1f",
             moved, pages.moved_bytes >> 20, pages.micros / 1000, pages.result,
             pages.read_before / 10.0, pages.read_after / 10.0);
    std::fflush(stderr);
}

static int switch_app_main(int argc, char **argv) {
    resolve_switch_paths(argc, argv);
    init_sd_logging();
    apply_switch_defaults();
    enlarge_code_pages();
    apply_profile_settings();
    log_memory_info("startup");

    if (os_switch_configure_paths(g_exe_path.c_str(), g_app_dir.c_str()) != 0) {
        log_line("[switch] FAIL os_switch_configure_paths(%s, %s) errno=%d", g_exe_path.c_str(),
                 g_app_dir.c_str(), errno);
        if (g_log)
            std::fclose(g_log);
        return 1;
    }
    log_line("[switch] paths configured ok");
    switch_system_init(g_app_dir.c_str(), log_line);
    if (const char *parallel = os_getenv("RECOMP_SCHED_PARALLEL");
        parallel && !std::strcmp(parallel, "1")) {
        const char *spare = os_getenv("RECOMP_SPARE_CORE");
        uint32_t allowed = 0;
        const uint32_t used = os_switch_use_cores(spare && !std::strcmp(spare, "1"), &allowed);
        log_line("[switch] cores: allowed=%x used=%x", allowed, used);
        const char *reserve = os_getenv("RECOMP_SWITCH_MAIN_CORE");
        if (reserve && (!std::strcmp(reserve, "1") || !std::strcmp(reserve, "2"))) {
            g_main_core = os_switch_reserve_main_core(true);
            g_compare_main_core = reserve[0] == '2';
            log_line("[switch] main thread on a core of its own: %d (compare=%d)", int(g_main_core),
                     int(g_compare_main_core));
        }
        const char *frame = os_getenv("RECOMP_SWITCH_FRAME_THREADS");
        if (frame && frame[0] >= '1' && frame[0] <= '4' && !frame[1]) {
            // 2 and 4 take turns, so that one run shows the difference.
            g_frame_threads = frame[0] < '3' ? OS_SWITCH_FRAME_FIRST : OS_SWITCH_FRAME_CORES;
            g_other_frame_threads = frame[0] == '2'   ? OS_SWITCH_FRAME_EQUAL
                                    : frame[0] == '4' ? OS_SWITCH_FRAME_FIRST
                                                      : g_frame_threads;
            os_switch_place_frame_threads(g_frame_threads);
            log_line("[switch] threads the frame waits for go first (cores=%d compare=%d)",
                     int(g_frame_threads == OS_SWITCH_FRAME_CORES),
                     int(g_other_frame_threads != g_frame_threads));
        }
    }
    if (setting_enabled("RECOMP_FRAME_TIMING", "frame-timing.flag"))
        frame_timing_enable();
    if (setting_enabled("RECOMP_RENDER_METRICS", "render-metrics.flag")) {
        frame_metrics_enable(120);
#if defined(RECOMP_D3D9_DEKO3D)
        if (!os_getenv("RECOMP_DEKO3D_METRICS"))
            os_setenv("RECOMP_DEKO3D_METRICS", "1");
#endif
        log_line("[switch] render metrics enabled");
    }
    if (const char *on = os_getenv("RECOMP_CPU_SAMPLES"); on && !std::strcmp(on, "1")) {
        const char *v = os_getenv("RECOMP_CPU_SAMPLE_MS");
        const unsigned long period = v ? std::strtoul(v, nullptr, 10) : 0;
        const std::string path = g_app_dir + "/cpu-samples.bin";
        const bool ok = os_switch_sampler_start(
            path.c_str(), period >= 1 && period <= 1000 ? uint32_t(period) : 10);
        g_sample_timeline_clocks = ok && !switch_system_profile_enabled();
        log_line("[switch] CPU stack samples: %s (started=%d)", path.c_str(), int(ok));
    }
    if (switch_system_profile_enabled()) {
        unsigned interval = 120;
        if (const char *v = os_getenv("RECOMP_CPU_PROFILE_FRAMES")) {
            char *end = nullptr;
            unsigned long n = std::strtoul(v, &end, 10);
            if (*v && end && !*end && n >= 1 && n <= 100000)
                interval = unsigned(n);
        }
        frame_metrics_enable(interval);
        set_default_env("RECOMP_PROFILE_PERIOD_MS", "5");
        set_default_env("RECOMP_PROFILE_REPORT_SECONDS", "0");
        set_default_env("RECOMP_PROFILE_INTERVAL", "1");
        set_default_env("RECOMP_PROFILE_TOP", "25");
        profile_enable();
        log_line("[switch] CPU sampling enabled: period=%sms report_seconds=%s top=%s "
                 "frame_interval=%u",
                 os_getenv("RECOMP_PROFILE_PERIOD_MS"), os_getenv("RECOMP_PROFILE_REPORT_SECONDS"),
                 os_getenv("RECOMP_PROFILE_TOP"), interval);
    }

    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetMainReady();
#if defined(RECOMP_D3D9_DEKO3D)
    constexpr Uint32 sdl_flags = SDL_INIT_EVENTS;
#else
    constexpr Uint32 sdl_flags = SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS;
#endif
    if (SDL_Init(sdl_flags) != 0) {
        log_line("[switch] FAIL SDL_Init: %s", SDL_GetError());
        switch_system_shutdown();
        if (g_log)
            std::fclose(g_log);
        return 1;
    }
#if defined(RECOMP_D3D9_DEKO3D)
    struct HidLifetime {
        bool acquired = false;
        ~HidLifetime() {
            if (acquired)
                hidExit();
        }
    } hid_lifetime;
    const Result hid_result = hidInitialize();
    hid_lifetime.acquired = R_SUCCEEDED(hid_result);
    if (hid_lifetime.acquired) {
        padConfigureInput(1, HidNpadStyleSet_NpadStandard);
        padInitializeDefault(&g_native_pad);
    }
    log_line("[switch] HID lifetime acquired=%d shared=%d rc=%08x", int(hid_lifetime.acquired),
             int(hidGetSharedmemAddr() != nullptr), unsigned(hid_result));
#endif
#if !defined(RECOMP_D3D9_DEKO3D)
    open_first_controller();
#endif

    std::string error;
#if defined(RECOMP_D3D9_DEKO3D)
    hidInitializeTouchScreen();
    hidInitializeMouse();
    log_line("[switch] deko3d renderer selected; native window reserved for swapchain");
#else
    d3d9_gl::SdlGlConfig gl_cfg{};
    gl_cfg.title = RECOMP_GAME_NAME;
    gl_cfg.width = switch_system_docked() ? 1920 : 1280;
    gl_cfg.height = switch_system_docked() ? 1080 : 720;
    gl_cfg.major_version = 4;
    gl_cfg.minor_version = 3;
    gl_cfg.depth_bits = 24;
    gl_cfg.stencil_bits = 8;
    gl_cfg.hidden = false;
    gl_cfg.fullscreen = true;
    gl_cfg.double_buffer = true;

    auto gl_ops = d3d9_gl::default_sdl_gl_ops();
    gl_ops.swap_window = switch_swap_window;
    if (!g_gl.initialize(gl_cfg, gl_ops, error)) {
        log_line("[switch] FAIL SdlGlContext::initialize: %s", error.c_str());
        switch_system_shutdown();
        SDL_Quit();
        if (g_log)
            std::fclose(g_log);
        return 1;
    }
    d3d9_gl::set_shared_sdl_gl_context(&g_gl);
    if (g_gl.make_current(error)) {
        int maj = 0, min = 0;
        g_gl.version(maj, min, error);
        const char *uncapped_flag = os_getenv("RECOMP_RENDER_UNCAPPED");
        const bool uncapped = uncapped_flag && uncapped_flag[0] == '1';
        if (!g_gl.set_swap_interval(uncapped ? 0 : 1, error))
            log_line("[switch] OpenGL swap interval request failed: %s", error.c_str());
        if (switch_draw_startup_splash(g_gl.window(), true))
            SDL_GL_SwapWindow(static_cast<SDL_Window *>(g_gl.window()));
        log_line("[switch] SdlGlContext initialized: OpenGL %d.%d (%dx%d)", maj, min, kDefaultWidth,
                 kDefaultHeight);
        g_gl.release_current(error);
    }
#endif

    BootOptions opts{};
    opts.exe = g_exe_path.c_str();
    opts.name = "switch";
    opts.activate = true;
    opts.signal_handlers = false;
    opts.load_mods = true;
    opts.tick = on_tick;
    opts.idle_wait = on_idle_wait;
    opts.report = on_report;
    opts.close_unwind_grace = 3.5;
    opts.close_watchdog_grace = 5.0;
    opts.emergency_cleanup = switch_system_shutdown;

    log_line("[switch] calling boot_load (GUEST_SIZE=0x%08x)", unsigned(GUEST_SIZE));
    if (!boot_load(opts)) {
        log_line("[switch] FAIL boot_load: %s", loader_error());
        switch_system_shutdown();
#if !defined(RECOMP_D3D9_DEKO3D)
        g_gl.shutdown(error);
#endif
        SDL_Quit();
        if (g_log)
            std::fclose(g_log);
        return 1;
    }
    log_memory_info("after-boot_load");
    switch_memory_init();
    host_input_set_notify(dinput_host_input_changed);
    log_line("[switch] DirectInput notifier installed");
    log_line("[switch] calling boot_run");
    boot_run();
    os_switch_sampler_stop();
    switch_system_shutdown();
    host_input_set_notify(nullptr);
    log_line("[switch] boot_run returned, input notifications=%u state reads=%u",
             host_input_notify_count(), host_input_read_count());

    host_audio_shutdown();
#if !defined(RECOMP_D3D9_DEKO3D)
    d3d9_gl::set_shared_sdl_gl_context(nullptr);
    g_gl.shutdown(error);
#endif
    if (g_controller) {
        SDL_GameControllerClose(g_controller);
        g_controller = nullptr;
    }
    SDL_Quit();
    if (g_log && g_log != stderr)
        std::fclose(g_log);
    return 0;
}

// Translated guest calls use the native stack. The loader's main stack can
// be only 1 MiB, which is insufficient for some nested UI operations.
namespace {
struct SwitchAppArgs {
    int argc;
    char **argv;
    int result;
};

void *switch_app_thread(void *arg) {
    auto *args = static_cast<SwitchAppArgs *>(arg);
    args->result = switch_app_main(args->argc, args->argv);
    return nullptr;
}
} // namespace

int main(int argc, char **argv) {
    constexpr size_t app_stack_bytes = 8 * 1024 * 1024;
    SwitchAppArgs args{argc, argv, 1};
    OsThread *thread = os_thread_create(switch_app_thread, &args, app_stack_bytes);
    if (!thread) {
        std::fprintf(stderr, "[switch] cannot create application thread: errno=%d\n", errno);
        return 1;
    }
    os_thread_join(thread);
    return args.result;
}
