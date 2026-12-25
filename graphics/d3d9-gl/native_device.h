#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace d3d9_gl {

constexpr std::uint32_t native_implicit_depth_descriptor_id = 0xffffffffu;

// D3D9 sampler stages 0..15 (pixel), 256 (D3DDMAPSAMPLER) and 257..260
// (D3DVERTEXTEXTURESAMPLER0..3) map to dense slots 0..15, 16 and 17..20.
constexpr std::uint32_t native_sampler_slot_count = 21;
constexpr std::uint32_t native_vertex_sampler_stage = 257;
constexpr std::uint32_t native_vertex_sampler_count = 4;
inline bool native_sampler_slot(std::uint32_t stage, std::uint32_t &slot) {
    if (stage < 16) {
        slot = stage;
        return true;
    }
    if (stage >= 256 && stage <= 260) {
        slot = 16 + (stage - 256);
        return true;
    }
    return false;
}

enum class NativeResourceKind : std::uint8_t {
    vertex_buffer,
    index_buffer,
    texture_2d,
    cube,
    volume,
    surface
};

struct NativeResourceDescriptor {
    NativeResourceKind kind = NativeResourceKind::surface;
    std::size_t byte_size = 0;
    std::uint32_t width = 0, height = 0, depth = 1, levels = 1;
    std::uint32_t format = 0, usage = 0, pool = 0, multisample_type = 0;
};

constexpr std::uint32_t native_usage_depth_stencil = 0x00000002u;
constexpr std::uint32_t native_usage_autogen_mipmaps = 0x00000400u;

NativeResourceDescriptor make_native_buffer_descriptor(NativeResourceKind kind,
                                                       std::size_t byte_size, std::uint32_t format,
                                                       std::uint32_t usage, std::uint32_t pool);
NativeResourceDescriptor
make_native_texture_descriptor(NativeResourceKind kind, std::uint32_t width, std::uint32_t height,
                               std::uint32_t depth, std::uint32_t requested_levels,
                               std::uint32_t format, std::uint32_t usage, std::uint32_t pool);
NativeResourceDescriptor make_native_surface_descriptor(std::uint32_t width, std::uint32_t height,
                                                        std::uint32_t format, std::uint32_t usage,
                                                        std::uint32_t pool,
                                                        std::uint32_t multisample_type);

struct NativeSubresourceDescriptor {
    std::uint32_t face = 0, level = 0;
    std::uint32_t width = 0, height = 0, depth = 1;
    std::size_t row_pitch = 0, slice_pitch = 0;
};

struct NativeResourceSnapshot {
    NativeResourceDescriptor resource;
    NativeSubresourceDescriptor subresource;
    std::uint64_t generation = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    explicit operator bool() const {
        return bool(bytes);
    }
};

// Told about every change to a store, to keep a second one on another thread equal.
class NativeResourceFollower {
  public:
    virtual void created(std::uint32_t id, const NativeResourceDescriptor &descriptor) = 0;
    virtual void erased(std::uint32_t id) = 0;
    virtual void lod_changed(std::uint32_t id, std::uint32_t value) = 0;
    // `storage` holds the whole buffer after the update.
    virtual void buffer_updated(std::uint32_t id, std::size_t offset, const std::uint8_t *bytes,
                                std::size_t size,
                                const std::shared_ptr<std::vector<std::uint8_t>> &storage) = 0;
    virtual void
    subresource_written(std::uint32_t id, const NativeSubresourceDescriptor &subresource,
                        const std::shared_ptr<const std::vector<std::uint8_t>> &bytes) = 0;

  protected:
    ~NativeResourceFollower() = default;
};

