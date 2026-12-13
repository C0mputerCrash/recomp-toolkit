#include "../texture_snapshot_cache.h"
#include "../wgl_context.h"

#include <cstdio>
#include <string>

namespace {
enum class Code { Ok };
struct Status {
    Code code = Code::Ok;
};

struct Resource {
    struct Descriptor {
        uint32_t format, resource_type, usage, pool, width, height, depth, levels;
    };
    struct DescResult {
        Status status{};
        Descriptor descriptor;
    };
    struct LevelDesc {
        uint32_t format, width, height, depth, levels;
    };
    struct LevelResult {
        Status status{};
        LevelDesc descriptor;
    };
    struct Snapshot {
        Status status{};
        uint32_t pitch, size;
        uint64_t generation;
    };
    std::array<std::vector<uint8_t>, 2> data = {
        std::vector<uint8_t>{10, 20, 30, 40, 10, 20, 30, 40, 10, 20, 30, 40, 10, 20, 30, 40},
        std::vector<uint8_t>{50, 60, 70, 80},
    };
    uint64_t generation = 0;
    DescResult texture_descriptor() const {
        return {{}, {21, 3, 0, 1, 2, 2, 1, 2}};
    }
    LevelResult texture_level_descriptor(uint32_t, uint32_t level) const {
        return {{}, {21, 2u >> level, 2u >> level, 1, 2}};
    }
    Snapshot cpu_texture_snapshot_level(uint32_t level) const {
        return {{}, 8u >> level, uint32_t(data[level].size()), level ? generation : 0};
    }
    const std::vector<uint8_t> &level_bytes(uint32_t, uint32_t level) const {
        return data.at(level);
    }
};
} // namespace

int main() {
    using namespace d3d9_gl;
    WglContext context;
    std::string error;
    if (!context.initialize(error)) {
        std::fprintf(stderr, "WGL setup failed: %s\n", error.c_str());
        return 77;
    }
    TextureSnapshotApi api{};
#define LOAD(field, name)                                                                          \
    api.field = reinterpret_cast<decltype(api.field)>(context.proc_address("gl" name));            \
    if (!api.field)                                                                                \
        return 1;
    LOAD(textures.gen_textures, "GenTextures")
    LOAD(textures.delete_textures, "DeleteTextures")
    LOAD(textures.upload.bind_texture, "BindTexture")
    LOAD(textures.upload.tex_image_2d, "TexImage2D")
    LOAD(textures.upload.tex_parameter_i, "TexParameteri")
    LOAD(get_error, "GetError")
#undef LOAD
    using ReadTexture = void(__stdcall *)(uint32_t, int32_t, uint32_t, uint32_t, void *);
    using IsTexture = uint8_t(__stdcall *)(uint32_t);
    const auto read = reinterpret_cast<ReadTexture>(context.proc_address("glGetTexImage"));
    const auto is_texture = reinterpret_cast<IsTexture>(context.proc_address("glIsTexture"));
    if (!read || !is_texture)
        return 1;
    TextureSnapshotCache cache(
        api, [](void *p) { return static_cast<WglContext *>(p)->current(); }, &context, false, 2,
        40);
    Resource resource;
    const auto matches = [&](uint32_t object, int level, const std::array<uint8_t, 4> &rgba) {
        api.textures.upload.bind_texture(0x0de1, object);
        std::array<uint8_t, 16> pixels{};
        read(0x0de1, level, 0x1908, 0x1401, pixels.data());
        if (api.get_error())
            return false;
        for (size_t i = 0; i < (level ? 1u : 4u); ++i)
            for (size_t c = 0; c < 4; ++c)
                if (pixels[i * 4 + c] != rgba[c])
                    return false;
        return true;
    };
    auto first = cache.resolve(7, resource);
    bool ok = first.status == TextureSnapshotStatus::ok && first.object &&
              matches(first.object, 0, {30, 20, 10, 40}) &&
              matches(first.object, 1, {70, 60, 50, 80});
    auto hit = cache.resolve(7, resource);
    ok = ok && hit.cache_hit && hit.object == first.object;
    resource.data[1] = {90, 100, 110, 120};
    ++resource.generation;
    auto second = cache.resolve(7, resource);
    ok = ok && second.status == TextureSnapshotStatus::ok && !second.cache_hit &&
         second.object != first.object && !is_texture(first.object) &&
         matches(second.object, 0, {30, 20, 10, 40}) &&
         matches(second.object, 1, {110, 100, 90, 120});
    const auto stopped = cache.shutdown();
    ok = ok && stopped.status == TextureSnapshotStatus::ok && !is_texture(second.object) &&
         api.get_error() == 0;
    if (!ok) {
        std::fprintf(stderr, "WGL live texture snapshot replacement/readback failed\n");
        return 2;
    }
    std::puts("PASS WGL live texture snapshot cache, mip readback, replacement and release");
    return 0;
}
