#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>

#include "../os.h"
#include "page_markers.h"

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
using switch_host_probe::PageOp;
using switch_host_probe::pages;
constexpr size_t mib = 1024 * 1024;
constexpr size_t arena_bytes = 1280 * mib, witness_bytes = 512 * mib;
constexpr uint32_t arena_seed = 0xa6100000, witness_seed = 0xb7100000;
constexpr size_t worker_offset = 0x11000004; // interior of a guest heap page
constexpr uint32_t worker_marker = 0x1234abcd;
constexpr int tex_size = 2048, tex_count = 4;
FILE *report;
unsigned failures;

#define LOG(...)                                                                                   \
    do {                                                                                           \
        std::fprintf(report, __VA_ARGS__);                                                         \
        std::fflush(report);                                                                       \
    } while (0)

bool check(const char *label, bool ok) {
    LOG("%s %s\n", ok ? "PASS" : "FAIL", label);
    failures += !ok;
    return ok;
}

void memory_info(const char *stage) {
    u64 total = 0, used = 0;
    Result a = svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    Result b = svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    LOG("memory %s total=%" PRIu64 " used=%" PRIu64 " rc=%08x/%08x\n", stage, uint64_t(total),
        uint64_t(used), unsigned(a), unsigned(b));
}

struct Worker {
    uint8_t *arena;
    OsThreadId id = 0;
    bool file_ok = false, cleaned = false;
    int error = 0;
};

void *worker_main(void *arg) {
    auto &w = *static_cast<Worker *>(arg);
    w.id = os_thread_self();
    memcpy(w.arena + worker_offset, &worker_marker, sizeof worker_marker);
    char dir[160], file[192];
    std::snprintf(dir, sizeof dir, "sdmc:/switch/recomp-probe/host-%" PRIx64 "-%" PRIx64,
                  uint64_t(os_process_id()), os_monotonic_ns());
    std::snprintf(file, sizeof file, "%s/fixture.bin", dir);
    if (os_mkdir(dir)) {
        w.error = errno;
        return nullptr;
    }
    const int fd = os_fd_open(file, OS_O_RDWR | OS_O_CREAT | OS_O_EXCL);
    if (fd >= 0) {
        uint8_t data[4096], readback[4096];
        for (size_t i = 0; i < sizeof data; ++i)
            data[i] = uint8_t((i * 13 + 19) & 255);
        OsStat st{};
        w.file_ok = os_fd_write(fd, data, sizeof data) == sizeof data && os_fd_fsync(fd) == 0 &&
                    os_fd_stat(fd, &st) == 0 && st.is_regular && st.size == sizeof data &&
                    os_fd_seek(fd, 0, OS_SEEK_SET) == 0 &&
                    os_fd_read(fd, readback, sizeof readback) == sizeof readback &&
                    !memcmp(data, readback, sizeof data);
        if (!w.file_ok)
            w.error = errno;
        if (os_fd_close(fd)) {
            w.file_ok = false;
            w.error = errno;
        }
        w.cleaned = os_unlink(file) == 0;
    } else {
        w.error = errno;
    }
    const bool removed = os_rmdir(dir) == 0;
    w.cleaned &= removed;
    return nullptr;
}

#define GL_API(X)                                                                                  \
    X(decltype(&glGetString), GetString)                                                           \
    X(decltype(&glGetIntegerv), GetIntegerv)                                                       \
    X(decltype(&glGetError), GetError)                                                             \
    X(decltype(&glGenTextures), GenTextures)                                                       \
    X(decltype(&glDeleteTextures), DeleteTextures)                                                 \
    X(decltype(&glBindTexture), BindTexture)                                                       \
    X(decltype(&glTexImage2D), TexImage2D)                                                         \
    X(decltype(&glTexParameteri), TexParameteri)                                                   \
    X(decltype(&glViewport), Viewport)                                                             \
    X(decltype(&glClearColor), ClearColor)                                                         \
    X(decltype(&glClear), Clear)                                                                   \
    X(decltype(&glReadPixels), ReadPixels)                                                         \
    X(decltype(&glFinish), Finish)                                                                 \
    X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers)                                                   \
    X(PFNGLDELETEFRAMEBUFFERSPROC, DeleteFramebuffers)                                             \
    X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer)                                                   \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D)                                         \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus)                                     \
    X(PFNGLBLITFRAMEBUFFERPROC, BlitFramebuffer)

