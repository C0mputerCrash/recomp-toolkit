#include "../native_device.h"
#include "../bound_geometry.h"
#include "../live_sampler_bindings.h"
#include "../native_render_target.h"
#include "../uniform_buffers.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>

using namespace d3d9_gl;

void buffer_snapshots_are_immutable_and_bounded() {
    CpuShadowResources resources;
    NativeResourceDescriptor descriptor;
    descriptor.kind = NativeResourceKind::vertex_buffer;
    descriptor.byte_size = 16;
    assert(resources.create(1, descriptor));
    const std::array<std::uint8_t, 4> first{1, 2, 3, 4};
    assert(resources.update_buffer(1, 4, first.data(), first.size()));
    const auto old = resources.buffer_snapshot(1);
    assert(old && old.generation == 2 && old.bytes->size() == 16);
    assert((*old.bytes)[3] == 0 && (*old.bytes)[4] == 1 && (*old.bytes)[7] == 4);
    const std::array<std::uint8_t, 2> next{8, 9};
    assert(resources.update_buffer(1, 5, next.data(), next.size()));
    const auto current = resources.buffer_snapshot(1);
    assert(current.generation == 3 && (*current.bytes)[5] == 8 && (*current.bytes)[6] == 9);
    assert((*old.bytes)[5] == 2 && (*old.bytes)[6] == 3);
    assert(!resources.update_buffer(1, 15, next.data(), next.size()));
    assert(!resources.update_buffer(9, 0, next.data(), next.size()));
    assert(resources.update_buffer(1, 16, nullptr, 0));
    assert(!resources.create(1, descriptor));
}

void texture_subresources_keep_versions_and_validate_layouts() {
    CpuShadowResources resources;
    NativeResourceDescriptor descriptor;
    descriptor.kind = NativeResourceKind::texture_2d;
    descriptor.width = 4;
    descriptor.height = 4;
    descriptor.depth = 1;
    descriptor.levels = 3;
    descriptor.format = 21;
    assert(resources.create(2, descriptor));
    std::array<std::uint8_t, 64> pixels{};
    pixels[0] = 17;
    NativeSubresourceDescriptor level0{0, 0, 4, 4, 1, 16, 64};
    assert(resources.write_subresource(2, level0, pixels.data(), pixels.size()));
    const auto previous = resources.texture_snapshot(2, 0, 0);
    assert(previous && previous.generation == 2 && previous.resource.format == 21);
    assert((*previous.bytes)[0] == 17);
    pixels[0] = 29;
    assert(resources.write_subresource(2, level0, pixels.data(), pixels.size()));
    const auto current = resources.texture_snapshot(2, 0, 0);
    assert(current.generation == 3 && (*current.bytes)[0] == 29 && (*previous.bytes)[0] == 17);
    NativeSubresourceDescriptor invalid_level{0, 1, 4, 4, 1, 16, 64};
    assert(!resources.write_subresource(2, invalid_level, pixels.data(), pixels.size()));
    NativeSubresourceDescriptor short_pitch{0, 0, 4, 4, 1, 16, 63};
    assert(!resources.write_subresource(2, short_pitch, pixels.data(), pixels.size()));
    assert(!resources.texture_snapshot(2, 0, 2));

    const NativeD3d9ResourceView view(resources, 2);
    const auto texture = view.texture_descriptor();
    assert(texture.status.code == NativeStatusCode::Ok);
    assert(texture.descriptor.resource_type == 3 && texture.descriptor.width == 4 &&
           texture.descriptor.levels == 3 && texture.descriptor.format == 21);
    const auto mip = view.texture_level_descriptor(0, 1);
    assert(mip.status.code == NativeStatusCode::Ok && mip.descriptor.width == 2 &&
           mip.descriptor.height == 2 && mip.descriptor.levels == 3);
    const auto cpu_mip = view.cpu_texture_snapshot_face_level(0, 0);
    assert(cpu_mip.status.code == NativeStatusCode::Ok && cpu_mip.pitch == 16 &&
           cpu_mip.size == 64 && cpu_mip.generation == current.generation);
    const auto level_bytes = view.level_bytes(0, 0);
    assert(level_bytes.size() == 64 && level_bytes.data()[0] == 29);
    assert(view.cpu_texture_snapshot_face_level(0, 1).status.code == NativeStatusCode::Invalid);
}

