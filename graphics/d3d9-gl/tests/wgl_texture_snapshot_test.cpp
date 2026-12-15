#include "../texture_snapshot_cache.h"
#include "../wgl_context.h"

#include <cassert>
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
    Snapshot cpu_texture_snapshot_face_level(uint32_t face, uint32_t level) const {
        assert(face == 0);
        return cpu_texture_snapshot_level(level);
    }
    const std::vector<uint8_t> &level_bytes(uint32_t, uint32_t level) const {
        return data.at(level);
    }
};

struct CubeA8Resource {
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
    std::array<std::vector<uint8_t>, 6> faces;

    CubeA8Resource() {
        for (uint32_t face = 0; face < 6; ++face)
            faces[face] = {uint8_t(face * 17 + 3), uint8_t(face * 17 + 7), uint8_t(face * 17 + 11),
                           uint8_t(face * 17 + 19)};
    }
    DescResult texture_descriptor() const {
        return {{}, {28, 5, 0, 1, 2, 2, 1, 1}};
    }
    LevelResult texture_level_descriptor(uint32_t face, uint32_t level) const {
        assert(face < 6 && level == 0);
        return {{}, {28, 2, 2, 1, 1}};
    }
    Snapshot cpu_texture_snapshot_face_level(uint32_t face, uint32_t level) const {
        assert(level == 0);
        return {{}, 2, uint32_t(faces.at(face).size()), 0};
    }
    const std::vector<uint8_t> &level_bytes(uint32_t face, uint32_t level) const {
        return faces.at(face);
    }
};

struct VolumeResource {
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
    std::array<std::vector<uint8_t>, 2> data = {std::vector<uint8_t>(32),
                                                std::vector<uint8_t>{90, 91, 92, 93}};

    VolumeResource() {
        for (size_t i = 0; i < 8; ++i) {
            data[0][i * 4 + 0] = uint8_t(10 + i);
            data[0][i * 4 + 1] = uint8_t(20 + i);
            data[0][i * 4 + 2] = uint8_t(30 + i);
            data[0][i * 4 + 3] = uint8_t(40 + i);
        }
    }
    DescResult texture_descriptor() const {
        return {{}, {21, 4, 0, 1, 2, 2, 2, 2}};
    }
    LevelResult texture_level_descriptor(uint32_t face, uint32_t level) const {
        assert(face == 0 && level < 2);
        const uint32_t extent = 2u >> level;
        return {{}, {21, extent, extent, extent, 2}};
    }
    Snapshot cpu_texture_snapshot_face_level(uint32_t face, uint32_t level) const {
        assert(face == 0 && level < 2);
        return {{}, 4u * (2u >> level), uint32_t(data[level].size()), 0};
    }
    const std::vector<uint8_t> &level_bytes(uint32_t face, uint32_t level) const {
        assert(face == 0);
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
    LOAD(textures.upload.tex_image_3d, "TexImage3D")
    LOAD(textures.upload.tex_parameter_i, "TexParameteri")
    LOAD(textures.upload.pixel_store_i, "PixelStorei")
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
        120);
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
    CubeA8Resource cube_resource;
    const auto cube = cache.resolve(8, cube_resource);
    if (cube.status != TextureSnapshotStatus::ok)
        std::fprintf(stderr, "WGL cube A8 snapshot status=%u gl=%u level=%u\n",
                     unsigned(cube.status), cube.gl_error, cube.level);
    ok = ok && cube.status == TextureSnapshotStatus::ok && cube.object;
    if (cube.status == TextureSnapshotStatus::ok) {
        for (uint32_t face = 0; face < 6; ++face) {
            api.textures.upload.bind_texture(0x8513, cube.object);
            std::array<uint8_t, 16> pixels{};
            read(0x8515 + face, 0, 0x1908, 0x1401, pixels.data());
            const auto &source = cube_resource.faces[face];
            for (size_t pixel = 0; pixel < 4; ++pixel)
                ok = ok && pixels[pixel * 4] == 0 && pixels[pixel * 4 + 1] == 0 &&
                     pixels[pixel * 4 + 2] == 0 && pixels[pixel * 4 + 3] == source[pixel];
        }
    }
    const auto stopped = cache.shutdown();
    ok = ok && stopped.status == TextureSnapshotStatus::ok && !is_texture(second.object) &&
         !is_texture(cube.object) && api.get_error() == 0;
    TextureSnapshotCache volume_cache(
        api, [](void *p) { return static_cast<WglContext *>(p)->current(); }, &context, false, 1,
        128);
    VolumeResource volume;
    const auto volume_result = volume_cache.resolve(9, volume);
    ok = ok && volume_result.status == TextureSnapshotStatus::ok && volume_result.object;
    if (volume_result.status == TextureSnapshotStatus::ok) {
        api.textures.upload.bind_texture(0x806f, volume_result.object);
        std::array<uint8_t, 32> pixels{};
        read(0x806f, 0, 0x1908, 0x1401, pixels.data());
        ok = ok && api.get_error() == 0;
        for (size_t i = 0; i < 8; ++i)
            ok = ok && pixels[i * 4 + 0] == uint8_t(30 + i) &&
                 pixels[i * 4 + 1] == uint8_t(20 + i) && pixels[i * 4 + 2] == uint8_t(10 + i) &&
                 pixels[i * 4 + 3] == uint8_t(40 + i);
        std::array<uint8_t, 4> mip{};
        read(0x806f, 1, 0x1908, 0x1401, mip.data());
        ok = ok && api.get_error() == 0 && mip == std::array<uint8_t, 4>{92, 91, 90, 93};
    }
    const auto volume_stopped = volume_cache.shutdown();
    ok = ok && volume_stopped.status == TextureSnapshotStatus::ok &&
         !is_texture(volume_result.object) && api.get_error() == 0;
    if (!ok) {
        std::fprintf(stderr, "WGL live texture snapshot replacement/readback failed\n");
        return 2;
    }
    std::puts("PASS WGL live texture snapshot cache, volume/mip readback, replacement and release");
    return 0;
}
