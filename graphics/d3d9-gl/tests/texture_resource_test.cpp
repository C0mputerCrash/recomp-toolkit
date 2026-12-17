#include "../texture_resource.h"
#include "../texture_store.h"
#include "../texture_snapshot_cache.h"
#include "../native_device.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace {

struct Upload {
    uint32_t format = 0, external_format = 0, type = 0;
    int32_t level = 0, width = 0, height = 0, depth = 1;
    bool compressed = false;
    std::vector<uint8_t> bytes;
};

struct FakeGl {
    uint32_t bound_texture = 0;
    uint32_t next_texture = 100;
    uint32_t error = 0;
    uint32_t unpack_alignment = 4;
    int fail_level = -1;
    std::vector<Upload> uploads;
    std::vector<std::array<uint32_t, 3>> parameters;
    std::vector<uint32_t> deleted;
    std::vector<uint32_t> unpack_history;
} fake;

void gen_textures(int32_t count, uint32_t *textures) {
    for (int32_t i = 0; i < count; ++i)
        textures[i] = ++fake.next_texture;
}

void delete_textures(int32_t count, const uint32_t *textures) {
    fake.deleted.insert(fake.deleted.end(), textures, textures + count);
}

void bind_texture(uint32_t, uint32_t texture) {
    fake.bound_texture = texture;
}

void tex_image_2d(uint32_t, int32_t level, int32_t format, int32_t width, int32_t height, int32_t,
                  uint32_t external_format, uint32_t type, const void *pixels) {
    Upload upload;
    upload.format = static_cast<uint32_t>(format);
    upload.external_format = external_format;
    upload.type = type;
    upload.level = level;
    upload.width = width;
    upload.height = height;
    const size_t channels = external_format == 0x1903 ? 1 : external_format == 0x8227 ? 2 : 4;
    const size_t unit = type == 0x8363   ? 2
                        : type == 0x140b ? 2 * channels
                        : type == 0x1406 ? 4 * channels
                                         : 4;
    const size_t size = static_cast<size_t>(width) * static_cast<size_t>(height) * unit;
    const auto *bytes = static_cast<const uint8_t *>(pixels);
    upload.bytes.assign(bytes, bytes + size);
    fake.uploads.push_back(std::move(upload));
    if (level == fake.fail_level)
        fake.error = 0x0502;
}

void tex_image_3d(uint32_t, int32_t level, int32_t format, int32_t width, int32_t height,
                  int32_t depth, int32_t, uint32_t external_format, uint32_t type,
                  const void *pixels) {
    Upload upload;
    upload.format = static_cast<uint32_t>(format);
    upload.external_format = external_format;
    upload.type = type;
    upload.level = level;
    upload.width = width;
    upload.height = height;
    upload.depth = depth;
    const size_t channels = external_format == 0x1903 ? 1 : external_format == 0x8227 ? 2 : 4;
    const size_t unit = type == 0x8363   ? 2
                        : type == 0x140b ? 2 * channels
                        : type == 0x1406 ? 4 * channels
                                         : 4;
    const size_t size = static_cast<size_t>(width) * static_cast<size_t>(height) *
                        static_cast<size_t>(depth) * unit;
    const auto *bytes = static_cast<const uint8_t *>(pixels);
    upload.bytes.assign(bytes, bytes + size);
    fake.uploads.push_back(std::move(upload));
    if (level == fake.fail_level)
        fake.error = 0x0502;
}

void compressed_tex_image_2d(uint32_t, int32_t level, uint32_t format, int32_t width,
                             int32_t height, int32_t, int32_t size, const void *pixels) {
    Upload upload;
    upload.format = format;
    upload.level = level;
    upload.width = width;
    upload.height = height;
    upload.compressed = true;
    const auto *bytes = static_cast<const uint8_t *>(pixels);
    upload.bytes.assign(bytes, bytes + size);
    fake.uploads.push_back(std::move(upload));
}

void compressed_tex_image_3d(uint32_t, int32_t level, uint32_t format, int32_t width,
                             int32_t height, int32_t depth, int32_t, int32_t size,
                             const void *pixels) {
    Upload upload;
    upload.format = format;
    upload.level = level;
    upload.width = width;
    upload.height = height;
    upload.depth = depth;
    upload.compressed = true;
    const auto *bytes = static_cast<const uint8_t *>(pixels);
    upload.bytes.assign(bytes, bytes + size);
    fake.uploads.push_back(std::move(upload));
}

void tex_parameter_i(uint32_t, uint32_t name, int32_t value) {
    fake.parameters.push_back({name, static_cast<uint32_t>(value), 0});
}

void pixel_store_i(uint32_t name, int32_t value) {
    assert(name == 0x0cf5);
    fake.unpack_alignment = static_cast<uint32_t>(value);
    fake.unpack_history.push_back(fake.unpack_alignment);
}

const d3d9_gl::TextureUploadApi api{
    bind_texture,    tex_image_2d, tex_image_3d, compressed_tex_image_2d, compressed_tex_image_3d,
    tex_parameter_i, pixel_store_i};

bool check(bool condition, const char *name) {
    if (!condition)
        std::fprintf(stderr, "FAIL %s\n", name);
    return condition;
}

void reset() {
    fake = {};
}