void cube_and_volume_views_are_addressed_explicitly() {
    CpuShadowResources resources;
    NativeResourceDescriptor cube;
    cube.kind = NativeResourceKind::cube;
    cube.width = cube.height = 2;
    cube.depth = 1;
    cube.levels = 1;
    assert(resources.create(3, cube));
    std::array<std::uint8_t, 16> face{};
    NativeSubresourceDescriptor face_desc{5, 0, 2, 2, 1, 8, 16};
    assert(resources.write_subresource(3, face_desc, face.data(), face.size()));
    assert(resources.texture_snapshot(3, 5, 0));
    face_desc.face = 6;
    assert(!resources.write_subresource(3, face_desc, face.data(), face.size()));

    NativeResourceDescriptor volume;
    volume.kind = NativeResourceKind::volume;
    volume.width = 2;
    volume.height = 2;
    volume.depth = 2;
    volume.levels = 1;
    assert(resources.create(4, volume));
    std::array<std::uint8_t, 32> slices{};
    NativeSubresourceDescriptor volume_desc{0, 0, 2, 2, 2, 8, 16};
    assert(resources.write_subresource(4, volume_desc, slices.data(), slices.size()));
    assert(resources.texture_snapshot(4, 0, 0));
    volume_desc.depth = 1;
    assert(!resources.write_subresource(4, volume_desc, slices.data(), 16));
}

void device_state_starts_with_d3d9_defaults() {
    NativeDeviceState state;
    std::uint32_t value = 0;
    assert(state.get_render_state(7, value) && value == 0);
    assert(state.get_render_state(14, value) && value == 1);
    assert(state.get_render_state(37, value));
    float blend_factor = 0.0f;
    std::memcpy(&blend_factor, &value, sizeof(value));
    assert(blend_factor == 1.0f);
    assert(!state.get_render_state(6, value));

    assert(state.get_sampler_state(0, 1, value) && value == 1);
    assert(state.get_sampler_state(0, 8, value) && value == 0);
    assert(state.get_sampler_state(15, 13, value) && value == 256);
    assert(!state.get_sampler_state(0, 0, value));
    assert(state.get_texture_stage_state(0, 1, value) && value == 4);
    assert(state.get_texture_stage_state(1, 1, value) && value == 1);
    assert(state.get_texture_stage_state(7, 11, value) && value == 7);
    assert(!state.get_texture_stage_state(0, 0, value));

    std::array<float, 16> transform{};
    assert(state.get_transform(2, transform));
    assert(transform[0] == 1.0f && transform[5] == 1.0f && transform[10] == 1.0f &&
           transform[15] == 1.0f);
    assert(state.get_transform(256, transform));
    assert(!state.get_transform(24, transform));

    assert(state.set_target_size(640, 480));
    assert(!state.set_target_size(0, 480));
    assert(state.get_viewport().width == 640 && state.get_viewport().height == 480);
    assert(state.get_scissor().right == 640 && state.get_scissor().bottom == 480);
    assert(state.set_viewport({4, 5, 320, 240, 0.25f, 0.75f}));
    assert(state.set_target_size(800, 600));
    assert(state.get_viewport().x == 4 && state.get_viewport().width == 320);
    assert(state.get_scissor().right == 800 && state.get_scissor().bottom == 600);
    assert(state.set_scissor({8, 9, 300, 200}));
    assert(state.set_target_size(1024, 768));
    assert(state.get_scissor().right == 300 && state.get_scissor().bottom == 200);

    NativeD3d9Device device;
    assert(device.state().set_target_size(640, 480));
    assert(device.create_state_block(1));
    assert(device.state().set_viewport({4, 5, 320, 240, 0.25f, 0.75f}));
    assert(device.apply_state_block(1));
    assert(device.state().get_viewport().width == 640);
    assert(device.state().set_target_size(800, 600));
    assert(device.state().get_viewport().width == 640);
}

void native_state_blocks_select_categories_and_record_changes() {
    NativeD3d9Device device;
    auto &state = device.state();
    std::uint32_t value = 0;
    assert(state.set_render_state(7, 1));
    assert(state.set_render_state(22, 2));
    assert(state.set_sampler_state(0, 1, 2));
    assert(state.set_texture(0, 41));
    const std::array<float, 4> vs_initial{1, 2, 3, 4};
    const std::array<float, 4> ps_initial{5, 6, 7, 8};
    assert(state.set_float_constants(false, 0, vs_initial.data(), 1));
    assert(state.set_float_constants(true, 0, ps_initial.data(), 1));

    assert(device.create_state_block(10, 2));
    assert(state.set_render_state(7, 2));
    assert(state.set_render_state(22, 1));
    assert(state.set_sampler_state(0, 1, 4));
    assert(state.set_texture(0, 99));
    const std::array<float, 4> vs_changed{9, 10, 11, 12};
    const std::array<float, 4> ps_changed{13, 14, 15, 16};
    assert(state.set_float_constants(false, 0, vs_changed.data(), 1));
    assert(state.set_float_constants(true, 0, ps_changed.data(), 1));
    assert(device.apply_state_block(10));
    assert(state.get_render_state(7, value) && value == 1);
    assert(state.get_render_state(22, value) && value == 1);
    assert(state.get_sampler_state(0, 1, value) && value == 2);
    assert(state.get_texture(0, value) && value == 41);
    std::array<float, 4> constants{};
    assert(state.get_float_constants(false, 0, constants.data(), 1) && constants[0] == 9);
    assert(state.get_float_constants(true, 0, constants.data(), 1) && constants[0] == 5);

    assert(!device.create_state_block(9, 0));
    assert(device.create_state_block(11, 3));
    assert(state.set_render_state(7, 0));
    assert(state.set_render_state(22, 3));
    assert(device.apply_state_block(11));
    assert(state.get_render_state(7, value) && value == 0);
    assert(state.get_render_state(22, value) && value == 1);

    assert(device.begin_state_block());
    assert(!device.create_state_block(13, 1));
    assert(!device.capture_state_block(10));
    assert(!device.apply_state_block(10));
    assert(state.set_render_state(7, 2));
    assert(state.set_render_state(22, 2));
    assert(state.get_render_state(7, value) && value == 0);
    assert(state.get_render_state(22, value) && value == 1);
    assert(device.end_state_block(12));
    assert(state.set_render_state(7, 1));
    assert(state.set_render_state(22, 3));
    assert(device.apply_state_block(12));
    assert(state.get_render_state(7, value) && value == 2);
    assert(state.get_render_state(22, value) && value == 2);

    assert(state.set_render_state(7, 0));
    assert(state.set_render_state(22, 1));
    assert(device.capture_state_block(12));
    assert(state.set_render_state(7, 1));
    assert(state.set_render_state(22, 3));
    assert(device.apply_state_block(12));
    assert(state.get_render_state(7, value) && value == 0);
    assert(state.get_render_state(22, value) && value == 1);
}

