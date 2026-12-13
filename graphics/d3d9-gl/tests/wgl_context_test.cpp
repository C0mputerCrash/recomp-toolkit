#include "../wgl_context.h"

#include <cstdio>
#include <string>

int main() {
    d3d9_gl::WglContext context;
    std::string error;
    if (!context.initialize(error)) {
        std::fprintf(stderr, "WGL context setup failed: %s\n", error.c_str());
        return 1;
    }
    int major = 0, minor = 0;
    if (!context.current() || !context.version(major, minor, error) || major < 4 ||
        (major == 4 && minor < 3) || !context.proc_address("glCreateShader")) {
        std::fprintf(stderr, "WGL context contract failed: %s (version %d.%d)\n", error.c_str(),
                     major, minor);
        return 2;
    }
    if (!context.release_current(error) || context.current() || !context.make_current(error) ||
        !context.current()) {
        std::fprintf(stderr, "WGL current-thread transfer failed: %s\n", error.c_str());
        return 3;
    }
    std::printf("PASS WGL OpenGL %d.%d core context\n", major, minor);
    return 0;
}