bool padded_bgra_mips() {
    using namespace d3d9_gl;
    reset();
    std::array<uint8_t, 108> source{};
    const MipSource levels[] = {{0, 20}, {80, 12}, {104, 4}};
    const std::array<std::array<uint8_t, 4>, 3> texels = {
        {{{3, 5, 7, 11}}, {{13, 17, 19, 23}}, {{29, 31, 37, 41}}}};
    for (size_t level = 0; level < 3; ++level) {
        const size_t dimension = 4 >> level;
        for (size_t y = 0; y < dimension; ++y)
            for (size_t x = 0; x < dimension; ++x)
                std::memcpy(source.data() + levels[level].offset + y * levels[level].pitch + x * 4,
                            texels[level].data(), 4);
    }
    std::vector<uint8_t> scratch;
    if (!check(upload_texture_2d(api, 9, 21, 4, 4, levels, 3, source.data(), source.size(), false,
                                 scratch) == TextureUploadStatus::ok,
               "padded BGRA upload") ||
        !check(fake.bound_texture == 9 && fake.uploads.size() == 3, "BGRA mip count"))
        return false;
    for (size_t level = 0; level < 3; ++level) {
        const size_t dimension = 4 >> level;
        const Upload &upload = fake.uploads[level];
        if (!check(!upload.compressed && upload.level == static_cast<int32_t>(level) &&
                       upload.width == static_cast<int32_t>(dimension) &&
                       upload.height == static_cast<int32_t>(dimension) &&
                       upload.format == 0x8058 && upload.bytes.size() == dimension * dimension * 4,
                   "BGRA mip metadata"))
            return false;
        for (size_t pixel = 0; pixel < dimension * dimension; ++pixel)
            for (size_t channel = 0; channel < 4; ++channel)
                if (!check(upload.bytes[pixel * 4 + channel] == texels[level][channel],
                           "BGRA padded rows packed"))
                    return false;
    }
    return check(fake.parameters.size() == 5 && fake.parameters[1][1] == 2 &&
                     fake.parameters[4][1] == 0x1906,
                 "BGRA chain and alpha swizzle configured");
}

bool x8_alpha_is_forced_opaque() {
    using namespace d3d9_gl;
    reset();
    const uint8_t source[] = {1, 2, 3, 0};
    const MipSource level[] = {{0, 4}};
    std::vector<uint8_t> scratch;
    if (!check(upload_texture_2d(api, 4, 22, 1, 1, level, 1, source, sizeof source, false,
                                 scratch) == TextureUploadStatus::ok,
               "X8 upload status"))
        return false;
    return check(fake.uploads.size() == 1 && fake.uploads[0].bytes.size() == 4 &&
                     fake.uploads[0].bytes[3] == 0 && fake.parameters.size() == 5 &&
                     fake.parameters[4][0] == 0x8e45 && fake.parameters[4][1] == 1,
                 "X8 alpha uses GL_ONE without changing source bytes");
}

bool dxt5_upload_paths() {
    using namespace d3d9_gl;
    const uint8_t source[] = {128, 0, 0, 0, 0, 0, 0, 0, 0x00, 0xf8, 0xe0, 0x07, 0, 0, 0, 0};
    const MipSource level[] = {{0, sizeof source}};
    std::vector<uint8_t> scratch;
    reset();
    if (!check(upload_texture_2d(api, 7, 0x35545844, 4, 4, level, 1, source, sizeof source, false,
                                 scratch) == TextureUploadStatus::ok,
               "DXT5 fallback status") ||
        !check(fake.uploads.size() == 1 && !fake.uploads[0].compressed &&
                   fake.uploads[0].format == 0x8058 && fake.uploads[0].bytes.size() == 64,
               "DXT5 fallback metadata"))
        return false;
    const std::array<uint8_t, 4> expected = {255, 0, 0, 128};
    if (!check(std::equal(expected.begin(), expected.end(), fake.uploads[0].bytes.begin()),
               "DXT5 fallback decoded texel"))
        return false;

    reset();
    if (!check(upload_texture_2d(api, 7, 0x35545844, 4, 4, level, 1, source, sizeof source, true,
                                 scratch) == TextureUploadStatus::ok,
               "DXT5 native status") ||
        !check(fake.uploads.size() == 1 && fake.uploads[0].compressed &&
                   fake.uploads[0].format == 0x83f3 &&
                   fake.uploads[0].bytes.size() == sizeof source,
               "DXT5 native data"))
        return false;

    reset();
    const TextureUploadApi no_compressed{
        bind_texture,    tex_image_2d, tex_image_3d, nullptr, compressed_tex_image_3d,
        tex_parameter_i, pixel_store_i};
    return check(upload_texture_2d(no_compressed, 7, 0x35545844, 4, 4, level, 1, source,
                                   sizeof source, true,
                                   scratch) == TextureUploadStatus::missing_entrypoint &&
                     fake.bound_texture == 0 && fake.uploads.empty(),
                 "missing native DXT entrypoint refused before mutation");
}

bool invalid_requests_do_not_mutate_gl() {
    using namespace d3d9_gl;
    reset();
    const uint8_t source[] = {1, 2, 3, 4};
    const MipSource invalid[] = {{1, 4}};
    std::vector<uint8_t> scratch;
    if (!check(upload_texture_2d(api, 3, 21, 1, 1, invalid, 1, source, sizeof source, false,
                                 scratch) == TextureUploadStatus::invalid_request,
               "invalid mip request rejected") ||
        !check(fake.bound_texture == 0 && fake.uploads.empty() && fake.parameters.empty(),
               "invalid mip request leaves GL untouched"))
        return false;
    return check(upload_texture_2d(api, 3, 999, 1, 1, invalid, 1, source, sizeof source, false,
                                   scratch) == TextureUploadStatus::unsupported_format &&
                     fake.bound_texture == 0 && fake.uploads.empty(),
                 "unsupported format rejected explicitly");
}