void device_state_tracks_bindings_constants_and_state_blocks() {
    NativeD3d9Device device;
    auto &state = device.state();
    assert(state.set_render_state(7, 1));
    assert(state.set_sampler_state(3, 6, 2));
    assert(state.set_texture_stage_state(2, 1, 4));
    assert(state.set_texture(3, 71));
    assert(state.set_render_target(0, {101, 100, 2, 1, false}));
    assert(state.set_depth_stencil({102, 100, 0, 0, false}));
    assert(state.set_viewport({1, 2, 640, 480, 0.1f, 0.9f}));
    assert(!state.set_viewport({0, 0, 0, 480, 0.0f, 1.0f}));
    // The D3D9 reference accepts any finite depth endpoints, including a reversed range.
    assert(state.set_viewport({0, 0, 640, 480, 0.9f, 0.1f}));
    assert(state.set_scissor({2, 3, 500, 400}));
    assert(!state.set_scissor({2, 3, 1, 4}));
    std::array<float, 17> material{};
    material[0] = 0.25f;
    material[16] = 0.75f;
    assert(state.set_material(material.data(), material.size()));
    assert(state.get_material() == material);
    assert(!state.set_material(material.data(), 16));
    std::array<float, 25> light_values{};
    light_values[20] = 0.5f;
    assert(state.set_light(4, 1, light_values.data(), light_values.size()));
    NativeLight light;
    assert(state.get_light(4, light) && light.type == 1 && light.values == light_values);
    assert(!state.set_light(5, 1, nullptr, light_values.size()));
    assert(!state.set_light(5, 1, light_values.data(), 24));
    assert(!state.set_light(5, 7, light_values.data(), light_values.size()));
    assert(state.set_light(5, 1, light_values.data(), light_values.size()));
    for (std::uint32_t index = 0; index < 8; ++index)
        assert(state.set_light_enable(index, true));
    assert(!state.set_light_enable(8, true));
    bool light_enabled = false;
    assert(state.get_light_enable(0, light_enabled) && light_enabled);
    assert(!state.get_light_enable(50, light_enabled));
    std::array<float, 4> clip{1.0f, 0.0f, -1.0f, 0.5f};
    assert(state.set_clip_plane(5, clip.data(), clip.size()));
    std::array<float, 4> clip_out{};
    assert(state.get_clip_plane(5, clip_out) && clip_out == clip);
    const std::array<float, 4> zero_clip{};
    assert(state.get_clip_plane(4, clip_out) && clip_out == zero_clip);
    assert(!state.set_clip_plane(6, clip.data(), clip.size()));
    assert(!state.get_clip_plane(6, clip_out));
    assert(state.set_stream_source(1, {55, 12, 32, 1}));
    NativeDeviceState stream_validation;
    assert(!stream_validation.set_stream_source(1, {55, 12, 0x10000, 1}));
    assert(!stream_validation.set_stream_source(0, {55, 12, 32, 0}));
    assert(!stream_validation.set_stream_source(1, {55, 12, 32, 0x40000002u}));
    assert(!stream_validation.set_stream_source(0, {55, 12, 32, 0x80000001u}));
    assert(!stream_validation.set_stream_source(1, {55, 12, 32, 3}));
    assert(stream_validation.set_stream_source(0, {55, 12, 32, 0x40000002u}));
    assert(stream_validation.set_stream_source(1, {55, 12, 32, 0x80000001u}));
    assert(state.set_indices(56));
    const std::array<NativeVertexElement, 2> elements{{{0, 0, 2, 0, 0, 0}, {0, 12, 2, 0, 3, 0}}};
    std::uint32_t declaration = 0;
    assert(state.create_vertex_declaration(elements.data(), elements.size(), declaration));
    assert(declaration != 0 && state.set_fvf_declaration(declaration, 0x112));
    constexpr std::uint32_t guest_declaration = 0x80001234;
    assert(state.register_vertex_declaration(guest_declaration, elements.data(), elements.size()));
    assert(state.set_fvf_declaration(guest_declaration, 0));
    std::vector<NativeVertexElement> declaration_elements;
    assert(state.vertex_declaration(declaration, declaration_elements));
    assert(declaration_elements.size() == elements.size());
    assert(declaration_elements[1].offset == elements[1].offset &&
           declaration_elements[1].usage == elements[1].usage);
    assert(state.vertex_declaration(guest_declaration, declaration_elements));
    assert(declaration_elements.size() == elements.size());
    assert(declaration_elements[0].stream == elements[0].stream &&
           declaration_elements[1].usage_index == elements[1].usage_index);
    assert(state.set_fvf_declaration(declaration, 0x112));
    assert(state.get_declaration() == declaration && state.get_fvf() == 0x112);
    std::array<float, 16> transform{};
    transform[0] = transform[5] = transform[10] = transform[15] = 1.0f;
    assert(state.set_transform(2, transform.data(), transform.size()));
    std::array<float, 8> floats{1, 2, 3, 4, 5, 6, 7, 8};
    assert(state.set_float_constants(false, 4, floats.data(), 2));
    std::array<std::int32_t, 4> ints{9, 10, 11, 12};
    assert(state.set_int_constants(true, 1, ints.data(), 1));
    std::array<std::uint32_t, 2> bools{1, 0};
    assert(state.set_bool_constants(false, 3, bools.data(), bools.size()));
    std::uint32_t state_value = 0;
    assert(state.get_sampler_state(3, 6, state_value) && state_value == 2);
    assert(state.get_texture_stage_state(2, 1, state_value) && state_value == 4);
    assert(state.get_texture(3, state_value) && state_value == 71);
    NativeTargetBinding target;
    assert(state.get_render_target(0, target) && target.view == 101 && target.resource == 100);
    assert(state.get_depth_stencil().view == 102);
    assert(state.get_viewport().width == 640 && state.get_viewport().height == 480);
    assert(state.get_scissor().right == 500 && state.get_scissor().bottom == 400);
    NativeStreamBinding stream;
    assert(state.get_stream_source(1, stream) && stream.resource == 55 && stream.stride == 32);
    assert(state.get_indices() == 56 && state.get_declaration() == declaration);
    std::array<float, 8> floats_out{};
    assert(state.get_float_constants(false, 4, floats_out.data(), 2));
    assert(floats_out == floats);
    std::array<std::int32_t, 4> ints_out{};
    assert(state.get_int_constants(true, 1, ints_out.data(), 1) && ints_out == ints);
    std::array<std::uint32_t, 2> bools_out{};
    assert(state.get_bool_constants(false, 3, bools_out.data(), bools.size()) &&
           bools_out == bools);
    constexpr std::uint32_t parameter = 0x80000000u;
    constexpr std::uint32_t identity = 0x00e40000u;
    const auto dst = [=](std::uint32_t type, std::uint32_t index) {
        return parameter | index | ((type & 7u) << 28) | ((type & 0x18u) << 8) | (15u << 16);
    };
    const auto src = [=](std::uint32_t type, std::uint32_t index) {
        return parameter | index | ((type & 7u) << 28) | ((type & 0x18u) << 8) | identity;
    };
    const std::array<std::uint32_t, 8> bytecode{0xfffe0200u, (2u << 24) | 31u, 0,
                                                dst(1, 0),   (2u << 24) | 1u,  dst(4, 0),
                                                src(1, 0),   0x0000ffffu};
    assert(state.set_shader(false, 300, bytecode.data(), bytecode.size()));
    const std::array<std::uint32_t, 1> invalid_bytecode{0xffffffffu};
    assert(!state.set_shader(false, 301, invalid_bytecode.data(), invalid_bytecode.size()));
    assert(state.bind_shader(false, 300));
    assert(state.get_shader(false) == 300 && state.get_shader(true) == 0);
    assert(!state.bind_shader(true, 300));
    std::vector<std::uint32_t> copied;
    assert(state.shader_bytecode(false, copied) && copied.size() == bytecode.size());
    std::uint32_t render_state = 0;
    assert(state.get_render_state(7, render_state) && render_state == 1);
    assert(!state.get_render_state(6, render_state));
    const auto draw_view = device.draw_view();
    const auto viewport_view = draw_view.viewport();
    assert(viewport_view.status.code == NativeStatusCode::Ok &&
           viewport_view.viewport.width == 640 && viewport_view.viewport.height == 480);
    const auto render_view = draw_view.render_state(7);
    assert(render_view.status.code == NativeStatusCode::Ok && render_view.value == 1);
    const auto sampler_view = draw_view.sampler_state(3, 8);
    assert(sampler_view.status.code == NativeStatusCode::Ok && sampler_view.value == 0);
    const auto texture_view = draw_view.texture(3);
    assert(texture_view.status.code == NativeStatusCode::Ok && texture_view.value == 71);
    const auto float_view = draw_view.shader_constants_f(false, 4, 2);
    assert(float_view.status.code == NativeStatusCode::Ok && float_view.values.size() == 8 &&
           float_view.values[0] == 1 && float_view.values[7] == 8);
    const auto int_view = draw_view.shader_constants_i(true, 1, 1);
    assert(int_view.status.code == NativeStatusCode::Ok && int_view.values.size() == 4 &&
           int_view.values[3] == 12);
    const auto bool_view = draw_view.shader_constants_b(false, 3, 2);
    assert(bool_view.status.code == NativeStatusCode::Ok && bool_view.values.size() == 2 &&
           bool_view.values[0] == 1 && bool_view.values[1] == 0);
    assert(!state.set_render_state(256, 1));
    assert(!state.set_render_state(6, 0));
    assert(!state.set_render_state(7, 3));
    assert(!state.set_sampler_state(16, 0, 0));
    assert(!state.set_sampler_state(0, 5, 4));
    assert(!state.set_texture_stage_state(8, 0, 0));
    assert(!state.set_texture_stage_state(0, 2, 7));
    assert(!state.set_stream_source(16, {}));
    assert(!state.set_transform(2, transform.data(), 15));
    assert(!state.set_transform(4, transform.data(), transform.size()));

    const auto saved_revision = state.revision();
    assert(device.create_state_block(1));
    assert(device.state().set_render_state(7, 2));
    assert(device.state().set_texture(3, 99));
    const std::array<float, 17> changed_material{};
    assert(device.state().set_material(changed_material.data(), changed_material.size()));
    assert(device.apply_state_block(1));
    assert(device.state().revision() > saved_revision);
    assert(device.state().get_render_state(7, render_state) && render_state == 1);
    assert(device.state().snapshot().textures[3] == 71);
    assert(device.state().snapshot().render_targets[0].view == 101);
    assert(device.state().snapshot().vertex_shader == 300);
    assert(device.state().snapshot().vertex_float_constants[16] == 1.0f);
    assert(device.state().get_material() == material);
    assert(device.capture_state_block(1));
    assert(device.destroy_state_block(1) && device.state_block_count() == 0);
    assert(!device.apply_state_block(1));
    assert(state.destroy_vertex_declaration(declaration));
    assert(!state.vertex_declaration(declaration, declaration_elements));
    assert(state.destroy_shader(false, 300));
    assert(state.snapshot().vertex_shader == 0);
    assert(!state.shader_bytecode(false, copied));
}

