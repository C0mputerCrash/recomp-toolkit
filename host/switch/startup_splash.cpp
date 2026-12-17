#include "startup_splash.h"

#include "../../runtime/font6x8.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <cstdlib>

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
    decltype(&glPixelStorei) pixel_store = gl_function<decltype(pixel_store)>("glPixelStorei");

    bool ready() const {
        return get_int && get_float && get_bool && enabled && enable && disable && color_mask &&
               clear_color && clear && scissor && read && pixel_store;
    }
};

} // namespace

bool switch_draw_startup_splash(void *window, bool initial) {
    static SplashGl gl;
    static bool finished = false;
    static uint32_t last_report = 0;
    static bool started = false;
    static uint32_t last_probe = 0;
    static uint8_t splash_background[4] = {};
    static bool have_background = false;
    static std::vector<uint8_t> pixels;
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
        // A loading image can lie entirely between the old nine sample
        // points. Read the default backbuffer at most once per second and
        // examine a grid across it. Ignore the splash's own central artwork
        // and background, which may survive a buffer swap.
        if (have_background && (last_probe == 0 || now - last_probe >= 1000) && w <= 4096 &&
            h <= 2160) {
            last_probe = now;
            const size_t bytes = size_t(w) * size_t(h) * 4;
            try {
                pixels.resize(bytes);
            } catch (...) {
                pixels.clear();
            }
            if (pixels.size() == bytes) {
                GLint alignment = 4, row_length = 0;
                gl.get_int(GL_PACK_ALIGNMENT, &alignment);
                gl.get_int(GL_PACK_ROW_LENGTH, &row_length);
                // Do not consume an existing GL error from the game.
                gl.pixel_store(GL_PACK_ALIGNMENT, 1);
                gl.pixel_store(GL_PACK_ROW_LENGTH, 0);
                gl.read(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
                gl.pixel_store(GL_PACK_ALIGNMENT, alignment);
                gl.pixel_store(GL_PACK_ROW_LENGTH, row_length);
                bool visible = false;
                for (int y = h / 64; y < h && !visible; y += std::max(1, h / 48)) {
                    for (int x = w / 64; x < w; x += std::max(1, w / 64)) {
                        if (std::abs(x - w / 2) < w / 6 && std::abs(y - h / 2) < h / 8)
                            continue;
                        const size_t at = (size_t(y) * w + x) * 4;
                        const int r = pixels[at], g = pixels[at + 1], b = pixels[at + 2];
                        const int difference = std::max({std::abs(r - splash_background[0]),
                                                         std::abs(g - splash_background[1]),
                                                         std::abs(b - splash_background[2])});
                        if (std::max({r, g, b}) > 8 && difference > 4) {
                            visible = true;
                            break;
                        }
                    }
                }
                if (visible) {
                    finished = true;
                    std::vector<uint8_t>().swap(pixels);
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
    if (initial) {
        gl.read(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, splash_background);
        have_background = true;
    }
    return true;
}