bool rgb565_upload_uses_two_byte_unpack_rows() {
    using namespace d3d9_gl;
    reset();
    const uint8_t source[] = {0x00, 0xf8, 0xe0, 0x07, 0x1f, 0x00, 0xaa, 0xbb,
                              0x1f, 0x00, 0xe0, 0x07, 0x00, 0xf8, 0xcc, 0xdd};
    const MipSource level[] = {{0, 8}};
    std::vector<uint8_t> scratch;
    if (!check(upload_texture_2d(api, 7, 23, 3, 2, level, 1, source, sizeof source, false,
                                 scratch) == TextureUploadStatus::ok,
               "RGB565 upload status") ||
        !check(fake.uploads.size() == 1 && fake.uploads[0].format == 0x8d62 &&
                   fake.uploads[0].external_format == 0x1907 && fake.uploads[0].type == 0x8363,
               "RGB565 upload format") ||
        !check(fake.uploads[0].bytes == std::vector<uint8_t>({0x00, 0xf8, 0xe0, 0x07, 0x1f, 0x00,
                                                              0x1f, 0x00, 0xe0, 0x07, 0x00, 0xf8}),
               "RGB565 padded rows are packed") ||
        !check(fake.unpack_history == std::vector<uint32_t>({2, 4}) && fake.unpack_alignment == 4,
               "RGB565 unpack alignment is restored"))
        return false;

    reset();
    const TextureUploadApi no_pixel_store{bind_texture,
                                          tex_image_2d,
                                          tex_image_3d,
                                          compressed_tex_image_2d,
                                          compressed_tex_image_3d,
                                          tex_parameter_i};
    return check(upload_texture_2d(no_pixel_store, 7, 23, 3, 2, level, 1, source, sizeof source,
                                   false, scratch) == TextureUploadStatus::missing_entrypoint &&
                     fake.bound_texture == 0 && fake.uploads.empty(),
                 "RGB565 upload refuses missing pixel-store entrypoint");
}

bool float_texture_uploads() {
    using namespace d3d9_gl;
    struct Format {
        uint32_t d3d, internal, external, type, bytes;
        uint32_t green, blue, alpha;
    };
    const Format formats[] = {
        {111, 0x822d, 0x1903, 0x140b, 2, 1, 1, 1},
        {112, 0x822f, 0x8227, 0x140b, 4, 0x1904, 1, 1},
        {113, 0x881a, 0x1908, 0x140b, 8, 0x1904, 0x1905, 0x1906},
        {114, 0x822e, 0x1903, 0x1406, 4, 1, 1, 1},
        {115, 0x8230, 0x8227, 0x1406, 8, 0x1904, 1, 1},
        {116, 0x8814, 0x1908, 0x1406, 16, 0x1904, 0x1905, 0x1906},
    };
    for (const auto &f : formats) {
        reset();
        const size_t row = 3 * f.bytes, pitch = row + 4;
        std::vector<uint8_t> source(pitch + row, 0xee), expected;
        for (size_t y = 0; y < 2; ++y)
            for (size_t x = 0; x < row; ++x) {
                source[y * pitch + x] = static_cast<uint8_t>(x + y * row);
                expected.push_back(source[y * pitch + x]);
            }
        const MipSource level[] = {{0, pitch}};
        std::vector<uint8_t> scratch;
        if (!check(upload_texture_2d(api, 7, f.d3d, 3, 2, level, 1, source.data(), source.size(),
                                     false, scratch) == TextureUploadStatus::ok,
                   "float texture upload status") ||
            !check(fake.uploads.size() == 1 && fake.uploads[0].format == f.internal &&
                       fake.uploads[0].external_format == f.external &&
                       fake.uploads[0].type == f.type && fake.uploads[0].bytes == expected,
                   "float texture upload layout") ||
            !check(fake.parameters.size() == 5 && fake.parameters[2][0] == 0x8e43 &&
                       fake.parameters[2][1] == f.green && fake.parameters[3][0] == 0x8e44 &&
                       fake.parameters[3][1] == f.blue && fake.parameters[4][0] == 0x8e45 &&
                       fake.parameters[4][1] == f.alpha,
                   "float texture sampling swizzle") ||
            !check(fake.unpack_alignment == 4 &&
                       (f.d3d != 111 || fake.unpack_history == std::vector<uint32_t>({2, 4})),
                   "float texture unpack alignment"))
            return false;
    }
    return true;
}