void native_resource_and_state_views_feed_bound_geometry() {
    NativeD3d9Device device;
    NativeResourceDescriptor vertex_descriptor;
    vertex_descriptor.kind = NativeResourceKind::vertex_buffer;
    vertex_descriptor.byte_size = 36;
    assert(device.resources().create(11, vertex_descriptor));
    std::array<std::uint8_t, 36> vertices{};
    vertices[12] = 1;
    assert(device.resources().update_buffer(11, 0, vertices.data(), vertices.size()));

    NativeResourceDescriptor index_descriptor;
    index_descriptor.kind = NativeResourceKind::index_buffer;
    index_descriptor.byte_size = 6;
    index_descriptor.format = 101;
    assert(device.resources().create(12, index_descriptor));
    const std::array<std::uint8_t, 6> indices{0, 0, 1, 0, 2, 0};
    assert(device.resources().update_buffer(12, 0, indices.data(), indices.size()));

    auto &state = device.state();
    assert(state.set_stream_source(0, {11, 0, 12, 1}));
    assert(state.set_indices(12));
    const std::array<NativeVertexElement, 2> elements{{{0, 0, 2, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}}};
    constexpr std::uint32_t guest_declaration = 0x80000012;
    assert(state.register_vertex_declaration(guest_declaration, elements.data(), elements.size()));
    assert(state.set_fvf_declaration(guest_declaration, 0));

    const auto draw_device = device.draw_view();
    auto vertex_view = device.resource_view(11);
    auto index_view = device.resource_view(12);
    const auto lookup = [&](std::uint32_t id,
                            BufferSnapshotKind expected) -> const NativeD3d9ResourceView * {
        if (id == 11 && expected == BufferSnapshotKind::vertex)
            return &vertex_view;
        if (id == 12 && expected == BufferSnapshotKind::index)
            return &index_view;
        return nullptr;
    };
    const ShaderVertexInput input{0, 0, 3};
    BoundGeometry plan;
    const auto result = prepare_bound_geometry(
        draw_device, lookup, BoundDrawRequest{4, 1, true, 0, 0, 0, 3}, &input, 1, nullptr, plan);
    assert(result.status == BoundGeometryStatus::ok);
    assert(plan.indexed && plan.index.first == 0 && plan.index.last == 2);
    assert(plan.shader.vertices.count == 1 && plan.shader.vertices.attributes[0].stride == 12);

    const auto vertex_snapshot = vertex_view.buffer_descriptor();
    const auto index_snapshot = index_view.buffer_descriptor();
    assert(vertex_snapshot.status.code == NativeStatusCode::Ok &&
           vertex_snapshot.descriptor.kind == NativeBufferKind::Vertex &&
           vertex_snapshot.descriptor.generation == 2);
    assert(index_snapshot.status.code == NativeStatusCode::Ok &&
           index_snapshot.descriptor.kind == NativeBufferKind::Index &&
           index_snapshot.descriptor.format == 101);
    assert(index_view.buffer_bytes().data()[2] == 1);
}