class CpuShadowResources {
  public:
    // Describes the present contents first. Null ends it.
    void follow(NativeResourceFollower *follower);
    bool create(std::uint32_t id, const NativeResourceDescriptor &descriptor);
    bool erase(std::uint32_t id);
    bool contains(std::uint32_t id) const;
    bool descriptor(std::uint32_t id, NativeResourceDescriptor &out) const;
    std::uint64_t generation(std::uint32_t id) const;
    std::uint64_t texture_revision() const {
        return texture_revision_;
    }
    std::uint64_t buffer_revision() const {
        return buffer_revision_;
    }
    bool get_texture_lod(std::uint32_t id, std::uint32_t &value) const;
    bool set_texture_lod(std::uint32_t id, std::uint32_t value, std::uint32_t &previous);
    bool update_buffer(std::uint32_t id, std::size_t offset, const std::uint8_t *bytes,
                       std::size_t size);
    // Shares the storage until either side writes to it.
    bool replace_buffer(std::uint32_t id, std::shared_ptr<std::vector<std::uint8_t>> storage);
    bool write_subresource(std::uint32_t id, const NativeSubresourceDescriptor &subresource,
                           const std::uint8_t *bytes, std::size_t size);
    // Shares immutable storage with the caller instead of copying it.
    bool write_subresource(std::uint32_t id, const NativeSubresourceDescriptor &subresource,
                           std::shared_ptr<const std::vector<std::uint8_t>> bytes);
    NativeResourceSnapshot buffer_snapshot(std::uint32_t id) const;
    NativeResourceSnapshot texture_snapshot(std::uint32_t id, std::uint32_t face,
                                            std::uint32_t level) const;
    std::size_t size() const {
        return resources_.size();
    }

  private:
    struct Subresource {
        NativeSubresourceDescriptor descriptor;
        std::shared_ptr<const std::vector<std::uint8_t>> bytes;
    };
    struct Resource {
        NativeResourceDescriptor descriptor;
        std::uint64_t generation = 1;
        std::uint32_t lod = 0;
        std::shared_ptr<std::vector<std::uint8_t>> bytes;
        std::map<std::uint64_t, Subresource> subresources;
    };
    std::unordered_map<std::uint32_t, Resource> resources_;
    std::uint64_t texture_revision_ = 1;
    std::uint64_t buffer_revision_ = 0;
    NativeResourceFollower *follower_ = nullptr;
};

// Small value views which adapt the native CPU shadow to the existing GL
// snapshot consumers. They deliberately contain no CXX or Rust types.
enum class NativeStatusCode : std::uint8_t { Ok, Invalid };

struct NativeStatus {
    NativeStatusCode code = NativeStatusCode::Invalid;
};

struct NativeValueResult {
    NativeStatus status{};
    std::uint32_t value = 0;
};

enum class NativeBufferKind : std::uint8_t { Vertex, Index };

struct NativeBufferDescriptor {
    NativeBufferKind kind = NativeBufferKind::Vertex;
    std::size_t size = 0;
    std::uint32_t format = 0;
    std::uint64_t generation = 0;
};

struct NativeBufferDescriptorResult {
    NativeStatus status{};
    NativeBufferDescriptor descriptor{};
};

struct NativeTextureDescriptor {
    std::uint32_t resource_type = 0, width = 0, height = 0, depth = 1, levels = 0;
    std::uint32_t format = 0, usage = 0, pool = 0, multisample_type = 0;
};

struct NativeTextureDescriptorResult {
    NativeStatus status{};
    NativeTextureDescriptor descriptor{};
};

struct NativeLevelDescriptor {
    std::uint32_t width = 0, height = 0, depth = 1, levels = 0, format = 0;
};

struct NativeLevelDescriptorResult {
    NativeStatus status{};
    NativeLevelDescriptor descriptor{};
};

struct NativeCpuTextureLevel {
    NativeStatus status{};
    std::size_t pitch = 0, size = 0;
    std::uint64_t generation = 0;
};

struct NativeByteSnapshot {
    std::shared_ptr<const std::vector<std::uint8_t>> storage;
    const std::uint8_t *data() const {
        return storage && !storage->empty() ? storage->data() : nullptr;
    }
    std::size_t size() const {
        return storage ? storage->size() : 0;
    }
};

class NativeD3d9ResourceView {
  public:
    NativeD3d9ResourceView(const CpuShadowResources &resources, std::uint32_t id)
        : resources_(&resources), id_(id) {}

    NativeBufferDescriptorResult buffer_descriptor() const;
    NativeByteSnapshot buffer_bytes() const;
    NativeTextureDescriptorResult texture_descriptor() const;
    NativeValueResult lod() const;
    NativeLevelDescriptorResult texture_level_descriptor(std::uint32_t face,
                                                         std::uint32_t level) const;
    NativeCpuTextureLevel cpu_texture_snapshot_face_level(std::uint32_t face,
                                                          std::uint32_t level) const;
    NativeByteSnapshot level_bytes(std::uint32_t face, std::uint32_t level) const;