bool volume_texture_upload_packs_slices() {
    using namespace d3d9_gl;
    reset();
    std::array<uint8_t, 44> source{};
    const MipSource levels[] = {{0, 12}, {40, 4}};
    for (size_t z = 0; z < 2; ++z)
        for (size_t y = 0; y < 2; ++y)
            for (size_t x = 0; x < 2; ++x) {
                const size_t offset = z * 20 + y * 12 + x * 4;
                source[offset + 0] = uint8_t(10 + z * 40 + y * 20 + x * 4);
                source[offset + 1] = uint8_t(11 + z * 40 + y * 20 + x * 4);
                source[offset + 2] = uint8_t(12 + z * 40 + y * 20 + x * 4);
                source[offset + 3] = 255;
            }
    source[40] = 90;
    source[41] = 91;
    source[42] = 92;
    source[43] = 93;
    std::vector<uint8_t> expected;
    for (size_t z = 0; z < 2; ++z)
        for (size_t y = 0; y < 2; ++y)
            expected.insert(expected.end(), source.begin() + z * 20 + y * 12,
                            source.begin() + z * 20 + y * 12 + 8);
    std::vector<uint8_t> scratch;
    if (!check(upload_texture_3d(api, 15, 21, 2, 2, 2, levels, 2, source.data(), source.size(),
                                 false, scratch) == TextureUploadStatus::ok,
               "padded volume upload") ||
        !check(fake.bound_texture == 15 && fake.uploads.size() == 2,
               "volume mip count and object binding"))
        return false;
    if (!check(fake.uploads[0].width == 2 && fake.uploads[0].height == 2 &&
                   fake.uploads[0].depth == 2 && fake.uploads[0].bytes == expected,
               "volume rows are packed across slices") ||
        !check(fake.uploads[1].width == 1 && fake.uploads[1].height == 1 &&
                   fake.uploads[1].depth == 1 &&
                   fake.uploads[1].bytes == std::vector<uint8_t>({90, 91, 92, 93}),
               "volume mip dimensions and bytes") ||
        !check(fake.unpack_history == std::vector<uint32_t>({1, 4}) && fake.unpack_alignment == 4,
               "volume unpack alignment is restored"))
        return false;

    reset();
    const uint8_t dxt[] = {0x00, 0xf8, 0xe0, 0x07, 0, 0, 0, 0, 0xe0, 0x07, 0x00, 0xf8, 0, 0, 0, 0};
    const MipSource dxt_level[] = {{0, 8}};
    if (!check(upload_texture_3d(api, 16, 0x31545844, 4, 4, 2, dxt_level, 1, dxt, sizeof dxt, true,
                                 scratch) == TextureUploadStatus::ok &&
                   fake.uploads.size() == 1 && fake.uploads[0].compressed &&
                   fake.uploads[0].depth == 2 && fake.uploads[0].bytes.size() == sizeof dxt,
               "native DXT volume uses compressed 3D upload"))
        return false;
    reset();
    if (!check(upload_texture_3d(api, 17, 0x31545844, 4, 4, 2, dxt_level, 1, dxt, sizeof dxt, false,
                                 scratch) == TextureUploadStatus::ok &&
                   fake.uploads.size() == 1 && !fake.uploads[0].compressed &&
                   fake.uploads[0].depth == 2 && fake.uploads[0].bytes.size() == 128,
               "DXT volume falls back to decoded 3D upload"))
        return false;
    const auto &decoded = fake.uploads[0].bytes;
    return check(decoded[0] == 255 && decoded[1] == 0 && decoded[2] == 0 && decoded[3] == 255 &&
                     decoded[4 * 16] == 0 && decoded[4 * 16 + 1] == 255 &&
                     decoded[4 * 16 + 2] == 0 && decoded[4 * 16 + 3] == 255,
                 "DXT fallback decodes volume slices independently");
}

bool texture_store_lifecycle() {
    using namespace d3d9_gl;
    reset();
    const TextureStoreApi store_api{gen_textures, delete_textures, api};
    const uint8_t bgra[] = {1, 2, 3, 4};
    const uint8_t xrgb[] = {5, 6, 7, 0};
    const MipSource level[] = {{0, 4}};
    Texture2DStore store(store_api, false);

    if (!check(store.create(7, 21, 1, 1, level, 1, bgra, sizeof bgra) == TextureStoreStatus::ok,
               "store creates uploaded D3D9 resource"))
        return false;
    const TextureStoreEntry *created = store.find(7);
    if (!check(created && created->object == 101 && created->format == 21 && created->width == 1 &&
                   created->height == 1 && created->levels == 1 && store.size() == 1,
               "store reports GL object and resource descriptor") ||
        !check(store.create(7, 21, 1, 1, level, 1, bgra, sizeof bgra) ==
                       TextureStoreStatus::already_exists &&
                   fake.uploads.size() == 1,
               "duplicate resource does not upload"))
        return false;

    const MipSource invalid[] = {{1, 4}};
    if (!check(store.update(7, 22, 1, 1, invalid, 1, xrgb, sizeof xrgb) ==
                       TextureStoreStatus::invalid_upload &&
                   store.find(7)->format == 21 && fake.uploads.size() == 1,
               "invalid update leaves existing resource metadata and GL untouched") ||
        !check(store.update(7, 22, 1, 1, level, 1, xrgb, sizeof xrgb) == TextureStoreStatus::ok &&
                   store.find(7)->format == 22 && fake.uploads.size() == 2,
               "valid update refreshes existing resource"))
        return false;

    if (!check(store.release(7) == TextureStoreStatus::ok && store.size() == 0 &&
                   fake.deleted.size() == 1 && fake.deleted[0] == 101,
               "release deletes GL object and registry entry") ||
        !check(store.release(7) == TextureStoreStatus::not_found,
               "release rejects unknown resource"))
        return false;

    if (!check(store.create(9, 21, 1, 1, level, 1, bgra, sizeof bgra) == TextureStoreStatus::ok,
               "store creates second resource"))
        return false;
    store.clear();
    return check(store.size() == 0 && fake.deleted.size() == 2 && fake.deleted[1] == 102,
                 "clear releases all GL objects");
}

