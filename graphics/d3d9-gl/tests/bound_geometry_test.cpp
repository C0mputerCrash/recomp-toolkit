#include "../geometry_device.h"
#include "../geometry_diagnostic_budget.h"

#ifdef NDEBUG
#undef NDEBUG // Tests must run even in Release builds.
#endif
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(_WIN32)
#define TEST_GL_CALL __stdcall
#else
#define TEST_GL_CALL
#endif

namespace {

void exercise_geometry_diagnostic_budget() {
    using d3d9_gl::GeometryDiagnosticAction;
    using d3d9_gl::GeometryDiagnosticBudget;
    using Action = GeometryDiagnosticAction;

    GeometryDiagnosticBudget late_trace;
    for (unsigned i = 0; i < 64; ++i)
        assert(late_trace.reserve(true, false) == Action::validate);
    assert(late_trace.reserve(true, false) == Action::validation_cap);
    assert(late_trace.reserve(true, false) == Action::skip);
    for (unsigned i = 0; i < 8; ++i)
        assert(late_trace.reserve(true, true) == Action::trace);
    assert(late_trace.reserve(true, true) == Action::skip);
    assert(late_trace.reserve(true, false) == Action::skip);

    GeometryDiagnosticBudget early_trace;
    for (unsigned i = 0; i < 100; ++i)
        assert(early_trace.reserve(false, false) == Action::skip);
    for (unsigned i = 0; i < 8; ++i)
        assert(early_trace.reserve(false, true) == Action::trace);
    assert(early_trace.reserve(false, true) == Action::skip);
    for (unsigned i = 0; i < 64; ++i)
        assert(early_trace.reserve(true, true) == Action::validate);
    assert(early_trace.reserve(true, true) == Action::validation_cap);
    assert(early_trace.reserve(true, true) == Action::skip);
}


constexpr uint32_t array_buffer = 0x8892;
constexpr uint32_t stream_draw = 0x88e0;
constexpr uint32_t no_error = 0;
constexpr uint32_t invalid_value = 0x0501;
constexpr uint32_t already_signaled = 0x911a;

struct FakeGl {
    std::vector<uint8_t> storage;
    uint32_t bound_buffer = 0;
    uint32_t error = no_error;
    uint32_t buffer_data_calls = 0;
    uint32_t buffer_sub_data_calls = 0;
    uint32_t fence_calls = 0;
    uint32_t wait_calls = 0;
    uint32_t deleted_syncs = 0;
    uint32_t deleted_buffers = 0;
    uint32_t next_buffer = 1;
    uintptr_t next_sync = 1;

    static FakeGl *active;

    static void TEST_GL_CALL gen_buffers(int32_t count, uint32_t *buffers) {
        assert(count == 1);
        *buffers = active->next_buffer++;
    }

    static void TEST_GL_CALL delete_buffers(int32_t count, const uint32_t *buffers) {
        assert(count == 1 && *buffers == active->bound_buffer);
        ++active->deleted_buffers;
        active->bound_buffer = 0;
        active->storage.clear();
    }

    static void TEST_GL_CALL bind_buffer(uint32_t target, uint32_t buffer) {
        if (target != array_buffer || (buffer && buffer >= active->next_buffer)) {
            active->error = invalid_value;
            return;
        }
        active->bound_buffer = buffer;
    }

    static void TEST_GL_CALL buffer_data(uint32_t target, ptrdiff_t size, const void *data,
                                         uint32_t usage) {
        ++active->buffer_data_calls;
        if (target != array_buffer || !active->bound_buffer || size <= 0 || data ||
            usage != stream_draw) {
            active->error = invalid_value;
            return;
        }
        active->storage.assign(size_t(size), 0);
    }

    static void TEST_GL_CALL buffer_sub_data(uint32_t target, ptrdiff_t offset, ptrdiff_t size,
                                             const void *data) {
        ++active->buffer_sub_data_calls;
        if (target != array_buffer || !active->bound_buffer || offset < 0 || size <= 0 || !data ||
            size_t(offset) > active->storage.size() ||
            size_t(size) > active->storage.size() - size_t(offset)) {
            active->error = invalid_value;
            return;
        }
        std::memcpy(active->storage.data() + offset, data, size_t(size));
    }