#define DECLARE(type, name) type name = nullptr;
struct Gl {
    GL_API(DECLARE)
    bool load() {
#define LOAD(type, name)                                                                           \
    name = reinterpret_cast<type>(SDL_GL_GetProcAddress("gl" #name));                              \
    if (!name) {                                                                                   \
        LOG("FAIL missing gl%s\n", #name);                                                         \
        return false;                                                                              \
    }
        GL_API(LOAD)
#undef LOAD
        return true;
    }
};
#undef DECLARE

bool attach(Gl &gl, GLuint texture) {
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    const GLenum status = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    const GLenum error = gl.GetError();
    if (status != GL_FRAMEBUFFER_COMPLETE || error != GL_NO_ERROR)
        LOG("framebuffer status=%x error=%x\n", unsigned(status), unsigned(error));
    return status == GL_FRAMEBUFFER_COMPLETE && error == GL_NO_ERROR;
}

bool exercise_gpu(SDL_Window *window, uint8_t *arena, void *witness) {
    Gl gl;
    if (!check("GL entrypoints loaded", gl.load()))
        return false;
    const auto *renderer = gl.GetString(GL_RENDERER);
    LOG("renderer=%s\n", renderer ? reinterpret_cast<const char *>(renderer) : "unknown");
    GLint max_texture = 0;
    gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture);
    if (!check("2048 texture supported", max_texture >= tex_size))
        return false;

    const uint8_t colors[tex_count][4] = {
        {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}};
    GLuint textures[tex_count]{}, fbo = 0;
    gl.GenTextures(tex_count, textures);
    gl.GenFramebuffers(1, &fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.Viewport(0, 0, tex_size, tex_size);
    bool ok = check("framebuffer created", fbo != 0 && gl.GetError() == GL_NO_ERROR);
    LOG("texture_payload_bytes=%zu (nominal RGBA8 storage, not measured GPU allocation)\n",
        size_t(tex_count) * tex_size * tex_size * 4);
    for (int i = 0; ok && i < tex_count; ++i) {
        gl.BindTexture(GL_TEXTURE_2D, textures[i]);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex_size, tex_size, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                      nullptr);
        GLenum error = gl.GetError();
        LOG("texture_create index=%d name=%u error=%x\n", i, unsigned(textures[i]),
            unsigned(error));
        ok = check("texture allocation and attachment",
                   textures[i] && error == GL_NO_ERROR && attach(gl, textures[i]));
        if (ok) {
            gl.ClearColor(colors[i][0] / 255.f, colors[i][1] / 255.f, colors[i][2] / 255.f,
                          colors[i][3] / 255.f);
            gl.Clear(GL_COLOR_BUFFER_BIT);
            ok = check("texture clear", gl.GetError() == GL_NO_ERROR);
        }
    }
    gl.Finish();
    ok &= check("GL completion", gl.GetError() == GL_NO_ERROR);
    if (ok) {
        memory_info("all-textures-live");
        Worker worker{arena};
        OsThread *thread = os_thread_create(worker_main, &worker, 0);
        const OsThreadId expected_id = thread ? os_thread_id_of(thread) : 0;
        ok &= check("OS worker created while textures live", thread != nullptr);

        // All textures remain allocated while a real OS worker uses the SD
        // and guest arena. Read back each after all clears to detect aliasing.
        for (int i = 0; i < tex_count; ++i) {
            bool pixel_ok = attach(gl, textures[i]);
            uint8_t pixel[4]{};
            if (pixel_ok) {
                gl.ReadPixels(tex_size / 2, tex_size / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
                pixel_ok = gl.GetError() == GL_NO_ERROR && !memcmp(pixel, colors[i], 4);
            }
            LOG("texture_readback index=%d rgba=%u,%u,%u,%u\n", i, unsigned(pixel[0]),
                unsigned(pixel[1]), unsigned(pixel[2]), unsigned(pixel[3]));
            ok &= check("independent texture readback", pixel_ok);
        }
        if (thread) {
            os_thread_join(thread);
            LOG("worker errno=%d\n", worker.error);
            ok &=
                check("worker identity and SD IO",
                      worker.id == expected_id && worker.id != os_thread_self() && worker.file_ok);
            ok &= check("worker fixture cleanup", worker.cleaned);
            uint32_t marker = 0;
            memcpy(&marker, arena + worker_offset, sizeof marker);
            ok &= check("worker guest memory visibility", marker == worker_marker);
        }
        ok &= check("arena markers with textures live",
                    pages(arena, arena_bytes, arena_seed, PageOp::verify));
        ok &= check("witness markers with textures live",
                    pages(witness, witness_bytes, witness_seed, PageOp::verify));

        if (ok) {
            int w = 0, h = 0;
            SDL_GL_GetDrawableSize(window, &w, &h);
            gl.BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            if (w > 0 && h > 0) {
                gl.BlitFramebuffer(0, 0, tex_size, tex_size, 0, 0, w, h, GL_COLOR_BUFFER_BIT,
                                   GL_NEAREST);
                ok &= check("blit", gl.GetError() == GL_NO_ERROR);
                if (ok) {
                    SDL_GL_SwapWindow(window);
                    LOG("swap submitted (visual confirmation separate)\n");
                    bool quit = false;
                    for (unsigned frame = 0; frame < 120 && !quit && appletMainLoop(); ++frame) {
                        SDL_Event event;
                        while (SDL_PollEvent(&event))
                            quit |= event.type == SDL_QUIT;
                        SDL_Delay(16);
                    }
                }
            } else {
                ok &= check("drawable size", false);
            }
        }
    }
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.DeleteFramebuffers(1, &fbo);
    gl.DeleteTextures(tex_count, textures);
    gl.Finish();
    ok &= check("GL resource release", gl.GetError() == GL_NO_ERROR);
    return ok;
}
} // namespace

int main() {
    os_mkdir("sdmc:/switch/recomp-probe");
    report = std::fopen("sdmc:/switch/recomp-probe/host-combined-latest.txt", "w");
    if (!report)
        return 1;
    const AppletType mode = appletGetAppletType();
    LOG("recomp Switch combined host probe v1 applet_type=%d hos_version=%08x\n", int(mode),
        unsigned(hosversionGet()));
    if (mode != AppletType_Application && mode != AppletType_SystemApplication) {
        LOG("result=SKIP application mode required\n");
        std::fclose(report);
        return 2;
    }
    memory_info("start");
    LOG("arena_bytes=%zu witness_bytes=%zu\n", arena_bytes, witness_bytes);
    bool ok = check("page marker selftest", switch_host_probe::page_selftest());
    uint8_t *arena = nullptr;
    void *witness = nullptr;
    if (ok) {
        arena = static_cast<uint8_t *>(os_vm_reserve(arena_bytes));
        ok &= check("OS arena allocation", arena != nullptr);
        if (arena) {
            ok &= check("arena alignment", (uintptr_t(arena) & 4095) == 0);
            ok &= check("arena zero samples", pages(arena, arena_bytes, arena_seed, PageOp::zero));
            ok &= check("arena stamp", pages(arena, arena_bytes, arena_seed, PageOp::stamp));
        }
    }
    if (ok) {
        witness = std::malloc(witness_bytes);
        ok &= check("512MiB host witness allocation after arena", witness != nullptr);
        if (witness)
            ok &=
                check("witness stamp", pages(witness, witness_bytes, witness_seed, PageOp::stamp));
    }
    SDL_Window *window = nullptr;
    SDL_GLContext context = nullptr;
    bool sdl_attempted = false;
    if (ok) {
        memory_info("arena-and-witness-live");
        SDL_SetMainReady();
        sdl_attempted = true;
        ok &= check("SDL init", SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) == 0);
        if (ok) {
            ok &= check("SDL context attributes",
                        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3) == 0 &&
                            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3) == 0 &&
                            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,
                                                SDL_GL_CONTEXT_PROFILE_CORE) == 0 &&
                            SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1) == 0);
        }
        if (ok) {
            window = SDL_CreateWindow("Recomp combined host probe", SDL_WINDOWPOS_CENTERED,
                                      SDL_WINDOWPOS_CENTERED, 1280, 720,
                                      SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN);
            ok &= check("SDL window", window != nullptr);
        }
        if (ok) {
            context = SDL_GL_CreateContext(window);
            ok &= check("SDL context current", context && SDL_GL_MakeCurrent(window, context) == 0);
        }
        if (ok) {
            memory_info("context-live");
            ok &= exercise_gpu(window, arena, witness);
        } else {
            LOG("SDL error: %s\n", SDL_GetError());
        }
    }
    if (context)
        SDL_GL_DeleteContext(context);
    if (window)
        SDL_DestroyWindow(window);
    if (sdl_attempted)
        SDL_Quit();
    if (arena)
        ok &= check("arena markers after SDL quit",
                    pages(arena, arena_bytes, arena_seed, PageOp::verify));
    if (witness)
        ok &= check("witness markers after SDL quit",
                    pages(witness, witness_bytes, witness_seed, PageOp::verify));
    std::free(witness);
    os_vm_release(arena, arena_bytes);
    memory_info("released");
    LOG("result=%s failures=%u\n", ok ? "PASS" : "FAIL", failures);
    std::fclose(report);
    return ok ? 0 : 1;
}
