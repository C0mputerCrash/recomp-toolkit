#pragma once

#include "../../graphics/d3d9-gl/shader_vertex_plan.h"
#include "../../graphics/d3d9-gl/texture_resource.h"
#include "../../graphics/d3d9-gl/texture_store.h"

// Included by main.cpp after its GL entrypoint loader, shader and pixel
// helpers. This fixture owns distinct objects and shares only the test FBO.
struct ResourceFixture {
    GLuint vao = 0, buffers[3]{}, samplers[2]{};
    GLuint vs = 0, fs = 0, program = 0;
    ~ResourceFixture() {
        pUseProgram(0);
        pBindVertexArray(0);
        pBindBuffer(GL_ARRAY_BUFFER, 0);
        for (GLuint i = 0; i < 2; ++i) {
            pBindSampler(i, 0);
            pActiveTexture(GL_TEXTURE0 + i);
            pBindTexture(GL_TEXTURE_2D, 0);
        }
        pActiveTexture(GL_TEXTURE0);
        pDeleteSamplers(2, samplers);
        pDeleteBuffers(3, buffers);
        if (vao)
            pDeleteVertexArrays(1, &vao);
        if (program)
            pDeleteProgram(program);
        if (vs)
            pDeleteShader(vs);
        if (fs)
            pDeleteShader(fs);
    }
};

struct SamplerGl {
    decltype(pSamplerParameteri) SamplerParameteri = pSamplerParameteri;
    decltype(pSamplerParameterf) SamplerParameterf = pSamplerParameterf;
    decltype(pSamplerParameterfv) SamplerParameterfv = pSamplerParameterfv;
};

struct DrawGl {
    void BindVertexArray(GLuint value) {
        pBindVertexArray(value);
    }
    void BindBuffer(GLenum target, GLuint value) {
        pBindBuffer(target, value);
    }
    void EnableVertexAttribArray(GLuint location) {
        pEnableVertexAttribArray(location);
    }
    void DisableVertexAttribArray(GLuint location) {
        pDisableVertexAttribArray(location);
    }
    void VertexAttribPointer(GLuint location, GLint size, GLenum type, bool normalized,
                             GLsizei stride, const void *offset) {
        pVertexAttribPointer(location, size, type, normalized ? GL_TRUE : GL_FALSE, stride, offset);
    }
    void VertexAttribDivisor(GLuint location, GLuint divisor) {
        pVertexAttribDivisor(location, divisor);
    }
    void DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *offset,
                                GLint base_vertex) {
        pDrawElementsBaseVertex(mode, count, type, offset, base_vertex);
    }
    void DrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type,
                                         const void *offset, GLsizei instances, GLint base_vertex) {
        pDrawElementsInstancedBaseVertex(mode, count, type, offset, instances, base_vertex);
    }
    void DrawArrays(GLenum mode, GLint first, GLsizei count) {
        pDrawArrays(mode, first, count);
    }
};

static bool exercise_resource_fixture() {
    using namespace d3d9_gl;
    TextureUploadApi texture_api{};
    texture_api.bind_texture = pBindTexture;
    texture_api.tex_image_2d = pTexImage2D;
    texture_api.compressed_tex_image_2d = pCompressedTexImage2D;
    texture_api.tex_parameter_i = pTexParameteri;
    texture_api.pixel_store_i = pPixelStorei;
    const TextureStoreApi texture_store_api{pGenTextures, pDeleteTextures, texture_api};
    ResourceFixture r;
    Texture2DStore texture_store(texture_store_api, false);
    Texture2DStore dxt_store(texture_store_api, false);
    Texture2DStore native_dxt_store(texture_store_api, true);
    GLint units = 0;
    pGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    if (units < 2) {
        LOG("FAIL resource fixture requires two fragment texture units\n");
        return false;
    }
    const char *vertex = R"GLSL(#version 330 core
layout(location=0) in vec2 position;
layout(location=7) in vec2 offset;
layout(location=2) in vec4 color;
flat out int instance_id;
flat out vec4 tint;
void main() {
    instance_id = gl_InstanceID;
    tint = color;
    float y = (gl_InstanceID & 1) == 0 ? -0.5 : 0.5;
    gl_Position = vec4(position + offset + vec2(0,y),0,1);
}
)GLSL";
    const char *fragment = R"GLSL(#version 330 core