    static d3d9_gl::GlSync TEST_GL_CALL fence_sync(uint32_t condition, uint32_t flags) {
        assert(condition == 0x9117 && flags == 0);
        ++active->fence_calls;
        return reinterpret_cast<d3d9_gl::GlSync>(active->next_sync++);
    }

    static uint32_t TEST_GL_CALL client_wait_sync(d3d9_gl::GlSync sync, uint32_t flags,
                                                  uint64_t timeout) {
        assert(sync && timeout && (flags == 1 || flags == 0));
        ++active->wait_calls;
        return already_signaled;
    }

    static void TEST_GL_CALL delete_sync(d3d9_gl::GlSync sync) {
        assert(sync);
        ++active->deleted_syncs;
    }

    static uint32_t TEST_GL_CALL get_error() {
        const uint32_t result = active->error;
        active->error = no_error;
        return result;
    }

    d3d9_gl::BufferArenaApi api() {
        return {gen_buffers, delete_buffers,   bind_buffer, buffer_data, buffer_sub_data,
                fence_sync,  client_wait_sync, delete_sync, get_error};
    }
};

FakeGl *FakeGl::active = nullptr;

struct FakeDraw {
    uint32_t object = 0;
    int32_t expected_base_vertex = -1;
    unsigned calls = 0, draws = 0;
    size_t attribute_offset = 0, index_offset = 0;
    void BindVertexArray(uint32_t vao) {
        assert(vao == 7);
        ++calls;
    }
    void BindBuffer(uint32_t target, uint32_t buffer) {
        assert((target == 0x8892 || target == 0x8893) && buffer == object);
        ++calls;
    }
    void EnableVertexAttribArray(uint32_t location) {
        assert(location == 3);
        ++calls;
    }
    void DisableVertexAttribArray(uint32_t) {
        ++calls;
    }
    void VertexAttribDivisor(uint32_t location, uint32_t divisor) {
        assert(location == 3 && divisor == 0);
        ++calls;
    }
    void VertexAttribPointer(uint32_t location, int components, uint32_t type, bool normalized,
                             int stride, const void *offset) {
        assert(location == 3 && components == 1 && type == 0x1406 && !normalized && stride == 4);
        attribute_offset = reinterpret_cast<uintptr_t>(offset);
        ++calls;
    }
    void DrawElementsBaseVertex(uint32_t mode, int count, uint32_t type, const void *offset,
                                int base) {
        assert(mode == 4 && count == 3 && type == 0x1403 && base == expected_base_vertex);
        index_offset = reinterpret_cast<uintptr_t>(offset);
        ++calls;
        ++draws;
    }
    void DrawElementsInstancedBaseVertex(uint32_t, int, uint32_t, const void *, int, int) {
        assert(false);
    }
    void DrawArrays(uint32_t mode, int first, int count) {
        assert(mode == 4 && first == 0 && count == 3);
        ++calls;
        ++draws;
    }
};

enum class Code { Ok, InvalidArgument };
struct Status {
    Code code = Code::Ok;
};
struct Value {
    Status status{};
    uint32_t value = 0;
};

struct Resource {
    enum class Kind { Vertex, Index };
    struct Descriptor {
        Kind kind;
        uint32_t size;
        uint32_t format;
        uint64_t generation;
    };
    struct Result {
        Status status{};
        Descriptor descriptor;
    };
    Result result{{}, {Kind::Vertex, 16, 0, 0}};
    std::vector<uint8_t> bytes = std::vector<uint8_t>(16, 0);
    Result buffer_descriptor() const {
        return result;
    }
    const std::vector<uint8_t> &buffer_bytes() const {
        return bytes;
    }
};

struct Device {
    struct Element {
        uint16_t stream, offset;
        uint8_t element_type, method, usage, usage_index;
    };
    struct Declaration {
        Status status{};
        std::vector<Element> elements;
    };
    struct Binding {
        Status status{};
        uint32_t buffer = 0, offset = 0, stride = 0;
    };
    Declaration decl{{}, {{0, 0, 0, 0, 0, 0}, {1, 0, 0, 0, 5, 0}, {0xff, 0, 17, 0, 0, 0}}};
    std::array<Binding, 16> bindings{};
    std::array<uint32_t, 16> frequencies{};
    uint32_t index_id = 2, decl_id = 99;
    Device() {
        frequencies.fill(1);
        bindings[0] = {{}, 1, 4, 4};
        bindings[1] = {{}, 3, 0, 4};
    }
    Value vertex_declaration() const {
        return {{}, decl_id};
    }
    Declaration declaration_elements(uint32_t id) const {
        assert(id == decl_id);
        return decl;
    }
    Binding stream_source(uint32_t stream) const {
        return bindings.at(stream);
    }
    Value stream_freq(uint32_t stream) const {
        return {{}, frequencies.at(stream)};
    }
    Value indices() const {
        return {{}, index_id};
    }
};

struct OwnerGl {
    static inline FakeDraw draw{};
    static inline unsigned created = 0, deleted = 0;
    static inline bool fail_vao = false, fail_draw = false;
    static void TEST_GL_CALL gen(int32_t n, uint32_t *id) {
        assert(n == 1);
        *id = fail_vao ? 0 : 7;
        if (*id)
            ++created;
    }
    static void TEST_GL_CALL del(int32_t n, const uint32_t *id) {
        assert(n == 1 && *id == 7);
        ++deleted;
    }
    static void TEST_GL_CALL bind(uint32_t vao) {
        draw.BindVertexArray(vao);
    }
    static void TEST_GL_CALL enable(uint32_t loc) {
        draw.EnableVertexAttribArray(loc);
    }
    static void TEST_GL_CALL disable(uint32_t loc) {
        draw.DisableVertexAttribArray(loc);
    }
    static void TEST_GL_CALL pointer(uint32_t loc, int32_t n, uint32_t type, uint8_t norm,
                                     int32_t stride, const void *offset) {
        draw.VertexAttribPointer(loc, n, type, norm != 0, stride, offset);
    }
    static void TEST_GL_CALL divisor(uint32_t loc, uint32_t value) {
        draw.VertexAttribDivisor(loc, value);
    }
    static void TEST_GL_CALL arrays(uint32_t mode, int32_t first, int32_t count) {
        draw.DrawArrays(mode, first, count);
        if (fail_draw)
            FakeGl::active->error = invalid_value;
    }
    static void TEST_GL_CALL indexed(uint32_t mode, int32_t count, uint32_t type,
                                     const void *offset, int32_t base) {
        draw.DrawElementsBaseVertex(mode, count, type, offset, base);
        if (fail_draw)
            FakeGl::active->error = invalid_value;
    }
    static void TEST_GL_CALL instanced(uint32_t, int32_t, uint32_t, const void *, int32_t,
                                       int32_t) {
        assert(false);
    }
    static void TEST_GL_CALL buffer(uint32_t target, uint32_t id) {
        if (target == 0x8893) {
            assert(id == FakeGl::active->bound_buffer);
            return;
        }
        FakeGl::bind_buffer(target, id);
    }
    static d3d9_gl::GeometryApi api(FakeGl &storage) {
        auto buffer_api = storage.api();
        buffer_api.bind_buffer = buffer;
        return {buffer_api, gen,     del,    bind,    enable,   disable,
                pointer,    divisor, arrays, indexed, instanced};
    }
};

void exercise_inline_geometry_plan() {
    using namespace d3d9_gl;
    Device device;
    device.decl.elements = {{0, 0, 0, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}};
    const uint8_t vertices[12]{};
    const uint8_t indices[6] = {1, 0, 2, 0, 2, 0};
    const ShaderVertexInput input{0, 0, 3};
    BoundGeometry plan;

    InlineDrawRequest request{4, 1, 0, 0, 0, 4, false};
    auto result = prepare_inline_geometry(device, request, vertices, sizeof(vertices), nullptr, 0,
                                          &input, 1, plan);
    assert(result.status == BoundGeometryStatus::ok);
    assert(!plan.indexed && plan.primitive.mode == 4 && plan.primitive.count == 3);
    assert(plan.shader.vertices.count == 1 && plan.shader.vertices.attributes[0].stride == 4);
    assert(!plan.uploaded && !plan.streams[0].allocation);

    request = {4, 1, 1, 2, 101, 4, true};
    result = prepare_inline_geometry(device, request, vertices, sizeof(vertices), indices,
                                     sizeof(indices), &input, 1, plan);
    assert(result.status == BoundGeometryStatus::ok);
    assert(plan.indexed && plan.index.first == 1 && plan.index.last == 2);
    const uint8_t out_of_range[6] = {0, 0, 2, 0, 2, 0};
    assert(prepare_inline_geometry(device, request, vertices, sizeof(vertices), out_of_range,
                                   sizeof(out_of_range), &input, 1, plan)
               .status == BoundGeometryStatus::invalid_index);
    device.decl.elements = {{1, 0, 0, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}};
    assert(prepare_inline_geometry(device, request, vertices, sizeof(vertices), indices,
                                   sizeof(indices), &input, 1, plan)
               .status == BoundGeometryStatus::invalid_stream);
}

void exercise_geometry_owner() {
    using namespace d3d9_gl;
    using GS = GeometryDeviceStatus;
    using AS = BufferArenaStatus;
    FakeGl storage;
    FakeGl::active = &storage;
    bool current = false;
    GeometryDevice owner(
        OwnerGl::api(storage), [](void *p) { return *static_cast<bool *>(p); }, &current);
    Device device;
    Resource vb, ib, unused;
    ib.result.descriptor = {Resource::Kind::Index, 8, 101, 0};
    ib.bytes = {99, 0, 1, 0, 2, 0, 3, 0};
    const auto lookup = [&](uint32_t id, BufferSnapshotKind kind) -> const Resource * {
        if (kind == BufferSnapshotKind::vertex)
            return id == 1 ? &vb : id == 3 ? &unused : nullptr;
        return id == 2 ? &ib : nullptr;
    };
    const ShaderVertexInput input{0, 0, 3};
    BoundDrawRequest req{4, 1, true, 1, -1, 1, 3};
    auto draw = [&] { return owner.draw(device, lookup, req, &input, 1); };
    assert(owner.initialize(64, 8, 3).status == GS::wrong_context);
    assert(draw().status == GS::wrong_context);
    assert(storage.buffer_data_calls == 0);
    current = true;
    assert(draw().status == GS::not_ready);
    OwnerGl::fail_vao = true;
    assert(owner.initialize(64, 8, 3).status == GS::vao_failed);
    assert(!owner.ready() && storage.deleted_buffers == 1);
    OwnerGl::fail_vao = false;
    assert(owner.initialize(64, 8, 3).status == GS::ok);
    assert(owner.initialize(64, 8, 3).status == GS::already_initialized);
    OwnerGl::draw.object = storage.bound_buffer;
    assert(draw().status == GS::ok && OwnerGl::draw.draws == 1);
    assert(owner.cached_resources() == 2 && storage.buffer_sub_data_calls == 2);
    assert(draw().status == GS::ok && storage.buffer_sub_data_calls == 2);
    current = false;
    assert(owner.shutdown().status == GS::wrong_context && owner.ready());
    assert(owner.release_resource(1).status == AS::invalid_request);
    current = true;
    assert(owner.release_resource(99).status == AS::ok);
    assert(owner.release_resource(1).status == AS::ok);
    assert(owner.cached_resources() == 1);
    vb.bytes[4] = 9; // new COM lifetime reuses ID and generation zero
    assert(draw().status == GS::ok && owner.cached_resources() == 2);
    assert(storage.storage[OwnerGl::draw.attribute_offset] == 9);
    assert(storage.buffer_sub_data_calls == 3);
    assert(owner.evict_resource(2).status == AS::ok && owner.cached_resources() == 2);
    assert(draw().status == GS::ok && storage.buffer_sub_data_calls == 4);
    OwnerGl::fail_draw = true;
    assert(draw().status == GS::driver_error && !owner.ready());
    OwnerGl::fail_draw = false;
    const auto draws = OwnerGl::draw.draws;
    assert(draw().status == GS::faulted && OwnerGl::draw.draws == draws);
    assert(owner.shutdown().status == GS::ok && owner.cached_resources() == 0);
    assert(storage.deleted_buffers == 2 && OwnerGl::deleted == 1);
    assert(owner.initialize(64, 8, 3).status == GS::ok);
    OwnerGl::draw.object = storage.bound_buffer;
    req = {4, 1, false, 0, 0, 0, 0};
    assert(draw().status == GS::ok && owner.cached_resources() == 1);
    device.decl.elements = {{0, 0, 0, 0, 0, 0}, {0xff, 0, 17, 0, 0, 0}};
    const uint8_t inline_vertices[12] = {};
    const uint8_t inline_indices[6] = {0, 0, 1, 0, 2, 0};
    OwnerGl::draw.expected_base_vertex = 0;
    InlineDrawRequest up{4, 1, 0, 0, 0, 4, false};
    auto inline_draw = owner.draw_inline(device, up, inline_vertices, sizeof(inline_vertices),
                                         nullptr, 0, &input, 1);
    assert(inline_draw.status == GS::ok && inline_draw.draw.serial == 2);
    up = {4, 1, 0, 3, 101, 4, true};
    inline_draw = owner.draw_inline(device, up, inline_vertices, sizeof(inline_vertices),
                                    inline_indices, sizeof(inline_indices), &input, 1);
    assert(inline_draw.status == GS::ok && inline_draw.draw.serial == 3);
    assert(owner.shutdown().status == GS::ok && OwnerGl::deleted == 2);
    assert(owner.shutdown().status == GS::ok && storage.deleted_buffers == 3);
}

} // namespace