enum class SnapshotCode { Ok, Failed };
struct SnapshotStatus {
    SnapshotCode code = SnapshotCode::Ok;
};
struct SnapshotResource {
    struct Descriptor {
        uint32_t format, resource_type, usage, pool, width, height, depth, levels;
    };
    struct DescResult {
        SnapshotStatus status{};
        Descriptor descriptor;
    };
    struct LevelDesc {
        uint32_t format, width, height, depth, levels;
    };
    struct LevelResult {
        SnapshotStatus status{};
        LevelDesc descriptor;
    };
    struct Snapshot {
        SnapshotStatus status{};
        uint32_t pitch, size;
        uint64_t generation;
    };
    Descriptor desc{21, 3, 0, 1, 4, 2, 1, 2};
    std::array<std::vector<uint8_t>, 2> data = {std::vector<uint8_t>(32, 0x22),
                                                std::vector<uint8_t>(8, 0x77)};
    std::array<uint64_t, 2> generations{};
    std::array<uint32_t, 2> pitches{16, 8};
    int stale = -1;
    DescResult texture_descriptor() const {
        return {{}, desc};
    }
    LevelResult texture_level_descriptor(uint32_t face, uint32_t level) const {
        assert(face == 0 && level < 2);
        return {{}, {desc.format, desc.width >> level, desc.height >> level, 1, desc.levels}};
    }
    Snapshot cpu_texture_snapshot_level(uint32_t level) const {
        assert(level < 2);
        return {{int(level) == stale ? SnapshotCode::Failed : SnapshotCode::Ok},
                pitches[level],
                uint32_t(data[level].size()),
                generations[level]};
    }
    Snapshot cpu_texture_snapshot_face_level(uint32_t face, uint32_t level) const {
        assert(face == 0);
        return cpu_texture_snapshot_level(level);
    }
    const std::vector<uint8_t> &level_bytes(uint32_t face, uint32_t level) const {
        assert(face == 0);
        return data.at(level);
    }
};

struct CubeSnapshotResource {
    using Snapshot = SnapshotResource::Snapshot;
    struct Descriptor {
        uint32_t format, resource_type, usage, pool, width, height, depth, levels;
    };
    struct DescResult {
        SnapshotStatus status{};
        Descriptor descriptor;
    };
    struct LevelDesc {
        uint32_t format, width, height, depth, levels;
    };
    struct LevelResult {
        SnapshotStatus status{};
        LevelDesc descriptor;
    };

    std::array<std::array<std::vector<uint8_t>, 2>, 6> data;
    std::array<std::array<uint64_t, 2>, 6> generations{};

    CubeSnapshotResource() {
        for (uint32_t face = 0; face < 6; ++face) {
            data[face][0] = {uint8_t(face * 10 + 1), uint8_t(face * 10 + 2), uint8_t(face * 10 + 3),
                             uint8_t(face * 10 + 4)};
            data[face][1] = {uint8_t(face * 10 + 5)};
        }
    }
    DescResult texture_descriptor() const {
        return {{}, {28, 5, 0, 1, 2, 2, 1, 2}};
    }
    LevelResult texture_level_descriptor(uint32_t face, uint32_t level) const {
        assert(face < 6 && level < 2);
        const uint32_t extent = 2u >> level;
        return {{}, {28, extent, extent, 1, 2}};
    }
    Snapshot cpu_texture_snapshot_face_level(uint32_t face, uint32_t level) const {
        assert(face < 6 && level < 2);
        return {{}, 2u >> level, uint32_t(data[face][level].size()), generations[face][level]};
    }
    const std::vector<uint8_t> &level_bytes(uint32_t face, uint32_t level) const {
        return data.at(face).at(level);
    }
};

struct VolumeSnapshotResource {
    using Snapshot = SnapshotResource::Snapshot;
    struct Descriptor {
        uint32_t format, resource_type, usage, pool, width, height, depth, levels;
    };
    struct DescResult {
        SnapshotStatus status{};
        Descriptor descriptor;
    };
    struct LevelDesc {
        uint32_t format, width, height, depth, levels;
    };
    struct LevelResult {
        SnapshotStatus status{};
        LevelDesc descriptor;
    };

    Descriptor desc{21, 4, 0, 1, 2, 2, 2, 2};
    std::array<std::vector<uint8_t>, 2> data{std::vector<uint8_t>(32), std::vector<uint8_t>(4)};
    std::array<uint64_t, 2> generations{};
    int stale = -1;
    bool bad_depth = false;

    VolumeSnapshotResource() {
        for (size_t i = 0; i < data[0].size(); ++i)
            data[0][i] = uint8_t(i + 1);
        data[1] = {90, 91, 92, 93};
    }
    DescResult texture_descriptor() const {
        return {{}, desc};
    }
    LevelResult texture_level_descriptor(uint32_t face, uint32_t level) const {
        assert(face == 0 && level < 2);
        const uint32_t extent = 2u >> level;
        return {{}, {21, extent, extent, bad_depth && level == 1 ? 2u : extent, 2}};
    }
    Snapshot cpu_texture_snapshot_face_level(uint32_t face, uint32_t level) const {
        assert(face == 0 && level < 2);
        return {{int(level) == stale ? SnapshotCode::Failed : SnapshotCode::Ok},
                4u * (2u >> level),
                uint32_t(data[level].size()),
                generations[level]};
    }
    const std::vector<uint8_t> &level_bytes(uint32_t face, uint32_t level) const {
        assert(face == 0);
        return data.at(level);
    }
};
uint32_t snapshot_error() {
    const auto e = fake.error;
    fake.error = 0;
    return e;
}

