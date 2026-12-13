#pragma once

// Included by main.cpp after its GL entrypoint loader, shader and pixel
// helpers. This fixture owns distinct objects and shares only the test FBO.
struct ResourceFixture {
    GLuint vao = 0, buffers[3]{}, textures[3]{}, samplers[2]{};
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
        pDeleteTextures(3, textures);
        pDeleteBuffers(3, buffers);
        if (vao) pDeleteVertexArrays(1, &vao);
        if (program) pDeleteProgram(program);
        if (vs) pDeleteShader(vs);
        if (fs) pDeleteShader(fs);
    }
};

struct SamplerGl {
    decltype(pSamplerParameteri) SamplerParameteri = pSamplerParameteri;
    decltype(pSamplerParameterf) SamplerParameterf = pSamplerParameterf;
    decltype(pSamplerParameterfv) SamplerParameterfv = pSamplerParameterfv;
};

static bool exercise_resource_fixture() {
    using namespace d3d9_gl;
    ResourceFixture r;
    GLint units = 0;
    pGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    if (units < 2) {
        LOG("FAIL resource fixture requires two fragment texture units\n");
        return false;
    }
    const char *vertex = R"GLSL(#version 330 core
layout(location=0) in vec2 position;
layout(location=1) in vec2 offset;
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
    const float positions[] = {99,99, -0.3f,-0.3f, 0.3f,-0.3f, 0.3f,0.3f, -0.3f,0.3f};
    const uint16_t indices[] = {99,4,5,6,4,6,7};
    struct Instance { float x,y; uint8_t bgra[4]; };
    struct InstanceData { uint32_t prefix; Instance items[2]; };
    static_assert(sizeof(Instance) == 12 && offsetof(Instance, bgra) == 8 &&
                  offsetof(InstanceData, items) == 4, "fixture vertex layout");
    const InstanceData instances = {0, {{-0.5f,0,{16,32,64,128}}, {0.5f,0,{192,64,16,255}}}};
    const VertexElement elements[] = {{0,0,1,0,0,0}, {1,0,1,0,5,0},
                                      {1,8,4,0,10,0}, {0xff,0,17,0,0,0}};
    std::array<Stream,16> streams{};
    streams[0] = {sizeof positions,8,8,0x40000004,true};
    streams[1] = {sizeof instances,4,12,0x80000002,true};
    PrimitivePlan primitive;
    IndexRange range;
    VertexPlan plan;
    constexpr int base = -4;
    if (!primitive_plan(4,2,primitive) ||
        !indexed_range(reinterpret_cast<const uint8_t *>(indices), sizeof indices,
                       101,1,primitive.count,base,4,4,range) ||
        !vertex_plan(elements,4,streams,true,range.first,range.last,plan) ||
        plan.count != 3 || plan.instances != 4) {
        LOG("FAIL resource fixture draw plan\n");
        return false;
    }
    LOG("resource draw count=%u base=%d index_offset=%zu instances=%u divisor=%u\n",
        primitive.count, base, range.byte_offset, plan.instances, plan.attributes[2].divisor);
    pGenVertexArrays(1,&r.vao);
    pBindVertexArray(r.vao);
    pGenBuffers(3,r.buffers);
    if (!r.vao || !r.buffers[0] || !r.buffers[1] || !r.buffers[2])
        return false;
    pBindBuffer(GL_ARRAY_BUFFER,r.buffers[0]);
    pBufferData(GL_ARRAY_BUFFER,sizeof positions,positions,GL_STATIC_DRAW);
    pBindBuffer(GL_ARRAY_BUFFER,r.buffers[1]);
    pBufferData(GL_ARRAY_BUFFER,sizeof instances,&instances,GL_STATIC_DRAW);
    pBindBuffer(GL_ELEMENT_ARRAY_BUFFER,r.buffers[2]);
    pBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof indices,indices,GL_STATIC_DRAW);
    for (size_t i = 0; i < plan.count; ++i) {
        const Attribute &a = plan.attributes[i];
        // Fixture's explicit shader semantic binding, not a general D3D
        // shader declaration translator.
        GLuint location = a.usage == 0 ? 0 : a.usage == 5 ? 1 : 2;
        pBindBuffer(GL_ARRAY_BUFFER,r.buffers[a.stream]);
        pEnableVertexAttribArray(location);
        pVertexAttribPointer(location,a.format.components,a.format.gl_type,
                             a.format.normalized,GLsizei(a.stride),
                             reinterpret_cast<const void *>(a.offset));
        pVertexAttribDivisor(location,a.divisor);
    }
    RenderState state(false);
    if (!state.set(22,1))
        return false;
    StateGl gl;
    apply_draw_state(gl,state.plan(false));
    pDisable(GL_PRIMITIVE_RESTART);
    const auto draw = [&](int m) {
        pUniform1i(mode,m);
        pClearColor(0,0,0,1);
        pClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        pDrawElementsInstancedBaseVertex(primitive.mode,GLsizei(primitive.count),range.gl_type,
                                         reinterpret_cast<const void *>(range.byte_offset),
                                         GLsizei(plan.instances),base);
    };
    const auto pixels = [&](const char *name, const uint8_t *a, const uint8_t *b,
                            const uint8_t *c, const uint8_t *d) {
        bool ok = pixel_is(16,8,a);
        ok &= pixel_is(16,24,b);
        ok &= pixel_is(48,8,c);
        ok &= pixel_is(48,24,d);
        const GLenum error = pGetError();
        LOG("%s resource_fixture %s gl_error=0x%x\n",
            ok && error == GL_NO_ERROR ? "PASS" : "FAIL",name,unsigned(error));
        return ok && error == GL_NO_ERROR;
    };

    SamplerCaps caps;
    caps.anisotropy = SDL_GL_ExtensionSupported("GL_EXT_texture_filter_anisotropic") ||
                      SDL_GL_ExtensionSupported("GL_ARB_texture_filter_anisotropic");
    // Capability logging is not a mirror-once/anisotropy pixel test.
    caps.mirror_once = SDL_GL_ExtensionSupported("GL_ARB_texture_mirror_clamp_to_edge") ||
                       SDL_GL_ExtensionSupported("GL_EXT_texture_mirror_clamp");
    GLint major = 0, minor = 0;
    pGetIntegerv(GL_MAJOR_VERSION,&major);
    pGetIntegerv(GL_MINOR_VERSION,&minor);
    caps.mirror_once |= major > 4 || (major == 4 && minor >= 4);
    pGetFloatv(GL_MAX_TEXTURE_LOD_BIAS,&caps.max_lod_bias);
    if (caps.anisotropy)
        pGetFloatv(0x84ff,&caps.max_anisotropy);
    LOG("sampler_caps mirror_once=%d anisotropy=%d max_aniso=%.2f max_lod_bias=%.2f\n",
        int(caps.mirror_once),int(caps.anisotropy),caps.max_anisotropy,caps.max_lod_bias);
    SamplerState repeat, border;
    SamplerPlan a,b;
    if (!repeat.set(7,1) || !border.set(7,1) || !border.set(1,4) ||
        !border.set(4,0xffff00ff) ||
        repeat.plan(caps,{3,false},a) != SamplerResult::ok ||
        border.plan(caps,{3,false},b) != SamplerResult::ok ||
        a.first_level != 0 || b.first_level != 0 || a.level_count != 3 || b.level_count != 3)
        return false;
    pGenSamplers(2,r.samplers);
    if (!r.samplers[0] || !r.samplers[1])
        return false;
    SamplerGl sampler_gl;
    apply_sampler_state(sampler_gl,r.samplers[0],a);
    apply_sampler_state(sampler_gl,r.samplers[1],b);
    pBindSampler(0,r.samplers[0]);
    pBindSampler(1,r.samplers[1]);

    pGenTextures(3,r.textures);
    if (!r.textures[0] || !r.textures[1] || !r.textures[2])
        return false;
    const auto bind_chain = [&](GLuint texture) {
        // Each independently owned resource exposes its entire chain.
        // No per-sampler texture-level mutation.
        pActiveTexture(GL_TEXTURE0);
        pBindTexture(GL_TEXTURE_2D,texture);
        pTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_BASE_LEVEL,0);
        pTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,2);
    };
    const auto bind_both = [&](GLuint texture) {
        pActiveTexture(GL_TEXTURE1);
        pBindTexture(GL_TEXTURE_2D,texture);
        pActiveTexture(GL_TEXTURE0);
        pBindTexture(GL_TEXTURE_2D,texture);
    };
    const uint8_t red[] = {255,0,0,255}, green[] = {0,255,0,255},
                  blue[] = {0,0,255,255}, magenta[] = {255,0,255,255};
    const uint8_t left[] = {64,32,16,128}, right[] = {16,64,192,255};

    uint8_t bgra[108]{}, packed[84]{};
    const MipSource source[] = {{0,20},{80,12},{104,4}};
    const uint8_t texels[][4] = {{0,0,255,255},{0,255,0,255},{255,0,0,255}};
    for (unsigned level = 0; level < 3; ++level) {
        unsigned dim = 4 >> level;
        for (unsigned y = 0; y < dim; ++y)
            for (unsigned x = 0; x < dim; ++x)
                memcpy(bgra + source[level].offset + y*source[level].pitch + x*4,texels[level],4);
    }
    MipChain chain;
    if (!pack_mip_chain(21,4,4,source,3,bgra,sizeof bgra,packed,sizeof packed,chain) ||
        chain.packed_bytes != sizeof packed)
        return false;
    bind_chain(r.textures[0]);
    for (size_t i = 0; i < chain.count; ++i) {
        const auto &m = chain.levels[i];
        pTexImage2D(GL_TEXTURE_2D,GLint(i),GLint(m.upload.internal_format),
                    GLsizei(m.width),GLsizei(m.height),0,m.upload.external_format,
                    m.upload.type,packed + m.packed_offset);
    }
    bind_both(r.textures[0]);
    draw(0);
    if (!pixels("signed-base-divisor2-bgra",left,left,right,right))
        return false;
    draw(1);
    if (!pixels("bgra-mip-lod",red,green,blue,red))
        return false;
    draw(2);
    if (!pixels("independent-repeat-border-samplers",green,magenta,green,magenta))
        return false;

    // Odd BC1 base dimensions and the tiny 3x2/1x1 levels still occupy
    // complete blocks. Padding in the source is removed by the mip planner.
    uint8_t bc[68]{}, bc_packed[48]{};
    const MipSource bc_source[] = {{0,24},{44,12},{60,8}};
    const uint16_t endpoint[] = {0xf800,0x07e0,0x001f};
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned blocks = i == 0 ? 2 : 1;
        for (unsigned y = 0; y < blocks; ++y)
            for (unsigned x = 0; x < blocks; ++x) {
                uint8_t *block = bc + bc_source[i].offset + y*bc_source[i].pitch + x*8;
                block[0] = uint8_t(endpoint[i]);
                block[1] = uint8_t(endpoint[i] >> 8);
            }
    }
    constexpr uint32_t dxt1 = 0x31545844;
    if (!pack_mip_chain(dxt1,7,5,bc_source,3,bc,sizeof bc,bc_packed,sizeof bc_packed,chain) ||
        chain.packed_bytes != sizeof bc_packed || chain.rgba8_bytes != 168)
        return false;
    bind_chain(r.textures[1]);
    uint8_t decoded[140]{};
    for (size_t i = 0; i < chain.count; ++i) {
        const auto &m = chain.levels[i];
        if (!decode_dxt_rgba(dxt1,m.width,m.height,m.upload.row_bytes,
                            bc_packed + m.packed_offset,m.upload.tight_bytes,
                            decoded,sizeof decoded))
            return false;
        pTexImage2D(GL_TEXTURE_2D,GLint(i),GL_RGBA8,GLsizei(m.width),GLsizei(m.height),
                    0,GL_RGBA,GL_UNSIGNED_BYTE,decoded);
    }
    bind_both(r.textures[1]);
    draw(1);
    if (!pixels("cpu-bc1-odd-mip-lod",red,green,blue,red))
        return false;

    if (SDL_GL_ExtensionSupported("GL_EXT_texture_compression_s3tc") ||
        SDL_GL_ExtensionSupported("GL_EXT_texture_compression_dxt1")) {
        bind_chain(r.textures[2]);
        for (size_t i = 0; i < chain.count; ++i) {
            const auto &m = chain.levels[i];
            pCompressedTexImage2D(GL_TEXTURE_2D,GLint(i),m.upload.internal_format,
                                  GLsizei(m.width),GLsizei(m.height),0,
                                  GLsizei(m.upload.tight_bytes),bc_packed + m.packed_offset);
        }
        bind_both(r.textures[2]);
        draw(1);
        if (!pixels("native-bc1-odd-mip-lod",red,green,blue,red))
            return false;
    } else {
        LOG("SKIP native BC1 mipchain unsupported; CPU chain tested\n");
    }
    return true;
}