  private:
    const CpuShadowResources *resources_ = nullptr;
    std::uint32_t id_ = 0;
};

struct NativeViewport {
    std::int32_t x = 0, y = 0;
    std::uint32_t width = 0, height = 0;
    float min_z = 0.0f, max_z = 1.0f;
};

struct NativeScissor {
    std::int32_t left = 0, top = 0, right = 0, bottom = 0;
};

struct NativeStreamBinding {
    std::uint32_t resource = 0, offset = 0, stride = 0, frequency = 1;
};

struct NativeVertexElement {
    std::uint32_t stream = 0, offset = 0, type = 0, method = 0, usage = 0, usage_index = 0;
};

struct NativeLight {
    std::uint32_t type = 0;
    std::array<float, 25> values{};
};

struct NativeTargetBinding {
    std::uint32_t view = 0, resource = 0, face = 0, level = 0;
    bool volume = false;
};

// Links one transform write to the revision it replaced, so a synchronization
// can follow the chain back instead of comparing every matrix.
struct NativeTransformChange {
    std::uint64_t revision = 0, previous = 0;
    std::uint32_t state = 0;
};

// The float registers one constant revision wrote. A revision without a record
// may have changed anything.
struct NativeConstantChange {
    std::uint64_t revision = 0;
    std::uint16_t first = 0, end = 0;
};

struct NativeDeviceSnapshot {
    std::array<std::uint32_t, 256> render_states{};
    std::bitset<256> render_state_valid{};
    std::array<std::array<std::uint32_t, 14>, native_sampler_slot_count> sampler_states{};
    std::array<std::bitset<14>, native_sampler_slot_count> sampler_state_valid{};
    std::array<std::array<std::uint32_t, 33>, 8> texture_stage_states{};
    std::array<std::bitset<33>, 8> texture_stage_state_valid{};
    std::array<std::uint32_t, native_sampler_slot_count> textures{};
    std::array<NativeStreamBinding, 16> streams{};
    std::array<NativeTargetBinding, 4> render_targets{};
    NativeTargetBinding depth_stencil{};
    NativeViewport viewport{};
    NativeScissor scissor{};
    bool viewport_explicit = false, scissor_explicit = false;
    std::array<float, 17> material{{1.0f, 1.0f, 1.0f, 1.0f}};
    std::map<std::uint32_t, NativeLight> lights;
    std::map<std::uint32_t, bool> light_enabled;
    std::map<std::uint32_t, std::array<float, 4>> clip_planes;
    std::map<std::uint32_t, std::array<float, 16>> transforms;
    std::array<NativeTransformChange, 16> transform_changes{};
    std::uint32_t transform_change_count = 0;
    std::uint32_t indices = 0, fvf = 0, vertex_shader = 0, pixel_shader = 0, declaration = 0;
    std::array<float, 512 * 4> vertex_float_constants{};
    std::array<float, 224 * 4> pixel_float_constants{};
    std::array<std::int32_t, 16 * 4> vertex_int_constants{};
    std::array<std::int32_t, 16 * 4> pixel_int_constants{};
    std::array<std::uint32_t, 16> vertex_bool_constants{};
    std::array<std::uint32_t, 16> pixel_bool_constants{};
    std::uint64_t revision = 0, transform_revision = 0, raster_revision = 0, fixed_revision = 0,
                  sampling_revision = 0, sampler_revision = 0, geometry_revision = 0,
                  texture_binding_revision = 0, stream_binding_revision = 0,
                  vertex_layout_revision = 0, target_binding_revision = 0;
    std::array<std::uint64_t, 2> constant_revision{};
    std::array<std::array<NativeConstantChange, 128>, 2> constant_changes{};
};

// Category revisions of one side right after a successful synchronization.
struct NativeSyncRevisions {
    std::uint64_t raster = 0, fixed = 0, transform = 0, sampling = 0, samplers = 0;
    std::array<std::uint64_t, 2> constants{};

    explicit NativeSyncRevisions(const NativeDeviceSnapshot &snapshot)
        : raster(snapshot.raster_revision), fixed(snapshot.fixed_revision),
          transform(snapshot.transform_revision), sampling(snapshot.sampling_revision),
          samplers(snapshot.sampler_revision), constants(snapshot.constant_revision) {}
};