void snapshot_cache() {
    using namespace d3d9_gl;
    using S = TextureSnapshotStatus;
    reset();
    const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
    bool current = false;
    TextureSnapshotCache cache(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 2, 80);
    SnapshotResource resource;
    assert(cache.resolve(1, resource).status == S::wrong_context && fake.uploads.empty());
    current = true;
    resource.stale = 1;
    auto r = cache.resolve(1, resource);
    assert(r.status == S::stale_or_locked && r.level == 1 && fake.uploads.empty());
    resource.stale = -1;
    r = cache.resolve(1, resource);
    assert(r.status == S::ok && r.object == 101 && !r.cache_hit);
    assert(cache.size() == 1 && cache.logical_bytes() == 40 && fake.uploads.size() == 2);
    assert(fake.uploads[0].bytes == resource.data[0] && fake.uploads[1].bytes == resource.data[1]);
    r = cache.resolve(1, resource);
    assert(r.cache_hit && r.object == 101 && fake.uploads.size() == 2);

    // Check every mip on cache hits; never return stale CPU/GPU data.
    resource.stale = 1;
    r = cache.resolve(1, resource);
    assert(r.status == S::stale_or_locked && !r.object && fake.uploads.size() == 2);
    resource.stale = -1;
    resource.data[1][0] = 0xab;
    resource.generations[1]++;
    fake.fail_level = 1;
    r = cache.resolve(1, resource);
    assert(r.status == S::driver_error && !r.object && r.gl_error == 0x0502);
    assert(fake.deleted.size() == 1 && fake.deleted[0] == 102 && cache.logical_bytes() == 40);
    fake.fail_level = -1;
    r = cache.resolve(1, resource);
    assert(r.status == S::ok && !r.cache_hit && r.object == 103);
    assert(fake.deleted.size() == 2 && fake.deleted[1] == 101 &&
           fake.uploads.back().bytes[0] == 0xab && cache.logical_bytes() == 40);
    resource.generations[1] = 0;
    assert(cache.resolve(1, resource).status == S::invalid_resource);
    resource.generations[1] = 1;
    resource.desc.usage = 1;
    assert(cache.resolve(1, resource).status == S::ok);
    resource.desc.usage = 0;
    resource.data[1].pop_back();
    assert(cache.resolve(1, resource).status == S::invalid_layout);
    resource.data[1].push_back(0x77);
    assert(cache.resolve(2, resource).status == S::ok && cache.logical_bytes() == 80);
    assert(cache.resolve(3, resource).status == S::retained_capacity);
    ++resource.generations[0];
    assert(cache.resolve(1, resource).status == S::retained_capacity); // replacement peak
    assert(cache.release(2).status == S::ok);
    assert(cache.resolve(1, resource).status == S::ok && cache.logical_bytes() == 40);
    current = false;
    assert(cache.shutdown().status == S::wrong_context && cache.size() == 1);
    current = true;
    assert(cache.release(99).status == S::ok);
    assert(cache.release(1).status == S::ok);
    resource.generations = {}; // ID reuse after COM release
    assert(cache.resolve(1, resource).status == S::ok);
    assert(cache.shutdown().status == S::ok && cache.logical_bytes() == 0 && !cache.size());
    assert(cache.shutdown().status == S::ok);
}

void draw_protects_all_sampler_textures() {
    using namespace d3d9_gl;
    using S = TextureSnapshotStatus;
    reset();
    const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
    bool current = true;
    TextureSnapshotCache cache(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 2, 80,
        TextureEvictionPolicy::lru);
    SnapshotResource resource;
    assert(cache.resolve(1, resource).status == S::ok);
    assert(cache.resolve(2, resource).status == S::ok);
    {
        const uint32_t ids[] = {1, 3};
        TextureSnapshotCache::DrawProtection guard(cache, ids, 2);
        assert(cache.resolve(1, resource).cache_hit);
        assert(cache.resolve(3, resource).status == S::ok);
        assert(cache.resolve(1, resource).cache_hit);
        // Both existing textures belong to this draw, so neither may be evicted.
        assert(cache.resolve(4, resource).status == S::retained_capacity);
    }
    assert(cache.resolve(4, resource).status == S::ok);
    assert(cache.shutdown().status == S::ok);
}

void float_snapshot_budget() {
    using namespace d3d9_gl;
    using S = TextureSnapshotStatus;
    reset();
    const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
    bool current = true;
    SnapshotResource resource;
    resource.desc.format = 116;
    resource.pitches = {64, 32};
    resource.data[0].resize(128);
    resource.data[1].resize(32);
    TextureSnapshotCache small(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 1, 159);
    assert(small.resolve(1, resource).status == S::retained_capacity && fake.uploads.empty());
    TextureSnapshotCache exact(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 1, 160);
    assert(exact.resolve(1, resource).status == S::ok && exact.logical_bytes() == 160);
    assert(fake.uploads.size() == 2 && fake.uploads[0].bytes.size() == 128 &&
           fake.uploads[1].bytes.size() == 32);
    assert(exact.shutdown().status == S::ok);
}