#undef TEST_GL_CALL

int main() {
    using namespace d3d9_gl;
    using GeometryStatus = BoundGeometryStatus;
    using ArenaStatus = BufferArenaStatus;
    FakeGl storage;
    FakeGl::active = &storage;
    GlBufferArena arena(storage.api(), 64, 8);
    assert(arena.initialize().status == ArenaStatus::ok);
    BufferGenerationCache cache(arena, 3);

    Device device;
    Resource vb, ib, unused;
    ib.result.descriptor = {Resource::Kind::Index, 8, 101, 0};
    ib.bytes = {99, 0, 1, 0, 2, 0, 3, 0};
    const auto lookup = [&](uint32_t id, BufferSnapshotKind kind) -> const Resource * {
        if (kind == BufferSnapshotKind::vertex)
            return id == 1 ? &vb : id == 3 ? &unused : nullptr;
        return id == 2 ? &ib : nullptr;
    };
    const ShaderVertexInput input{0, 0, 3};
    BoundDrawRequest req{4, 1, true, 1, -1, 1, 3};
    BoundGeometry plan;
    auto prepare = [&](BufferGenerationCache *c) {
        return prepare_bound_geometry(device, lookup, req, &input, 1, c, plan);
    };
    assert(prepare(nullptr).status == GeometryStatus::ok);
    assert(!plan.uploaded && plan.shader.vertices.count == 1 && plan.index.byte_offset == 2);
    assert(plan.index.first == 0 && plan.index.last == 2);
    assert(storage.buffer_sub_data_calls == 0);

    FakeDraw gl;
    gl.object = arena.buffer();
    DrawSubmissionState state;
    assert(submit_bound_geometry(gl, arena, plan, 7, state).arena.status ==
           ArenaStatus::invalid_request);
    assert(gl.calls == 0);
    assert(prepare(&cache).status == GeometryStatus::ok);
    assert(plan.uploaded && plan.streams[0].allocation && !plan.streams[1].allocation);
    assert(plan.index_slice.offset == 16 && storage.buffer_sub_data_calls == 2);
    auto draw = submit_bound_geometry(gl, arena, plan, 7, state);
    assert(draw.submission == DrawSubmissionResult::submitted && draw.serial == 1);
    assert(gl.attribute_offset == 4 && gl.index_offset == 18 && gl.draws == 1);

    // Repeated bindings use the same live generation without re-uploading.
    const auto old = plan.streams[0].allocation;
    assert(prepare(&cache).status == GeometryStatus::ok);
    assert(plan.streams[0].allocation == old && storage.buffer_sub_data_calls == 2);
    vb.result.descriptor.generation++;
    vb.bytes[4] = 77;
    assert(prepare(&cache).status == GeometryStatus::ok);
    assert(plan.streams[0].allocation != old && storage.buffer_sub_data_calls == 3);
    assert(storage.storage[plan.streams[0].offset + 4] == 77);

    // Query live bindings rather than a remembered SetStreamSource history.
    device.bindings[0].buffer = 77;
    assert(prepare(&cache).status == GeometryStatus::invalid_stream && !plan.uploaded);
    device.bindings[0].buffer = 1;
    device.decl_id = 0;
    assert(prepare(&cache).status == GeometryStatus::missing_declaration);
    device.decl_id = 99;
    device.bindings[0].stride = 0;
    assert(prepare(&cache).status == GeometryStatus::invalid_declaration);
    device.bindings[0].stride = 4;
    device.frequencies[0] = 0;
    assert(prepare(&cache).status == GeometryStatus::invalid_declaration);
    device.frequencies[0] = 1;
    ib.bytes[2] = 0; // outside MinVertexIndex, before any upload
    assert(prepare(&cache).status == GeometryStatus::invalid_index);
    ib.bytes[2] = 1;
    const ShaderVertexInput missing{10, 0, 1};
    assert(prepare_bound_geometry(device, lookup, req, &missing, 1, &cache, plan).status ==
           GeometryStatus::invalid_shader_inputs);
    assert(storage.buffer_sub_data_calls == 3 && !plan.uploaded);

    // Same live index binding, exact INDEX32 format, no inference from length.
    ib.result.descriptor = {Resource::Kind::Index, 16, 102, 1};
    ib.bytes = {99, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0};
    assert(prepare(nullptr).status == GeometryStatus::ok);
    assert(plan.index.gl_type == 0x1405 && plan.index.byte_offset == 4);

    req = {4, 1, false, 0, 0, 0, 0};
    assert(prepare(&cache).status == GeometryStatus::ok);
    assert(!plan.indexed && !plan.index_slice.allocation);
    draw = submit_bound_geometry(gl, arena, plan, 7, state);
    assert(draw.submission == DrawSubmissionResult::submitted && gl.draws == 2);
    assert(cache.clear().status == ArenaStatus::ok);

    // Later upload failure cannot publish an apparently complete draw.
    BufferGenerationCache limited(arena, 1);
    req = {4, 1, true, 1, -1, 1, 3};
    const auto result = prepare(&limited);
    assert(result.status == GeometryStatus::upload_failed &&
           result.arena.status == ArenaStatus::retained_capacity);
    assert(!plan.uploaded && !plan.streams[0].allocation && !plan.index_slice.allocation);
    const auto calls = gl.calls;
    assert(submit_bound_geometry(gl, arena, plan, 7, state).arena.status ==
           ArenaStatus::invalid_request);
    assert(gl.calls == calls);
    assert(limited.clear().status == ArenaStatus::ok);
    req.primitive_count = 0;
    assert(prepare(&cache).status == GeometryStatus::ok && plan.uploaded);
    assert(submit_bound_geometry(gl, arena, plan, 7, state).submission ==
           DrawSubmissionResult::empty);
    assert(gl.calls == calls);
    assert(arena.shutdown().status == ArenaStatus::ok);
    exercise_geometry_diagnostic_budget();
    exercise_inline_geometry_plan();
    exercise_geometry_owner();
}