struct NativeStateBlock {
    std::uint32_t type = 1;
    NativeDeviceSnapshot values{};
    std::bitset<native_sampler_slot_count> textures{};
    std::bitset<16> streams{};
    std::bitset<16> stream_frequencies{};
    std::bitset<512> vertex_float_constants{};
    std::bitset<224> pixel_float_constants{};
    std::bitset<16> vertex_int_constants{};
    std::bitset<16> pixel_int_constants{};
    std::bitset<16> vertex_bool_constants{};
    std::bitset<16> pixel_bool_constants{};
    bool viewport = false, scissor = false, material = false;
    bool indices = false, fvf = false, declaration = false;
    bool vertex_shader = false, pixel_shader = false;
    bool all_lights = false;
};

class NativeDeviceState {
  public:
    NativeDeviceState();
    bool set_target_size(std::uint32_t width, std::uint32_t height);
    bool set_render_state(std::uint32_t state, std::uint32_t value);
    bool get_render_state(std::uint32_t state, std::uint32_t &value) const;
    bool set_sampler_state(std::uint32_t stage, std::uint32_t state, std::uint32_t value);
    bool get_sampler_state(std::uint32_t stage, std::uint32_t state, std::uint32_t &value) const;
    bool set_texture_stage_state(std::uint32_t stage, std::uint32_t state, std::uint32_t value);
    bool get_texture_stage_state(std::uint32_t stage, std::uint32_t state,
                                 std::uint32_t &value) const;
    bool set_texture(std::uint32_t stage, std::uint32_t resource);
    bool get_texture(std::uint32_t stage, std::uint32_t &resource) const;
    bool set_render_target(std::uint32_t slot, const NativeTargetBinding &target);
    bool get_render_target(std::uint32_t slot, NativeTargetBinding &target) const;
    bool set_depth_stencil(const NativeTargetBinding &target);
    NativeTargetBinding get_depth_stencil() const;
    bool set_viewport(const NativeViewport &viewport);
    NativeViewport get_viewport() const;
    bool set_scissor(const NativeScissor &scissor);
    NativeScissor get_scissor() const;
    bool set_transform(std::uint32_t state, const float *matrix, std::size_t count);
    bool get_transform(std::uint32_t state, std::array<float, 16> &matrix) const;
    bool set_material(const float *values, std::size_t count);
    const std::array<float, 17> &get_material() const {
        return state_.material;
    }
    bool set_light(std::uint32_t index, std::uint32_t type, const float *values, std::size_t count);
    bool get_light(std::uint32_t index, NativeLight &light) const;
    bool set_light_enable(std::uint32_t index, bool enabled);
    bool get_light_enable(std::uint32_t index, bool &enabled) const;
    bool set_clip_plane(std::uint32_t index, const float *values, std::size_t count);
    bool get_clip_plane(std::uint32_t index, std::array<float, 4> &values) const;
    bool set_stream_source(std::uint32_t stream, const NativeStreamBinding &binding);
    bool set_stream_frequency(std::uint32_t stream, std::uint32_t frequency);
    bool get_stream_source(std::uint32_t stream, NativeStreamBinding &binding) const;
    bool set_indices(std::uint32_t resource);
    std::uint32_t get_indices() const;
    bool set_declaration(std::uint32_t declaration);
    std::uint32_t get_declaration() const;
    bool register_vertex_declaration(std::uint32_t handle, const NativeVertexElement *elements,
                                     std::size_t count);
    bool create_vertex_declaration(const NativeVertexElement *elements, std::size_t count,
                                   std::uint32_t &handle);
    bool destroy_vertex_declaration(std::uint32_t handle);
    bool vertex_declaration(std::uint32_t handle, std::vector<NativeVertexElement> &elements) const;
    bool set_fvf_declaration(std::uint32_t handle, std::uint32_t fvf);
    std::uint32_t get_fvf() const;
    bool set_shader(bool pixel, std::uint32_t handle, const std::uint32_t *bytecode,
                    std::size_t word_count);
    bool destroy_shader(bool pixel, std::uint32_t handle);
    bool bind_shader(bool pixel, std::uint32_t handle);
    std::uint32_t get_shader(bool pixel) const;
    bool shader_bytecode(bool pixel, std::vector<std::uint32_t> &out) const;
    const std::vector<std::uint32_t> *shader_bytecode_view(bool pixel) const;
    std::uint64_t shader_revision() const {
        return shader_revision_;
    }
    std::uint64_t declaration_revision() const {
        return declaration_revision_;
    }
    bool set_float_constants(bool pixel, std::uint32_t start, const float *values,
                             std::size_t register_count);
    bool set_int_constants(bool pixel, std::uint32_t start, const std::int32_t *values,
                           std::size_t register_count);
    bool set_bool_constants(bool pixel, std::uint32_t start, const std::uint32_t *values,
                            std::size_t count);
    bool get_float_constants(bool pixel, std::uint32_t start, float *values,
                             std::size_t register_count) const;
    bool get_int_constants(bool pixel, std::uint32_t start, std::int32_t *values,
                           std::size_t register_count) const;
    bool get_bool_constants(bool pixel, std::uint32_t start, std::uint32_t *values,
                            std::size_t count) const;
    const NativeDeviceSnapshot &snapshot() const {
        return state_;
    }
    void restore_snapshot(const NativeDeviceSnapshot &snapshot);
    void sync_snapshot(const NativeDeviceSnapshot &snapshot,
                       const NativeSyncRevisions *previous = nullptr,
                       const NativeSyncRevisions *previous_own = nullptr);
    bool create_state_block(std::uint32_t type, NativeStateBlock &block) const;
    bool begin_state_block();
    bool end_state_block(NativeStateBlock &block);
    bool capture_state_block(NativeStateBlock &block) const;
    bool apply_state_block(const NativeStateBlock &block);
    bool recording_state_block() const {
        return recording_block_.has_value();
    }
    const NativeStateBlock *recording_block() const {
        return recording_block_ ? &*recording_block_ : nullptr;
    }
    const std::unordered_map<std::uint32_t, std::vector<NativeVertexElement>> &
    declarations() const {
        return declarations_;
    }
    std::uint64_t revision() const {
        return state_.revision;
    }
    // Plays back what a NativeStateWriter wrote; returns the end of it.
    const std::uint8_t *read_changes(const std::uint8_t *from);
    // Whether that would change nothing but these vertex float registers.
    using Registers = std::array<std::uint64_t, 4>;
    bool changes_only(const std::uint8_t *from, const Registers &registers) const;