void cube_a8_snapshot_cache() {
    using namespace d3d9_gl;
    reset();
    const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
    bool current = true;
    TextureSnapshotCache cache(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 1, 120);
    CubeSnapshotResource resource;
    const auto result = cache.resolve(77, resource);
    if (result.status != TextureSnapshotStatus::ok)
        std::fprintf(stderr, "cube A8 snapshot status=%u gl=%u level=%u\n", unsigned(result.status),
                     result.gl_error, result.level);
    assert(result.status == TextureSnapshotStatus::ok && result.object == 101);
    assert(cache.logical_bytes() == 120 && fake.uploads.size() == 12);
    for (uint32_t face = 0; face < 6; ++face) {
        const auto &base = fake.uploads[face * 2];
        const auto &mip = fake.uploads[face * 2 + 1];
        assert(base.width == 2 && base.height == 2 && base.bytes.size() == 16);
        assert(base.bytes[0] == 0 && base.bytes[1] == 0 && base.bytes[2] == 0 &&
               base.bytes[3] == uint8_t(face * 10 + 1));
        assert(mip.width == 1 && mip.height == 1 && mip.bytes.size() == 4 && mip.bytes[0] == 0 &&
               mip.bytes[1] == 0 && mip.bytes[2] == 0 && mip.bytes[3] == uint8_t(face * 10 + 5));
    }
    assert(cache.shutdown().status == TextureSnapshotStatus::ok);
}

void volume_snapshot_cache() {
    using namespace d3d9_gl;
    using S = TextureSnapshotStatus;
    reset();
    const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
    bool current = true;
    TextureSnapshotCache cache(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 2, 128);
    VolumeSnapshotResource resource;
    resource.bad_depth = true;
    assert(cache.resolve(31, resource).status == S::invalid_layout && fake.uploads.empty());
    resource.bad_depth = false;
    resource.stale = 1;
    assert(cache.resolve(31, resource).status == S::stale_or_locked && fake.uploads.empty());
    resource.stale = -1;
    const auto created = cache.resolve(31, resource);
    assert(created.status == S::ok && created.object == 101 && !created.cache_hit);
    assert(cache.logical_bytes() == 36 && fake.uploads.size() == 2);
    assert(fake.uploads[0].width == 2 && fake.uploads[0].height == 2 &&
           fake.uploads[0].depth == 2 && fake.uploads[0].bytes == resource.data[0]);
    assert(fake.uploads[1].width == 1 && fake.uploads[1].height == 1 &&
           fake.uploads[1].depth == 1 && fake.uploads[1].bytes == resource.data[1]);
    assert(cache.resolve(31, resource).cache_hit && fake.uploads.size() == 2);
    resource.data[0][0] = 0xee;
    ++resource.generations[0];
    const auto replacement = cache.resolve(31, resource);
    assert(replacement.status == S::ok && !replacement.cache_hit && replacement.object == 102);
    const bool replaced = fake.deleted.size() == 1 && fake.deleted[0] == created.object &&
                          fake.uploads[2].bytes[0] == 0xee && cache.logical_bytes() == 36;
    if (!replaced)
        std::fprintf(stderr,
                     "volume replacement state deleted=%zu first=%u expected=%u upload=%zu "
                     "first_byte=%u logical=%zu\n",
                     fake.deleted.size(), fake.deleted.empty() ? 0 : fake.deleted[0],
                     created.object, fake.uploads.size(), fake.uploads.back().bytes[0],
                     cache.logical_bytes());
    assert(replaced);
    assert(cache.shutdown().status == S::ok);
}