void native_render_target_bindings_make_backend_views() {
    CpuShadowResources resources;
    NativeResourceDescriptor color;
    color.kind = NativeResourceKind::texture_2d;
    color.width = 8;
    color.height = 4;
    color.depth = 1;
    color.levels = 4;
    color.format = 21;
    color.usage = 1;
    assert(resources.create(20, color));

    D3d9ColorView color_view;
    assert(native_color_target_view(resources, {120, 20, 0, 2, false}, color_view));
    assert(color_view.view_id == 120 && color_view.resource_id == 20 &&
           color_view.resource_type == 3 && color_view.width == 8 && color_view.height == 4 &&
           color_view.level == 2 && color_view.format == 21 && color_view.usage == 1 &&
           color_view.levels == 4);
    assert(!native_color_target_view(resources, {120, 20, 0, 4, false}, color_view));
    assert(!native_color_target_view(resources, {120, 20, 0, 0, true}, color_view));

    NativeResourceDescriptor surface;
    surface.kind = NativeResourceKind::surface;
    surface.width = 32;
    surface.height = 16;
    surface.depth = 1;
    surface.levels = 1;
    surface.format = 21;
    surface.usage = 1;
    surface.multisample_type = 4;
    assert(resources.create(23, surface));
    assert(native_color_target_view(resources, {123, 23, 0, 0, false}, color_view));
    assert(color_view.resource_type == 1 && color_view.width == 32 && color_view.height == 16 &&
           color_view.multisample == 4);

    NativeResourceDescriptor cube;
    cube.kind = NativeResourceKind::cube;
    cube.width = cube.height = 4;
    cube.depth = 1;
    cube.levels = 3;
    cube.format = 21;
    cube.usage = 1;
    assert(resources.create(21, cube));
    assert(native_color_target_view(resources, {121, 21, 5, 2, false}, color_view));
    assert(color_view.resource_type == 5 && color_view.face == 5 && color_view.level == 2 &&
           color_view.width == 4 && color_view.height == 4);
    assert(!native_color_target_view(resources, {121, 21, 6, 0, false}, color_view));

    NativeResourceDescriptor depth;
    depth.kind = NativeResourceKind::surface;
    depth.width = 640;
    depth.height = 480;
    depth.depth = 1;
    depth.levels = 1;
    depth.format = 75;
    depth.usage = 2;
    assert(resources.create(22, depth));
    D3d9DepthView depth_view;
    assert(native_depth_target_view(resources, {122, 22, 0, 0, false}, depth_view));
    assert(depth_view.view_id == 122 && depth_view.resource_id == 22 && depth_view.format == 75 &&
           depth_view.width == 640 && depth_view.height == 480 && !depth_view.texture_backed);
    NativeResourceDescriptor implicit_depth = depth;
    implicit_depth.width = 1280;
    implicit_depth.height = 720;
    assert(!native_implicit_depth_target_view(resources, 17, depth_view));
    assert(resources.create(native_implicit_depth_descriptor_id, implicit_depth));
    assert(!native_implicit_depth_target_view(resources, 0, depth_view));
    assert(native_implicit_depth_target_view(resources, 17, depth_view));
    assert(depth_view.view_id == native_implicit_depth_descriptor_id &&
           depth_view.resource_id == native_implicit_depth_descriptor_id &&
           depth_view.format == 75 && depth_view.width == 1280 && depth_view.height == 720 &&
           depth_view.external_renderbuffer == 17 && !depth_view.texture_backed);
    assert(native_depth_target_view(resources, {}, depth_view) && !depth_view.view_id &&
           !depth_view.resource_id && !depth_view.format && !depth_view.external_renderbuffer);

    resources.erase(native_implicit_depth_descriptor_id);
    implicit_depth.kind = NativeResourceKind::texture_2d;
    assert(resources.create(native_implicit_depth_descriptor_id, implicit_depth));
    assert(!native_implicit_depth_target_view(resources, 17, depth_view));
}