  private:
    friend class NativeStateWriter;
    void changed() {
        ++state_.revision;
    }
    bool take_view(const NativeViewport &viewport, const NativeScissor &scissor,
                   bool viewport_explicit, bool scissor_explicit);
    bool take_geometry(const std::array<NativeStreamBinding, 16> &streams, std::uint32_t indices,
                       std::uint32_t fvf, std::uint32_t declaration);
    NativeViewport resolved_viewport(const NativeDeviceSnapshot &source) const;
    NativeScissor resolved_scissor(const NativeDeviceSnapshot &source) const;
    NativeDeviceSnapshot state_{};
    std::uint32_t target_width_ = 0, target_height_ = 0;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> vertex_shaders_;
    std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> pixel_shaders_;
    std::uint64_t shader_revision_ = 0, declaration_revision_ = 0;
    std::unordered_map<std::uint32_t, std::vector<NativeVertexElement>> declarations_;
    std::optional<NativeStateBlock> recording_block_;
    std::uint32_t next_declaration_ = 1;
};

// Describes a state to a second one, which another thread may own, as the
// changes since the last call. One reader has to play back every record in order.
class NativeStateWriter {
  public:
    static constexpr std::size_t max_bytes = 48 * 1024;
    // `targets` has the render targets and their size. `to` needs room for
    // max_bytes; returns the end of the record.
    std::uint8_t *write(const NativeDeviceState &state, const NativeDeviceState &targets,
                        std::uint8_t *to);

