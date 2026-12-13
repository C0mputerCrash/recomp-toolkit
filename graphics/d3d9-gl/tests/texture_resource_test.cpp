#include "../texture_resource.h"
#include "../texture_store.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace {

struct Upload {
    uint32_t format = 0;
    int32_t level = 0, width = 0, height = 0;
    bool compressed = false;
    std::vector<uint8_t> bytes;
};

struct FakeGl {
    uint32_t bound_texture = 0;
    uint32_t next_texture = 100;
    std::vector<Upload> uploads;
    std::vector<std::array<uint32_t, 3>> parameters;
    std::vector<uint32_t> deleted;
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
                  uint32_t, uint32_t, const void *pixels) {
    Upload upload;
    upload.format = static_cast<uint32_t>(format);
    upload.level = level;
    upload.width = width;
    upload.height = height;
    const size_t size = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    const auto *bytes = static_cast<const uint8_t *>(pixels);
    upload.bytes.assign(bytes, bytes + size);
    fake.uploads.push_back(std::move(upload));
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

void tex_parameter_i(uint32_t, uint32_t name, int32_t value) {
    fake.parameters.push_back({name, static_cast<uint32_t>(value), 0});
}

const d3d9_gl::TextureUploadApi api{bind_texture, tex_image_2d, compressed_tex_image_2d,
                                    tex_parameter_i};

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
    return check(fake.parameters.size() == 3 && fake.parameters[1][1] == 2 &&
                     fake.parameters[2][1] == 0x1906,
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
                     fake.uploads[0].bytes[3] == 0 && fake.parameters.size() == 3 &&
                     fake.parameters[2][0] == 0x8e45 && fake.parameters[2][1] == 1,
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
    const TextureUploadApi no_compressed{bind_texture, tex_image_2d, nullptr, tex_parameter_i};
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

} // namespace

int main() {
    if (!padded_bgra_mips() || !x8_alpha_is_forced_opaque() || !dxt5_upload_paths() ||
        !invalid_requests_do_not_mutate_gl() || !texture_store_lifecycle())
        return 1;
    std::puts("PASS D3D9 GL texture resource upload API");
    return 0;
}