void native_device_views_feed_live_sampler_planner() {
    NativeD3d9Device device;
    auto &state = device.state();
    NativeResourceDescriptor descriptor;
    descriptor.kind = NativeResourceKind::texture_2d;
    descriptor.width = descriptor.height = 4;
    descriptor.levels = 3;
    descriptor.format = 21;
    descriptor.pool = 1;
    assert(device.resources().create(30, descriptor));
    assert(state.set_texture(0, 30));
    assert(state.set_texture(7, 30));
    assert(state.set_sampler_state(7, 5, 2)); // Linear MAG filter on one stage only.
    const auto draw = device.draw_view();
    const auto texture = device.resource_view(30);
    const auto lookup = [&](uint32_t id) -> const NativeD3d9ResourceView * {
        return id == 30 ? &texture : nullptr;
    };
    struct Shader {
        uint16_t sampled_stages = 0x85, bound_stages = 0x85;
        uint16_t cube_stages = 0, volume_stages = 0, depth_stages = 0;
    } shader;
    const SamplerCaps caps{false, false, 1.f, 4.f};
    LiveSamplerPlan plan;
    using S = LiveSamplerStatus;
    for (uint32_t stage = 0; stage < 16; ++stage) {
        for (uint32_t sampler = 1; sampler <= 13; ++sampler)
            assert(draw.sampler_state(stage, sampler).status.code == NativeStatusCode::Ok);
    }
    assert(draw.sampler_state(16, 1).status.code == NativeStatusCode::Invalid);
    assert(draw.sampler_state(0, 0).status.code == NativeStatusCode::Invalid);
    assert(capture_live_samplers(draw, lookup, shader, caps, plan).status == S::ok);
    assert(plan.bound == 0x81 && plan.unbound == 4 && plan.sampled == 0x85);
    assert(plan.stages[0].sampler.mag == 0x2600 && plan.stages[7].sampler.mag == 0x2601);
    assert(plan.stages[0].target == 0x0de1);
    uint32_t previous = 99;
    assert(device.resources().set_texture_lod(30, 99, previous) && previous == 0);
    assert(texture.lod().value == 2);
    assert(capture_live_samplers(draw, lookup, shader, caps, plan).status == S::unsupported_view);
    assert(device.resources().set_texture_lod(30, 0, previous) && previous == 2);
    assert(state.set_sampler_state(0, 12, 1));
    assert(capture_live_samplers(draw, lookup, shader, caps, plan).status == S::unsupported_state);
    assert(state.set_sampler_state(0, 12, 0));
    assert(capture_live_samplers(draw, lookup, shader, caps, plan).status == S::ok);
    assert(state.set_texture(7, 999));
    assert(capture_live_samplers(draw, lookup, shader, caps, plan).status == S::missing_resource);
    assert(plan.bound == 0x81); // Failure does not publish a partial plan.

    descriptor.pool = 0;
    assert(device.resources().create(31, descriptor));
    assert(device.resources().set_texture_lod(31, 2, previous) && previous == 0);
    assert(device.resource_view(31).lod().value == 0);
    assert(device.resource_view(999).lod().status.code == NativeStatusCode::Invalid);
    assert(!device.resources().set_texture_lod(999, 0, previous));
}