  private:
    bool known_ = false;
    std::uint64_t revision_ = 0, target_revision_ = 0;
    std::uint64_t raster_ = 0, fixed_ = 0, transform_ = 0, samplers_ = 0, textures_ = 0,
                  geometry_ = 0, targets_ = 0, shaders_ = 0, declarations_ = 0;
    std::array<std::uint64_t, 2> constants_{};
    std::array<std::uint32_t, 2> bound_shaders_{};
    std::array<std::unordered_set<std::uint32_t>, 2> sent_shaders_;
    std::uint32_t declaration_ = 0;
    NativeViewport viewport_{};
    NativeScissor scissor_{};
    std::array<bool, 2> explicit_{};
    decltype(NativeDeviceSnapshot::render_states) render_states_{};
    decltype(NativeDeviceSnapshot::render_state_valid) render_state_valid_{};
    decltype(NativeDeviceSnapshot::sampler_states) sampler_states_{};
    decltype(NativeDeviceSnapshot::sampler_state_valid) sampler_state_valid_{};
    decltype(NativeDeviceSnapshot::vertex_float_constants) vertex_constants_{};
    decltype(NativeDeviceSnapshot::pixel_float_constants) pixel_constants_{};
    std::map<std::uint32_t, NativeLight> lights_;
    std::map<std::uint32_t, bool> light_enabled_;
    std::map<std::uint32_t, std::array<float, 4>> clip_planes_;
};

struct NativeD3d9VertexElement {
    std::uint16_t stream = 0, offset = 0;
    std::uint8_t element_type = 0, method = 0, usage = 0, usage_index = 0;
};

struct NativeStreamResult {
    NativeStatus status{};
    std::uint32_t buffer = 0, offset = 0, stride = 0;
};

struct NativeDeclarationResult {
    NativeStatus status{};
    std::vector<NativeD3d9VertexElement> elements;
};

struct NativeFloatValuesResult {
    NativeStatus status{};
    std::vector<float> values;
};

struct NativeIntegerValuesResult {
    NativeStatus status{};
    std::vector<std::int32_t> values;
};

struct NativeWordValuesResult {
    NativeStatus status{};
    std::vector<std::uint32_t> values;
};

struct NativeViewportResult {
    NativeStatus status{};
    NativeViewport viewport{};
};

struct NativeScissorResult {
    NativeStatus status{};
    std::int32_t left = 0, top = 0, right = 0, bottom = 0;
};

// Implements the read-only device interfaces consumed by bound_geometry.h
// and live_sampler_bindings.h.
// The wrapper points at native state; it owns no resources or GPU objects.
class NativeDrawDeviceView {
  public:
    explicit NativeDrawDeviceView(const NativeDeviceState &state) : state_(&state) {}
    NativeValueResult indices() const;
    NativeValueResult vertex_declaration() const;
    NativeDeclarationResult declaration_elements(std::uint32_t handle) const;
    NativeStreamResult stream_source(std::uint32_t stream) const;
    NativeValueResult stream_freq(std::uint32_t stream) const;
    NativeValueResult render_state(std::uint32_t state) const;
    NativeValueResult sampler_state(std::uint32_t stage, std::uint32_t state) const;
    NativeValueResult texture(std::uint32_t stage) const;
    NativeViewportResult viewport() const;
    NativeScissorResult scissor() const;
    NativeFloatValuesResult shader_constants_f(bool pixel, std::uint32_t start,
                                               std::uint32_t register_count) const;
    NativeIntegerValuesResult shader_constants_i(bool pixel, std::uint32_t start,
                                                 std::uint32_t register_count) const;
    NativeWordValuesResult shader_constants_b(bool pixel, std::uint32_t start,
                                              std::uint32_t count) const;

  private:
    const NativeDeviceState *state_ = nullptr;
};

class NativeD3d9Device {
  public:
    CpuShadowResources &resources() {
        return resources_;
    }
    const CpuShadowResources &resources() const {
        return resources_;
    }
    NativeDeviceState &state() {
        return state_;
    }
    const NativeDeviceState &state() const {
        return state_;
    }
    NativeD3d9ResourceView resource_view(std::uint32_t id) const {
        return NativeD3d9ResourceView(resources_, id);
    }
    NativeDrawDeviceView draw_view() const {
        return NativeDrawDeviceView(state_);
    }
    bool create_state_block(std::uint32_t handle, std::uint32_t type = 1);
    bool begin_state_block();
    bool end_state_block(std::uint32_t handle);
    bool capture_state_block(std::uint32_t handle);
    bool apply_state_block(std::uint32_t handle);
    bool destroy_state_block(std::uint32_t handle);
    void clear_state_blocks();
    std::size_t state_block_count() const {
        return state_blocks_.size();
    }

  private:
    CpuShadowResources resources_;
    NativeDeviceState state_;
    std::unordered_map<std::uint32_t, NativeStateBlock> state_blocks_;
};

} // namespace d3d9_gl