flat in int instance_id;
flat in vec4 tint;
uniform sampler2D repeat_image;
uniform sampler2D border_image;
uniform int mode;
out vec4 result;
void main() {
    if (mode == 0) result = tint;
    else if (mode == 1) result = textureLod(repeat_image,vec2(0.25),float(instance_id % 3));
    else if ((instance_id & 1) == 0) result = textureLod(repeat_image,vec2(1.25,0.25),1.0);
    else result = textureLod(border_image,vec2(1.25,0.25),1.0);
}
)GLSL";
    r.vs = compile_shader(GL_VERTEX_SHADER, vertex);
    r.fs = compile_shader(GL_FRAGMENT_SHADER, fragment);
    if (!r.vs || !r.fs)
        return false;
    r.program = pCreateProgram();
    if (!r.program)
        return false;
    pAttachShader(r.program, r.vs);
    pAttachShader(r.program, r.fs);
    pLinkProgram(r.program);
    GLint linked = 0;
    pGetProgramiv(r.program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char message[2048]{};
        pGetProgramInfoLog(r.program, sizeof message, nullptr, message);
        LOG("FAIL resource fixture link: %s\n", message);
        return false;
    }
    pUseProgram(r.program);
    const GLint mode = pGetUniformLocation(r.program, "mode");
    const GLint repeat_loc = pGetUniformLocation(r.program, "repeat_image");
    const GLint border_loc = pGetUniformLocation(r.program, "border_image");
    if (mode < 0 || repeat_loc < 0 || border_loc < 0)
        return false;
    pUniform1i(repeat_loc, 0);
    pUniform1i(border_loc, 1);

    // Nonzero stream offsets, nonzero start index, negative base vertex.
    // Two instances share each instance record (divisor 2).
    const float positions[] = {99, 99, -0.3f, -0.3f, 0.3f, -0.3f, 0.3f, 0.3f, -0.3f, 0.3f};
    const uint16_t indices[] = {99, 4, 5, 6, 4, 6, 7};
    struct Instance {
        float x, y;
        uint8_t bgra[4];
    };
    struct InstanceData {
        uint32_t prefix;
        Instance items[2];
    };
    static_assert(sizeof(Instance) == 12 && offsetof(Instance, bgra) == 8 &&
                      offsetof(InstanceData, items) == 4,
                  "fixture vertex layout");
    const InstanceData instances = {0,
                                    {{-0.5f, 0, {16, 32, 64, 128}}, {0.5f, 0, {192, 64, 16, 255}}}};
    const VertexElement elements[] = {{0, 0, 1, 0, 0, 0},
                                      {1, 0, 1, 0, 5, 0},
                                      {1, 8, 4, 0, 10, 0},
                                      {1, 8, 4, 0, 10, 1},
                                      {0xff, 0, 17, 0, 0, 0}};
    std::array<Stream, 16> streams{};
    streams[0] = {sizeof positions, 8, 8, 0x40000004, true};
    streams[1] = {sizeof instances, 4, 12, 0x80000002, true};
    PrimitivePlan primitive;
    IndexRange range;
    VertexPlan plan;
    constexpr int base = -4;
    if (!primitive_plan(4, 2, primitive) ||
        !indexed_range(reinterpret_cast<const uint8_t *>(indices), sizeof indices, 101, 1,
                       primitive.count, base, 4, 4, range) ||
        !vertex_plan(elements, 5, streams, true, range.first, range.last, plan) ||
        plan.count != 4 || plan.instances != 4) {
        LOG("FAIL resource fixture draw plan\n");
        return false;
    }
    LOG("resource draw count=%u base=%d index_offset=%zu instances=%u divisor=%u\n",
        primitive.count, base, range.byte_offset, plan.instances, plan.attributes[2].divisor);
    pGenVertexArrays(1, &r.vao);
    pBindVertexArray(r.vao);
    pGenBuffers(3, r.buffers);
    if (!r.vao || !r.buffers[0] || !r.buffers[1] || !r.buffers[2])
        return false;
    pBindBuffer(GL_ARRAY_BUFFER, r.buffers[0]);
    pBufferData(GL_ARRAY_BUFFER, sizeof positions, positions, GL_STATIC_DRAW);
    pBindBuffer(GL_ARRAY_BUFFER, r.buffers[1]);
    pBufferData(GL_ARRAY_BUFFER, sizeof instances, &instances, GL_STATIC_DRAW);
    pBindBuffer(GL_ELEMENT_ARRAY_BUFFER, r.buffers[2]);
    pBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof indices, indices, GL_STATIC_DRAW);
    DrawBuffers draw_buffers;
    draw_buffers.vertex_array = r.vao;
    draw_buffers.streams[0] = r.buffers[0];
    draw_buffers.streams[1] = r.buffers[1];
    draw_buffers.indices = r.buffers[2];
    // Shader metadata in register order need not match declaration order.
    // COLOR1 is present in the declaration but unused by this shader.
    const ShaderVertexInput inputs[] = {{10, 0, 2}, {0, 0, 0}, {5, 0, 7}};
    ShaderVertexPlan shader_plan;
    if (bind_shader_inputs(plan, inputs, 3, shader_plan) != ShaderVertexResult::ok ||
        shader_plan.vertices.count != 3) {
        LOG("FAIL resource fixture shader semantic binding\n");
        return false;
    }
    LOG("PASS resource fixture sparse shader locations and unused declaration element\n");
    DrawSubmissionState submission_state;
    DrawGl draw_gl;
    RenderState state(false);
    if (!state.set(22, 1))
        return false;
    StateGl gl;
    apply_draw_state(gl, state.plan(false));
    pDisable(GL_PRIMITIVE_RESTART);
    const auto draw = [&](int m) {
        pUniform1i(mode, m);
        pClearColor(0, 0, 0, 1);
        pClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        const auto result = submit_shader_draw(draw_gl, primitive, &range, base, 0, shader_plan,
                                               draw_buffers, submission_state);
        if (result != DrawSubmissionResult::submitted)
            LOG("FAIL resource fixture draw submission result=%u\n", unsigned(result));
    };
    const auto pixels = [&](const char *name, const uint8_t *a, const uint8_t *b, const uint8_t *c,
                            const uint8_t *d) {
        bool ok = pixel_is(16, 8, a);
        ok &= pixel_is(16, 24, b);
        ok &= pixel_is(48, 8, c);
        ok &= pixel_is(48, 24, d);
        const GLenum error = pGetError();
        LOG("%s resource_fixture %s gl_error=0x%x\n", ok && error == GL_NO_ERROR ? "PASS" : "FAIL",
            name, unsigned(error));
        return ok && error == GL_NO_ERROR;
    };

    SamplerCaps caps;
    caps.anisotropy = SDL_GL_ExtensionSupported("GL_EXT_texture_filter_anisotropic") ||
                      SDL_GL_ExtensionSupported("GL_ARB_texture_filter_anisotropic");
    // Capability logging is not a mirror-once/anisotropy pixel test.
    caps.mirror_once = SDL_GL_ExtensionSupported("GL_ARB_texture_mirror_clamp_to_edge") ||
                       SDL_GL_ExtensionSupported("GL_EXT_texture_mirror_clamp");
    GLint major = 0, minor = 0;
    pGetIntegerv(GL_MAJOR_VERSION, &major);
    pGetIntegerv(GL_MINOR_VERSION, &minor);
    caps.mirror_once |= major > 4 || (major == 4 && minor >= 4);
    pGetFloatv(GL_MAX_TEXTURE_LOD_BIAS, &caps.max_lod_bias);
    if (caps.anisotropy)
        pGetFloatv(0x84ff, &caps.max_anisotropy);
    LOG("sampler_caps mirror_once=%d anisotropy=%d max_aniso=%.2f max_lod_bias=%.2f\n",
        int(caps.mirror_once), int(caps.anisotropy), caps.max_anisotropy, caps.max_lod_bias);
    SamplerState repeat, border;
    SamplerPlan a, b;
    if (!repeat.set(7, 1) || !border.set(7, 1) || !border.set(1, 4) || !border.set(4, 0xffff00ff) ||
        repeat.plan(caps, {3, false}, a) != SamplerResult::ok ||
        border.plan(caps, {3, false}, b) != SamplerResult::ok || a.first_level != 0 ||
        b.first_level != 0 || a.level_count != 3 || b.level_count != 3)
        return false;
    pGenSamplers(2, r.samplers);
    if (!r.samplers[0] || !r.samplers[1])
        return false;
    SamplerGl sampler_gl;
    apply_sampler_state(sampler_gl, r.samplers[0], a);
    apply_sampler_state(sampler_gl, r.samplers[1], b);
    pBindSampler(0, r.samplers[0]);
    pBindSampler(1, r.samplers[1]);

    const auto bind_both = [&](GLuint texture) {
        pActiveTexture(GL_TEXTURE1);
        pBindTexture(GL_TEXTURE_2D, texture);
        pActiveTexture(GL_TEXTURE0);
        pBindTexture(GL_TEXTURE_2D, texture);
    };
    const uint8_t red[] = {255, 0, 0, 255}, green[] = {0, 255, 0, 255}, blue[] = {0, 0, 255, 255},
                  magenta[] = {255, 0, 255, 255};
    const uint8_t left[] = {64, 32, 16, 128}, right[] = {16, 64, 192, 255};

    uint8_t bgra[108]{};
    const MipSource source[] = {{0, 20}, {80, 12}, {104, 4}};
    const uint8_t texels[][4] = {{0, 0, 255, 255}, {0, 255, 0, 255}, {255, 0, 0, 255}};
    for (unsigned level = 0; level < 3; ++level) {
        unsigned dim = 4 >> level;
        for (unsigned y = 0; y < dim; ++y)
            for (unsigned x = 0; x < dim; ++x)
                memcpy(bgra + source[level].offset + y * source[level].pitch + x * 4, texels[level],
                       4);
    }
    if (texture_store.create(1, 21, 4, 4, source, 3, bgra, sizeof bgra) != TextureStoreStatus::ok)
        return false;
    bind_both(texture_store.find(1)->object);
    draw(0);
    if (!pixels("signed-base-divisor2-bgra", left, left, right, right))
        return false;
    draw(1);
    if (!pixels("bgra-mip-lod", red, green, blue, red))
        return false;
    draw(2);
    if (!pixels("independent-repeat-border-samplers", green, magenta, green, magenta))
        return false;

    for (unsigned level = 0; level < 3; ++level) {
        const unsigned dimension = 4 >> level;
        for (unsigned y = 0; y < dimension; ++y)
            for (unsigned x = 0; x < dimension; ++x)
                bgra[source[level].offset + y * source[level].pitch + x * 4 + 3] = 0;
    }
    if (texture_store.update(1, 22, 4, 4, source, 3, bgra, sizeof bgra) != TextureStoreStatus::ok)
        return false;
    bind_both(texture_store.find(1)->object);
    draw(1);
    if (!pixels("x8-bgra-mip-alpha-one", red, green, blue, red))
        return false;

    std::array<uint8_t, 54> rgb565{};
    const MipSource rgb565_levels[] = {{0, 12}, {40, 6}, {52, 4}};
    constexpr unsigned rgb565_widths[] = {5, 2, 1};
    constexpr unsigned rgb565_heights[] = {3, 1, 1};
    constexpr uint16_t rgb565_colors[] = {0xf800, 0x07e0, 0x001f};
    for (unsigned level = 0; level < 3; ++level) {
        for (unsigned y = 0; y < rgb565_heights[level]; ++y) {
            for (unsigned x = 0; x < rgb565_widths[level]; ++x) {
                std::memcpy(rgb565.data() + rgb565_levels[level].offset +
                                y * rgb565_levels[level].pitch + x * sizeof(uint16_t),
                            &rgb565_colors[level], sizeof(uint16_t));
            }
        }
    }
    if (texture_store.create(4, 23, 5, 3, rgb565_levels, 3, rgb565.data(), rgb565.size()) !=
        TextureStoreStatus::ok)
        return false;
    bind_both(texture_store.find(4)->object);
    draw(1);
    if (!pixels("rgb565-padded-odd-mips", red, green, blue, red))
        return false;

    // Odd BC base dimensions and tiny 3x2/1x1 levels still occupy complete
    // blocks for DXT1, DXT3 and DXT5. Source row and level padding is removed.
    constexpr uint32_t formats[] = {0x31545844, 0x33545844, 0x35545844};
    constexpr uint16_t endpoints[] = {0xf800, 0x07e0, 0x001f};
    constexpr unsigned dimensions[] = {7, 3, 1};
    constexpr const char *cpu_names[] = {"cpu-dxt1-odd-mip-lod", "cpu-dxt3-odd-mip-lod",
                                         "cpu-dxt5-odd-mip-lod"};
    constexpr const char *native_names[] = {"native-dxt1-odd-mip-lod", "native-dxt3-odd-mip-lod",
                                            "native-dxt5-odd-mip-lod"};
    for (size_t format_index = 0; format_index < 3; ++format_index) {
        const uint32_t format = formats[format_index];
        const size_t block_bytes = format_index == 0 ? 8 : 16;
        std::array<uint8_t, 128> compressed{};
        std::array<MipSource, 3> compressed_levels{};
        size_t next_offset = 0;
        for (size_t level = 0; level < 3; ++level) {
            const size_t blocks_x = (dimensions[level] + 3) / 4;
            const size_t blocks_y = (dimensions[level] + 3) / 4;
            const size_t row_bytes = blocks_x * block_bytes;
            const size_t pitch = row_bytes + (blocks_y > 1 ? 8 : 4);
            compressed_levels[level] = {next_offset, pitch};
            const size_t source_bytes = (blocks_y - 1) * pitch + row_bytes;
            for (size_t y = 0; y < blocks_y; ++y) {
                for (size_t x = 0; x < blocks_x; ++x) {
                    uint8_t *block = compressed.data() + next_offset + y * pitch + x * block_bytes;
                    if (format_index == 1)
                        std::memset(block, 0x88, 8);
                    else if (format_index == 2)
                        block[0] = block[1] = 128;
                    uint8_t *color = block + (format_index == 0 ? 0 : 8);
                    color[0] = uint8_t(endpoints[level]);
                    color[1] = uint8_t(endpoints[level] >> 8);
                }
            }
            next_offset += source_bytes + 4;
        }
        MipChain chain;
        if (!plan_mip_chain(format, 7, 5, compressed_levels.data(), 3, compressed.size(),
                            std::numeric_limits<size_t>::max(), chain) ||
            chain.rgba8_bytes != 168 || chain.packed_bytes != (format_index == 0 ? 48 : 96))
            return false;
        const uint8_t alpha = format_index == 0 ? 255 : format_index == 1 ? 136 : 128;
        const uint8_t expected[3][4] = {{255, 0, 0, alpha}, {0, 255, 0, alpha}, {0, 0, 255, alpha}};
        const size_t available_bytes =
            compressed_levels[2].offset + chain.levels[2].upload.source_bytes;
        const TextureStoreStatus cpu_status =
            format_index == 0 ? dxt_store.create(2, format, 7, 5, compressed_levels.data(), 3,
                                                 compressed.data(), available_bytes)
                              : dxt_store.update(2, format, 7, 5, compressed_levels.data(), 3,
                                                 compressed.data(), available_bytes);
        if (cpu_status != TextureStoreStatus::ok)
            return false;
        bind_both(dxt_store.find(2)->object);
        draw(1);
        if (!pixels(cpu_names[format_index], expected[0], expected[1], expected[2], expected[0]))
            return false;

        const bool s3tc = SDL_GL_ExtensionSupported("GL_EXT_texture_compression_s3tc");
        const bool native = s3tc || SDL_GL_ExtensionSupported(
                                        format_index == 0   ? "GL_EXT_texture_compression_dxt1"
                                        : format_index == 1 ? "GL_ANGLE_texture_compression_dxt3"
                                                            : "GL_ANGLE_texture_compression_dxt5");
        if (native) {
            const TextureStoreStatus native_status =
                native_dxt_store.find(3)
                    ? native_dxt_store.update(3, format, 7, 5, compressed_levels.data(), 3,
                                              compressed.data(), available_bytes)
                    : native_dxt_store.create(3, format, 7, 5, compressed_levels.data(), 3,
                                              compressed.data(), available_bytes);
            if (native_status != TextureStoreStatus::ok)
                return false;
            bind_both(native_dxt_store.find(3)->object);
            draw(1);
            if (!pixels(native_names[format_index], expected[0], expected[1], expected[2],
                        expected[0]))
                return false;
        } else {
            LOG("SKIP native DXT%u mipchain unsupported; CPU chain tested\n", format_index == 0 ? 1u
                                                                              : format_index == 1
                                                                                  ? 3u
                                                                                  : 5u);
        }
    }
    return true;
}