void native_device_state_feeds_uniform_capture() {
    NativeD3d9Device device;
    auto &state = device.state();
    assert(state.set_target_size(640, 480));
    assert(state.set_viewport({12, 24, 320, 240, 0.1f, 0.9f}));
    assert(state.set_render_state(24, 0x40));
    assert(state.set_render_state(15, 1));
    assert(state.set_render_state(25, 5));
    assert(state.set_render_state(194, 1));
    assert(state.set_sampler_state(3, 8, 0x3f800000));
    const std::array<float, 4> vs{1.0f, 2.0f, 3.0f, 4.0f};
    const std::array<float, 4> vs_high{9.0f, 10.0f, 11.0f, 12.0f};
    const std::array<float, 4> ps{5.0f, 6.0f, 7.0f, 8.0f};
    assert(state.set_float_constants(false, 0, vs.data(), 1));
    assert(state.set_float_constants(false, 300, vs_high.data(), 1));
    assert(state.set_float_constants(true, 223, ps.data(), 1));
    assert(state.set_int_constants(false, 15, std::array<int32_t, 4>{-1, 2, 3, 4}.data(), 1));
    assert(state.set_bool_constants(true, 15, std::array<uint32_t, 1>{1}.data(), 1));

    UniformSnapshot snapshot;
    assert(capture_uniforms(device.draw_view(), 480, snapshot));
    assert(snapshot.viewport_width == 320 && snapshot.viewport_height == 240);
    assert(snapshot.target_height == 480 && snapshot.alpha_test_enable == 1);
    assert(snapshot.alpha_test_ref == 0x40 && snapshot.alpha_test_func == 5);
    assert(snapshot.vs_float[0] == 1.0f && snapshot.vs_float[3] == 4.0f);
    assert(snapshot.vs_float[300 * 4] == 9.0f && snapshot.vs_float[300 * 4 + 3] == 12.0f);
    assert(snapshot.ps_float[223 * 4] == 5.0f && snapshot.ps_float[223 * 4 + 3] == 8.0f);
    assert(snapshot.vs_int[15 * 4] == 0xffffffffu && snapshot.vs_int[15 * 4 + 3] == 4);
    assert(snapshot.ps_bool[15] == 1);
    assert(snapshot.ps_params[12 + 3] == 0x3f800000u);
}

