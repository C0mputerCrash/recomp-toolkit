#include "startup_splash.h"

#include "../../runtime/font6x8.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace {

template <typename T> T gl_function(const char *name) {
    return reinterpret_cast<T>(SDL_GL_GetProcAddress(name));
}

struct SplashGl {
    decltype(&glGetIntegerv) get_int = gl_function<decltype(get_int)>("glGetIntegerv");
    decltype(&glGetFloatv) get_float = gl_function<decltype(get_float)>("glGetFloatv");
    decltype(&glGetBooleanv) get_bool = gl_function<decltype(get_bool)>("glGetBooleanv");
    decltype(&glIsEnabled) enabled = gl_function<decltype(enabled)>("glIsEnabled");
    decltype(&glEnable) enable = gl_function<decltype(enable)>("glEnable");
    decltype(&glDisable) disable = gl_function<decltype(disable)>("glDisable");
    decltype(&glColorMask) color_mask = gl_function<decltype(color_mask)>("glColorMask");
    decltype(&glClearColor) clear_color = gl_function<decltype(clear_color)>("glClearColor");
    decltype(&glClear) clear = gl_function<decltype(clear)>("glClear");
    decltype(&glScissor) scissor = gl_function<decltype(scissor)>("glScissor");
    decltype(&glReadPixels) read = gl_function<decltype(read)>("glReadPixels");

    bool ready() const {
        return get_int && get_float && get_bool && enabled && enable && disable && color_mask &&
               clear_color && clear && scissor && read;
    }
};

} // namespace

bool switch_draw_startup_splash(void *window, bool initial) {
    static SplashGl gl;
    static bool finished = false;
    static uint32_t last_report = 0;
    static bool started = false;
    if (!window || !gl.ready() || finished)
        return false;
    int w = 0, h = 0;
    SDL_GL_GetDrawableSize(static_cast<SDL_Window *>(window), &w, &h);
    if (w <= 0 || h <= 0)
        return false;
    GLint draw_fbo = 0, read_fbo = 0, pack_buffer = 0;
    gl.get_int(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    gl.get_int(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    gl.get_int(GL_PIXEL_PACK_BUFFER_BINDING, &pack_buffer);
    GLint pack_skip_rows = 0, pack_skip_pixels = 0;
    gl.get_int(GL_PACK_SKIP_ROWS, &pack_skip_rows);
    gl.get_int(GL_PACK_SKIP_PIXELS, &pack_skip_pixels);
    // An offscreen framebuffer can be bound temporarily during startup.
    // Leave it untouched and retry on the next default-framebuffer present.
    if (draw_fbo || read_fbo || pack_buffer || pack_skip_rows || pack_skip_pixels)
        return false;
    if (!initial) {
        const uint32_t now = SDL_GetTicks();
        if (!started) {
            last_report = now;
            started = true;
            std::fprintf(stderr, "[switch] startup splash waiting for visible game frame\n");
        }
        if (now - last_report >= 60000) {
            last_report = now;
            std::fprintf(stderr, "[switch] startup splash still waiting for visible game frame\n");
        }
        for (int iy = 1; iy <= 3; ++iy) {
            for (int ix = 1; ix <= 3; ++ix) {
                uint8_t pixel[4] = {};
                gl.read(w * ix / 4, h * iy / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
                if (std::max({pixel[0], pixel[1], pixel[2]}) > 8) {
                    finished = true;
                    std::fprintf(stderr, "[switch] startup splash released to game\n");
                    return false;
                }
            }
        }
    }

    GLfloat old_color[4];
    GLint old_scissor[4];
    GLboolean old_mask[4];
    gl.get_float(GL_COLOR_CLEAR_VALUE, old_color);
    gl.get_int(GL_SCISSOR_BOX, old_scissor);
    gl.get_bool(GL_COLOR_WRITEMASK, old_mask);
    const bool scissor_enabled = gl.enabled(GL_SCISSOR_TEST) != 0;
    gl.color_mask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl.disable(GL_SCISSOR_TEST);
    gl.clear_color(0.035f, 0.065f, 0.105f, 1.f);
    gl.clear(GL_COLOR_BUFFER_BIT);
    gl.enable(GL_SCISSOR_TEST);
    auto rect = [&](int x, int y, int width, int height, float r, float g, float b) {
        if (width <= 0 || height <= 0)
            return;
        gl.scissor(x, h - y - height, width, height);
        gl.clear_color(r, g, b, 1.f);
        gl.clear(GL_COLOR_BUFFER_BIT);
    };
    const int unit = std::max(1, std::min(w / 180, h / 100));
    const int cx = w / 2, cy = h / 2;
    rect(cx - 28 * unit, cy - 15 * unit, 56 * unit, unit, 0.16f, 0.55f, 0.68f);
    const char text[] = "Loading...";
    const int text_width = int(sizeof(text) - 1) * 6 * unit;
    for (int i = 0; text[i]; ++i) {
        const auto *rows = recomp_font::g_font6x8[unsigned(text[i]) - 32];
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 6; ++x) {
                if (rows[y] & (0x20 >> x))
                    rect(cx - text_width / 2 + (i * 6 + x) * unit, cy - 5 * unit + y * unit, unit,
                         unit, 0.86f, 0.92f, 0.95f);
            }
        }
    }
    rect(cx - 28 * unit, cy + 10 * unit, 56 * unit, unit, 0.16f, 0.55f, 0.68f);
    const int phase = int((SDL_GetTicks() / 120) % 8);
    rect(cx - 28 * unit + phase * 7 * unit, cy + 10 * unit, 7 * unit, unit, 0.65f, 0.88f, 0.95f);
    gl.scissor(old_scissor[0], old_scissor[1], old_scissor[2], old_scissor[3]);
    if (!scissor_enabled)
        gl.disable(GL_SCISSOR_TEST);
    gl.clear_color(old_color[0], old_color[1], old_color[2], old_color[3]);
    gl.color_mask(old_mask[0], old_mask[1], old_mask[2], old_mask[3]);
    return true;
}