void native_cpu_shadow_feeds_texture_snapshot_cache() {
    using namespace d3d9_gl;
    using S = TextureSnapshotStatus;
    reset();
    const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
    bool current = true;
    TextureSnapshotCache cache(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 2, 64);
    NativeD3d9Device device;
    NativeResourceDescriptor descriptor;
    descriptor.kind = NativeResourceKind::texture_2d;
    descriptor.width = descriptor.height = 2;
    descriptor.depth = 1;
    descriptor.levels = 1;
    descriptor.format = 21;
    assert(device.resources().create(77, descriptor));
    std::array<std::uint8_t, 16> pixels{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const NativeSubresourceDescriptor subresource{0, 0, 2, 2, 1, 8, 16};
    assert(device.resources().write_subresource(77, subresource, pixels.data(), pixels.size()));
    const auto resource = device.resource_view(77);
    auto first = cache.resolve(77, resource);
    assert(first.status == S::ok && first.object == 101 && fake.uploads.size() == 1);
    assert(fake.uploads[0].width == 2 && fake.uploads[0].height == 2 &&
           fake.uploads[0].bytes.size() == pixels.size());
    const auto hit = cache.resolve(77, resource);
    assert(hit.status == S::ok && hit.cache_hit && hit.object == first.object &&
           fake.uploads.size() == 1);
    pixels[0] = 0xfe;
    assert(device.resources().write_subresource(77, subresource, pixels.data(), pixels.size()));
    const auto updated = cache.resolve(77, resource);
    assert(updated.status == S::ok && !updated.cache_hit && updated.object != first.object &&
           fake.uploads.size() == 2 && fake.uploads.back().bytes[0] == 0xfe);
    assert(cache.shutdown().status == S::ok);
}

void native_block_compressed_shadows_feed_texture_cache() {
    using namespace d3d9_gl;
    using S = TextureSnapshotStatus;
    for (const uint32_t format : {0x31545844u, 0x33545844u, 0x35545844u}) {
        reset();
        const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
        bool current = true;
        TextureSnapshotCache cache(
            snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, true, 2, 512);
        NativeD3d9Device device;
        NativeResourceDescriptor descriptor;
        descriptor.kind = NativeResourceKind::texture_2d;
        descriptor.width = 5;
        descriptor.height = 7;
        descriptor.levels = 2;
        descriptor.format = format;
        assert(device.resources().create(78, descriptor));
        const size_t block = format == 0x31545844u ? 8 : 16;
        // Two block columns, two block rows, with padding between rows.
        const size_t pitch = 3 * block;
        std::vector<uint8_t> base(5 * block, 0xee);
        std::fill_n(base.begin(), 2 * block, uint8_t(0x11));
        std::fill_n(base.begin() + pitch, 2 * block, uint8_t(0x22));
        const NativeSubresourceDescriptor level0{0, 0, 5, 7, 1, pitch, base.size()};
        assert(device.resources().write_subresource(78, level0, base.data(), base.size()));
        std::vector<uint8_t> mip(block, 0x33);
        const NativeSubresourceDescriptor level1{0, 1, 2, 3, 1, block, block};
        assert(device.resources().write_subresource(78, level1, mip.data(), mip.size()));
        const auto resource = device.resource_view(78);
        const auto first = cache.resolve(78, resource);
        assert(first.status == S::ok && !first.cache_hit && fake.uploads.size() == 2);
        assert(fake.uploads[0].compressed && fake.uploads[0].bytes.size() == 4 * block);
        assert(fake.uploads[0].bytes[2 * block - 1] == 0x11 &&
               fake.uploads[0].bytes[2 * block] == 0x22);
        assert(fake.uploads[1].compressed && fake.uploads[1].bytes == mip);
        const auto generation = resource.cpu_texture_snapshot_face_level(0, 0).generation;
        auto invalid = level0;
        invalid.row_pitch = block;
        assert(!device.resources().write_subresource(78, invalid, base.data(), base.size()));
        invalid = level0;
        --invalid.slice_pitch;
        assert(!device.resources().write_subresource(78, invalid, base.data(), base.size() - 1));
        assert(resource.cpu_texture_snapshot_face_level(0, 0).generation == generation);
        assert(cache.resolve(78, resource).cache_hit && fake.uploads.size() == 2);
        assert(cache.shutdown().status == S::ok);
    }
}

void lru_eviction_policy() {
    using namespace d3d9_gl;
    using S = TextureSnapshotStatus;
    reset();
    const TextureSnapshotApi snapshot_api{{gen_textures, delete_textures, api}, snapshot_error};
    bool current = true;
    TextureSnapshotCache cache(
        snapshot_api, [](void *p) { return *static_cast<bool *>(p); }, &current, false, 2, 80,
        TextureEvictionPolicy::lru);
    SnapshotResource resource;

    auto r1 = cache.resolve(1, resource);
    auto r2 = cache.resolve(2, resource);
    assert(r1.status == S::ok && r2.status == S::ok && cache.size() == 2);
    assert(r1.object == 101 && r2.object == 102);

    // Touch ID 1 so ID 2 becomes the least-recently-used entry.
    auto hit1 = cache.resolve(1, resource);
    assert(hit1.status == S::ok && hit1.cache_hit && hit1.object == 101);

    // Inserting ID 3 evicts ID 2 (object 102), preserving ID 1.
    auto r3 = cache.resolve(3, resource);
    assert(r3.status == S::ok && !r3.cache_hit && cache.size() == 2 && cache.evicted_count() == 1);
    assert(fake.deleted.size() == 1 && fake.deleted[0] == 102);
    assert(cache.resolve(1, resource).cache_hit);

    // Invalid resource must never trigger eviction of valid entries.
    resource.stale = 0;
    assert(cache.resolve(4, resource).status == S::stale_or_locked);
    assert(cache.size() == 2 && cache.evicted_count() == 1);
    resource.stale = -1;

    // Replacing ID 1 while full evicts ID 3 so peak replacement fits inside budget.
    ++resource.generations[0];
    auto rep1 = cache.resolve(1, resource);
    assert(rep1.status == S::ok && !rep1.cache_hit && cache.size() == 1 &&
           cache.evicted_count() == 2 && cache.logical_bytes() == 40);

    // Age-based eviction drops entries older than the given sequence, skipping protected_id.
    assert(cache.resolve(5, resource).status == S::ok && cache.size() == 2);
    const uint64_t cutoff = cache.access_sequence();
    assert(cache.evict_unused_before(cutoff, 1).status == S::ok && cache.size() == 2);
    assert(cache.evict_unused_before(cutoff).status == S::ok && cache.size() == 1 &&
           cache.evicted_count() == 3);

    // Oversized resource fails closed without evicting the remaining entry.
    CubeSnapshotResource big_cube;
    assert(cache.resolve(9, big_cube).status == S::retained_capacity);
    assert(cache.size() == 1 && cache.evicted_count() == 3);
    assert(cache.shutdown().status == S::ok);
}

} // namespace

int main() {
    if (!padded_bgra_mips() || !x8_alpha_is_forced_opaque() || !dxt5_upload_paths() ||
        !invalid_requests_do_not_mutate_gl() || !rgb565_upload_uses_two_byte_unpack_rows() ||
        !float_texture_uploads() || !volume_texture_upload_packs_slices() ||
        !texture_store_lifecycle())
        return 1;
    snapshot_cache();
    float_snapshot_budget();
    cube_a8_snapshot_cache();
    volume_snapshot_cache();
    native_cpu_shadow_feeds_texture_snapshot_cache();
    native_block_compressed_shadows_feed_texture_cache();
    lru_eviction_policy();
    draw_protects_all_sampler_textures();
    std::puts("PASS D3D9 GL texture resource upload API");
    return 0;
}