void native_state_writer_round_trips_repeated_partial_word_changes() {
    NativeDeviceState source, remote;
    NativeStateWriter writer;
    std::array<std::uint8_t, NativeStateWriter::max_bytes> record{};
    const auto synchronize = [&] {
        const auto *end = writer.write(source, source, record.data());
        assert(end <= record.data() + record.size());
        assert(remote.read_changes(record.data()) == end);
    };
    const auto check_state = [&](std::uint32_t index, std::uint32_t expected) {
        std::uint32_t source_value = 0, remote_value = 0;
        assert(source.get_render_state(index, source_value) && source_value == expected);
        assert(remote.get_render_state(index, remote_value) && remote_value == expected);
    };

    synchronize();
    assert(source.set_render_state(15, 2));
    synchronize();
    check_state(15, 2);

    assert(source.set_render_state(24, 0x40));
    synchronize();
    check_state(15, 2);
    check_state(24, 0x40);

    assert(source.set_render_state(15, 3));
    synchronize();
    check_state(15, 3);
    check_state(24, 0x40);
}

void native_resource_descriptors_follow_d3d9_create_requests() {
    const auto buffer =
        make_native_buffer_descriptor(NativeResourceKind::index_buffer, 4096, 101, 0x200u, 1);
    assert(buffer.kind == NativeResourceKind::index_buffer && buffer.byte_size == 4096 &&
           buffer.format == 101 && buffer.usage == 0x200u && buffer.pool == 1);

    const auto full_chain =
        make_native_texture_descriptor(NativeResourceKind::texture_2d, 8, 4, 1, 0, 21, 0, 0);
    assert(full_chain.kind == NativeResourceKind::texture_2d && full_chain.width == 8 &&
           full_chain.height == 4 && full_chain.depth == 1 && full_chain.levels == 4);
    const auto explicit_chain =
        make_native_texture_descriptor(NativeResourceKind::cube, 8, 8, 1, 2, 21, 0, 0);
    assert(explicit_chain.kind == NativeResourceKind::cube && explicit_chain.levels == 2);
    const auto autogen = make_native_texture_descriptor(NativeResourceKind::texture_2d, 64, 32, 1,
                                                        0, 21, native_usage_autogen_mipmaps, 0);
    assert(autogen.levels == 1);
    const auto depth_stencil = make_native_texture_descriptor(
        NativeResourceKind::texture_2d, 64, 32, 1, 0, 75, native_usage_depth_stencil, 0);
    assert(depth_stencil.levels == 1);
    const auto volume =
        make_native_texture_descriptor(NativeResourceKind::volume, 8, 4, 2, 0, 21, 0, 0);
    assert(volume.depth == 2 && volume.levels == 4);

    const auto surface = make_native_surface_descriptor(640, 480, 21, 1, 0, 4);
    assert(surface.kind == NativeResourceKind::surface && surface.width == 640 &&
           surface.height == 480 && surface.depth == 1 && surface.levels == 1 &&
           surface.multisample_type == 4);
    CpuShadowResources resources;
    assert(resources.create(9, surface));
    const auto surface_view = NativeD3d9ResourceView(resources, 9).texture_descriptor();
    assert(surface_view.status.code == NativeStatusCode::Ok &&
           surface_view.descriptor.resource_type == 1 &&
           surface_view.descriptor.multisample_type == 4);
}

int main() {
    buffer_snapshots_are_immutable_and_bounded();
    texture_subresources_keep_versions_and_validate_layouts();
    cube_and_volume_views_are_addressed_explicitly();
    device_state_starts_with_d3d9_defaults();
    device_state_tracks_bindings_constants_and_state_blocks();
    native_state_blocks_select_categories_and_record_changes();
    native_resource_and_state_views_feed_bound_geometry();
    native_render_target_bindings_make_backend_views();
    native_device_views_feed_live_sampler_planner();
    native_device_state_feeds_uniform_capture();
    native_state_writer_round_trips_repeated_partial_word_changes();
    native_resource_descriptors_follow_d3d9_create_requests();
    std::cout << "native_device_test: CPU shadows and D3D9 state PASS\n";
}
