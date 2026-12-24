#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace rust {

template <typename T> void box_delete(T *ptr) noexcept;

template <typename T> class Box {
  public:
    Box() = default;
    explicit Box(T *ptr) noexcept : ptr_(ptr) {}
    ~Box() {
        if (ptr_)
            box_delete(ptr_);
    }
    Box(Box &&other) noexcept : ptr_(other.ptr_) {
        other.ptr_ = nullptr;
    }
    Box &operator=(Box &&other) noexcept {
        if (this != &other) {
            if (ptr_)
                box_delete(ptr_);
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }
    Box(const Box &) = delete;
    Box &operator=(const Box &) = delete;

    T *operator->() noexcept {
        return ptr_;
    }
    const T *operator->() const noexcept {
        return ptr_;
    }
    T &operator*() noexcept {
        return *ptr_;
    }
    const T &operator*() const noexcept {
        return *ptr_;
    }
    explicit operator bool() const noexcept {
        return ptr_ != nullptr;
    }

    T *into_raw() noexcept {
        T *p = ptr_;
        ptr_ = nullptr;
        return p;
    }
    static Box from_raw(T *raw) noexcept {
        return Box(raw);
    }

  private:
    T *ptr_ = nullptr;
};

template <typename T> class Slice {
  public:
    using value_type = T;
    Slice() = default;
    Slice(T *data, std::size_t len) noexcept : data_(data), len_(len) {}
    template <
        typename U,
        std::enable_if_t<std::is_same_v<std::remove_const_t<T>, U> && std::is_const_v<T>, int> = 0>
    Slice(const std::vector<U> &v) noexcept : data_(v.data()), len_(v.size()) {}
    template <typename U, std::enable_if_t<std::is_same_v<T, U> && !std::is_const_v<T>, int> = 0>
    Slice(std::vector<U> &v) noexcept : data_(v.data()), len_(v.size()) {}
    template <
        typename U, std::size_t N,
        std::enable_if_t<std::is_same_v<std::remove_const_t<T>, U> && std::is_const_v<T>, int> = 0>
    Slice(const std::array<U, N> &a) noexcept : data_(a.data()), len_(N) {}

    T *data() const noexcept {
        return data_;
    }
    std::size_t size() const noexcept {
        return len_;
    }
    std::size_t length() const noexcept {
        return len_;
    }
    bool empty() const noexcept {
        return len_ == 0;
    }
    T *begin() const noexcept {
        return data_;
    }
    T *end() const noexcept {
        return data_ + len_;
    }
    T &operator[](std::size_t i) const noexcept {
        return data_[i];
    }

  private:
    T *data_ = nullptr;
    std::size_t len_ = 0;
};

template <typename T> using Vec = std::vector<T>;

class String : public std::string {
  public:
    using std::string::string;
    String(const std::string &s) : std::string(s) {}
    String(std::string &&s) noexcept : std::string(std::move(s)) {}
    String(std::string_view sv) : std::string(sv) {}
};

using Str = std::string_view;

} // namespace rust

namespace d3d9_gl {
class NativeD3d9Device;
class NativeDeviceState;
} // namespace d3d9_gl

namespace recomp::d3d {

struct Device;
struct Storage;
struct Device7State;
struct Resource;
struct D3d9Device;
struct D3d9Resource;
struct GuestBuffer;
struct GuestBufferBudget;
struct GuestTexture;
struct D3dxSurfaceData {
    std::uint32_t width = 0, height = 0, format = 0;
    std::vector<std::uint8_t> argb;
};
struct D3dxConstantTable;
struct D3dxEffect;
struct D3dxEffectPool;

enum class StateBlockError : std::uint8_t;

enum class StatusCode : std::uint8_t {
    Ok = 0,
    InvalidArgument = 1,
    Unsupported = 2,
    Backend = 3,
    NotImplemented = 4,
    OutOfMemory = 5,
    WasStillDrawing = 6,
    DeviceLost = 7,
    DeviceNotReset = 8,
    NoAutogen = 9,
    NotAvailable = 10,
    InvalidData = 11,
};

struct Status {
    StatusCode code{};
    rust::String message{};
    StateBlockError state_block_error{};
};

struct ShaderHandleResult {
    Status status{};
    std::uint32_t handle{};
};

struct D3d9GlslInput {
    std::uint32_t usage{};
    std::uint32_t usage_index{};
    std::uint32_t shader_register{};
};

struct D3d9GlslSourceResult {
    Status status{};
    bool uses_vpos{};
    bool uses_viewport_size{};
    rust::Vec<D3d9GlslInput> inputs{};
    std::uint32_t sampled_stages{};
    std::uint32_t bound_stages{};
    std::uint32_t cube_stages{};
    std::uint32_t volume_stages{};
    std::uint32_t depth_stages{};
    rust::String source{};
};

struct D3d9GlslVariant {
    std::uint32_t unbound{};
    std::uint32_t cube{};
    std::uint32_t volume{};
    std::uint32_t projected{};
    std::uint32_t depth{};
    std::uint32_t alpha{};
    std::uint16_t raw_inputs{};
    bool dynamic_int{};
    bool dynamic_bool{};
};

struct VertexStream {
    std::uint32_t stream{};
    std::uint32_t stride{};
    rust::Slice<const std::uint8_t> data{};
};

struct ConstantRead {
    Status status{};
    rust::Vec<std::uint32_t> values{};
};

struct ValueResult {
    Status status{};
    std::uint32_t value{};
};

struct ValuesResult {
    Status status{};
    rust::Vec<std::uint32_t> values{};
};

struct FloatValuesResult {
    Status status{};
    rust::Vec<float> values{};
};

struct HandleResult {
    Status status{};
    std::uint32_t handle{};
};

struct TextureSetResult {
    Status status{};
    std::uint32_t old_id{};
    std::uint32_t new_id{};
    bool recording{};
};

struct TextureBindings {
    rust::Vec<std::uint32_t> old_values{};
    rust::Vec<std::uint32_t> new_values{};
};

struct ApplyStateBlockResult {
    Status status{};
    TextureBindings bindings{};
};

enum class StateBlockError : std::uint8_t {
    None = 0,
    InBeginStateBlock = 1,
    NotInBeginStateBlock = 2,
    InvalidStateBlock = 3,
    OutOfMemory = 4,
};

struct AdapterInfo {
    rust::String name{};
    std::uint32_t vendor_id{};
    std::uint32_t device_id{};
    std::uint32_t max_texture_dimension_2d{};
    std::uint32_t max_bind_groups{};
    std::uint32_t max_vertex_buffers{};
    std::uint32_t max_vertex_attributes{};
};

struct AdapterInfoResult {
    Status status{};
    AdapterInfo info{};
};

struct Rect {
    std::int32_t x1{};
    std::int32_t y1{};
    std::int32_t x2{};
    std::int32_t y2{};
};

struct TextureLevel {
    std::uint32_t level{};
    std::uint64_t generation{};
    bool force_upload{};
    std::uint32_t width{};
    std::uint32_t height{};
    rust::Slice<const std::uint8_t> data{};
};

struct Viewport {
    std::uint32_t x{};
    std::uint32_t y{};
    std::uint32_t width{};
    std::uint32_t height{};
    float min_z{};
    float max_z{};
};

struct ViewportResult {
    Status status{};
    Viewport viewport{};
};

struct Material {
    float diffuse_r{};
    float diffuse_g{};
    float diffuse_b{};
    float diffuse_a{};
    float ambient_r{};
    float ambient_g{};
    float ambient_b{};
    float ambient_a{};
    float specular_r{};
    float specular_g{};
    float specular_b{};
    float specular_a{};
    float emissive_r{};
    float emissive_g{};
    float emissive_b{};
    float emissive_a{};
    float power{};
};

struct MaterialResult {
    Status status{};
    Material material{};
};

struct Light {
    std::uint32_t light_type{};
    float diffuse_r{};
    float diffuse_g{};
    float diffuse_b{};
    float diffuse_a{};
    float specular_r{};
    float specular_g{};
    float specular_b{};
    float specular_a{};
    float ambient_r{};
    float ambient_g{};
    float ambient_b{};
    float ambient_a{};
    float position_x{};
    float position_y{};
    float position_z{};
    float direction_x{};
    float direction_y{};
    float direction_z{};
    float range{};
    float falloff{};
    float attenuation0{};
    float attenuation1{};
    float attenuation2{};
    float theta{};
    float phi{};
};

struct LightResult {
    Status status{};
    Light light{};
};

struct FrameHandoff {
    std::uint8_t *texture{};
    std::size_t lease{};
    std::uint32_t width{};
    std::uint32_t height{};
};

struct FrameHandoffResult {
    Status status{};
    FrameHandoff handoff{};
};

struct D3d9PresentParams {
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t format{};
    std::uint32_t count{};
    std::uint32_t multisample_type{};
    std::uint32_t multisample_quality{};
    std::uint32_t swap_effect{};
    std::uint32_t windowed{};
    std::uint32_t enable_auto_depth_stencil{};
    std::uint32_t auto_depth_stencil_format{};
    std::uint32_t flags{};
    std::uint32_t fullscreen_refresh_rate{};
    std::uint32_t presentation_interval{};
};

struct D3d9DisplayMode {
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t refresh_rate{};
    std::uint32_t format{};
};

struct D3d9DeviceRequest {
    std::uint32_t adapter{};
    std::uint32_t device_type{};
    std::uint32_t behavior_flags{};
    bool full_detail_mips{};
    D3d9PresentParams present{};
    D3d9DisplayMode display_mode{};
};

struct D3d9CreateResult {
    Status status{};
    D3d9PresentParams present{};
};

struct D3d9CreationParameters {
    std::uint32_t adapter{};
    std::uint32_t device_type{};
    std::uint32_t behavior_flags{};
};

struct D3d9CreationParametersResult {
    Status status{};
    D3d9CreationParameters parameters{};
};

struct D3d9ResetRequest {
    D3d9PresentParams present{};
    D3d9DisplayMode display_mode{};
    bool implicit_external_refs{};
    bool window_valid{};
    rust::Vec<std::uint32_t> binding_only_resources{};
};

struct D3d9ResetResult {
    Status status{};
    D3d9PresentParams present{};
};

struct D3d9AdapterIdentifierResult {
    Status status{};
    rust::String description{};
    std::uint32_t vendor_id{};
    std::uint32_t device_id{};
    std::uint32_t sub_sys_id{};
    std::uint32_t revision{};
    std::uint32_t whql_level{};
    std::uint32_t driver_version_low{};
    std::uint32_t driver_version_high{};
};

struct D3d9CapsResult {
    Status status{};
    rust::Vec<std::uint8_t> caps{};
};

struct D3d9FrameResult {
    Status status{};
    std::uint32_t width{};
    std::uint32_t height{};
    rust::Vec<std::uint8_t> bytes{};
};

struct D3d9DisplayModeResult {
    Status status{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t refresh_rate{};
    std::uint32_t format{};
};

struct D3d9DisplayModeRequest {
    std::uint32_t swap_chain{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t refresh_rate{};
    std::uint32_t format{};
};

struct D3d9CheckDeviceTypeRequest {
    std::uint32_t adapter{};
    std::uint32_t device_type{};
    std::uint32_t adapter_format{};
    std::uint32_t backbuffer_format{};
    std::uint32_t windowed{};
};

struct D3d9CheckDeviceFormatRequest {
    std::uint32_t adapter{};
    std::uint32_t device_type{};
    std::uint32_t adapter_format{};
    std::uint32_t usage{};
    std::uint32_t resource_type{};
    std::uint32_t check_format{};
    std::uint32_t windowed{};
};

struct D3d9CheckMultiSampleRequest {
    std::uint32_t adapter{};
    std::uint32_t device_type{};
    std::uint32_t surface_format{};
    std::uint32_t windowed{};
    std::uint32_t multisample_type{};
};

struct D3d9CheckDepthStencilRequest {
    std::uint32_t adapter{};
    std::uint32_t device_type{};
    std::uint32_t adapter_format{};
    std::uint32_t render_target_format{};
    std::uint32_t depth_stencil_format{};
};

struct D3d9CheckFormatConversionRequest {
    std::uint32_t adapter{};
    std::uint32_t device_type{};
    std::uint32_t source_format{};
    std::uint32_t destination_format{};
};

enum class D3d9BufferKind : std::uint8_t {
    Vertex,
    Index,
};

struct D3d9BufferRequest {
    D3d9BufferKind kind{};
    std::uint32_t size{};
    std::uint32_t usage{};
    std::uint32_t pool{};
    std::uint32_t fvf{};
    std::uint32_t format{};
    bool shared_handle{};
};

struct D3d9BufferDescriptor {
    D3d9BufferKind kind{};
    std::uint32_t size{};
    std::uint32_t usage{};
    std::uint32_t pool{};
    std::uint32_t format{};
    std::uint64_t generation{};
};

struct D3d9BufferDescriptorResult {
    Status status{};
    D3d9BufferDescriptor descriptor{};
};

struct D3d9GuestBufferCreateResult {
    Status status{};
    D3d9BufferRequest request{};
};

struct D3d9BufferUnlockResult {
    Status status{};
    bool closed{};
};

enum class D3d9TextureKind : std::uint8_t {
    Texture2D,
    Cube,
    Volume,
};

struct D3d9TextureRequest {
    D3d9TextureKind kind{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t depth{};
    std::uint32_t levels{};
    std::uint32_t usage{};
    std::uint32_t format{};
    std::uint32_t pool{};
    bool shared_handle{};
};

struct D3d9SurfaceRequest {
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t format{};
    std::uint32_t pool{};
    std::uint32_t usage{};
    std::uint32_t multisample_type{};
    std::uint32_t multisample_quality{};
    bool shared_handle{};
    bool lockable{};
    bool discard{};
};

struct D3d9GuestTextureCreateResult {
    Status status{};
    D3d9TextureRequest request{};
};

struct D3d9GuestSurfaceCreateResult {
    Status status{};
    D3d9SurfaceRequest request{};
};

struct D3d9GuestRectRequest {
    std::uint32_t level{};
    std::uint32_t flags{};
    bool full_region{};
    std::int32_t left{};
    std::int32_t top{};
    std::int32_t right{};
    std::int32_t bottom{};
};

struct D3d9GuestRectRequestResult {
    Status status{};
    D3d9GuestRectRequest request{};
};

struct D3d9TextureCreateResult {
    Status status{};
    bool no_autogen{};
};

struct D3dxImageInfo {
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t depth{};
    std::uint32_t mip_levels{};
    std::uint32_t format{};
    std::uint32_t resource_type{};
    std::uint32_t image_file_format{};
};

struct D3dxImageInfoResult {
    Status status{};
    D3dxImageInfo info{};
};

struct D3dxCreateRequest {
    D3d9TextureKind kind{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t depth{};
    std::uint32_t levels{};
    std::uint32_t usage{};
    std::uint32_t format{};
    std::uint32_t pool{};
    std::uint32_t filter{};
    std::uint32_t mip_filter{};
    std::uint32_t color_key{};
};

struct D3dxCreateResult {
    Status status{};
    D3dxImageInfo info{};
};

struct D3dxSurfaceReadResult {
    Status status{};
    rust::Box<D3dxSurfaceData> snapshot{};
};

struct D3dxBytesResult {
    Status status{};
    rust::Vec<std::uint8_t> bytes{};
};

struct D3dxConstantTableDesc {
    std::uint32_t creator_offset{};
    std::uint32_t version{};
    std::uint32_t constants{};
};

struct D3dxConstantTableResult {
    Status status{};
    rust::Vec<std::uint8_t> buffer{};
    D3dxConstantTableDesc desc{};
    std::uint32_t node_count{};
    bool invalid_bytecode{};
};

struct D3dxConstantDesc {
    std::uint32_t name_offset{};
    std::uint32_t register_set{};
    std::uint32_t register_index{};
    std::uint32_t register_count{};
    std::uint32_t class_{};
    std::uint32_t type_{};
    std::uint32_t rows{};
    std::uint32_t columns{};
    std::uint32_t elements{};
    std::uint32_t struct_members{};
    std::uint32_t bytes{};
    std::uint32_t default_offset{};
};

struct D3dxConstantDescResult {
    Status status{};
    D3dxConstantDesc desc{};
};

struct D3dxEffectDesc {
    std::uint32_t parameters{};
    std::uint32_t techniques{};
    std::uint32_t functions{};
};

struct D3dxEffectDescResult {
    Status status{};
    D3dxEffectDesc desc{};
};

struct D3dxEffectCreateResult {
    Status status{};
    std::uint32_t parameters{};
    std::uint32_t techniques{};
};

struct D3dxEffectParamDesc {
    std::uint32_t class_{};
    std::uint32_t type_{};
    std::uint32_t rows{};
    std::uint32_t columns{};
    std::uint32_t elements{};
    std::uint32_t annotations{};
    std::uint32_t struct_members{};
    std::uint32_t flags{};
    std::uint32_t bytes{};
};

struct D3dxEffectParamDescResult {
    Status status{};
    D3dxEffectParamDesc desc{};
    rust::Vec<std::uint8_t> name{};
    rust::Vec<std::uint8_t> semantic{};
};

struct D3dxEffectTechniqueDesc {
    std::uint32_t passes{};
    std::uint32_t annotations{};
};

struct D3dxEffectTechniqueDescResult {
    Status status{};
    D3dxEffectTechniqueDesc desc{};
    rust::Vec<std::uint8_t> name{};
};

struct D3dxEffectPassDesc {
    std::uint32_t annotations{};
    rust::Vec<std::uint8_t> vertex_shader{};
    rust::Vec<std::uint8_t> pixel_shader{};
};

struct D3dxEffectPassDescResult {
    Status status{};
    D3dxEffectPassDesc desc{};
    rust::Vec<std::uint8_t> name{};
};

struct D3dxEffectShadersResult {
    Status status{};
    rust::Vec<std::uint32_t> vertex{};
    rust::Vec<std::uint32_t> pixel{};
};

enum class D3dxEffectCommandKind : std::uint8_t {
    SetRenderState = 0,
    SetTextureStageState = 1,
    SetSamplerState = 2,
    SetTransform = 3,
    SetTexture = 4,
    SetVertexShader = 5,
    SetPixelShader = 6,
    SetVertexShaderConstantF = 7,
    SetPixelShaderConstantF = 8,
    SetFVF = 9,
};

struct D3dxEffectCommand {
    D3dxEffectCommandKind kind{};
    std::uint32_t index{};
    std::uint32_t state{};
    std::uint32_t value{};
    std::uint32_t offset{};
    std::uint32_t count{};
};

struct D3dxEffectRunResult {
    Status status{};
    rust::Vec<D3dxEffectCommand> commands{};
    rust::Vec<float> values{};
    bool reserved{};
    bool bindings_changed{};
};

struct D3dxEffectTextureSetResult {
    Status status{};
    std::uint32_t previous{};
    bool shared{};
};

struct D3dxTextureRefCounts {
    std::uint32_t first{};
    std::uint32_t second{};
};

struct D3dxSemantic {
    std::uint32_t usage{};
    std::uint32_t usage_index{};
};

struct D3dxSemanticsResult {
    Status status{};
    rust::Vec<D3dxSemantic> semantics{};
};

struct D3dxProfilesResult {
    Status status{};
    rust::String vertex{};
    rust::String pixel{};
};

struct D3dxMatrixResult {
    Status status{};
    std::array<float, 16> values{};
};

struct D3dxMatrixInverseResult {
    Status status{};
    bool valid{};
    float determinant{};
    std::array<float, 16> values{};
};

struct D3d9TextureDescriptor {
    std::uint32_t format{};
    std::uint32_t resource_type{};
    std::uint32_t usage{};
    std::uint32_t pool{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t depth{};
    std::uint32_t levels{};
};

struct D3d9SurfaceDescriptor {
    std::uint32_t format{};
    std::uint32_t resource_type{};
    std::uint32_t usage{};
    std::uint32_t pool{};
    std::uint32_t multisample_type{};
    std::uint32_t multisample_quality{};
    std::uint32_t width{};
    std::uint32_t height{};
};

struct D3d9LevelDescriptor {
    std::uint32_t format{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t depth{};
    std::uint32_t levels{};
};

struct D3d9TextureDescriptorResult {
    Status status{};
    D3d9TextureDescriptor descriptor{};
};

struct D3d9SurfaceDescriptorResult {
    Status status{};
    D3d9SurfaceDescriptor descriptor{};
};

struct D3d9CpuTextureLevelResult {
    Status status{};
    std::uint32_t pitch{};
    std::uint32_t size{};
    std::uint64_t generation{};
};

struct D3d9LevelDescriptorResult {
    Status status{};
    D3d9LevelDescriptor descriptor{};
};

struct D3d9LockRect {
    std::int32_t left{};
    std::int32_t top{};
    std::int32_t right{};
    std::int32_t bottom{};
};

struct D3d9Rect {
    std::int32_t left{};
    std::int32_t top{};
    std::int32_t right{};
    std::int32_t bottom{};
};

struct D3d9LockBox {
    std::uint32_t left{};
    std::uint32_t top{};
    std::uint32_t right{};
    std::uint32_t bottom{};
    std::uint32_t front{};
    std::uint32_t back{};
};

struct D3d9LevelLockRequest {
    std::uint32_t face{};
    std::uint32_t level{};
    bool volume{};
    bool full_region{};
    D3d9LockRect rect{};
    D3d9LockBox volume_box{};
    std::uint32_t flags{};
};

struct D3d9LevelLockResult {
    Status status{};
    std::uint32_t pitch{};
    std::uint32_t slice_pitch{};
    std::uint32_t offset{};
    std::uint32_t size{};
    std::uint32_t total{};
};

struct D3d9PrivateDataResult {
    Status status{};
    bool found{};
    rust::Vec<std::uint8_t> data{};
};

struct D3d9VertexElement {
    std::uint16_t stream{};
    std::uint16_t offset{};
    std::uint8_t element_type{};
    std::uint8_t method{};
    std::uint8_t usage{};
    std::uint8_t usage_index{};
};

struct D3d9GlDrawTrace {
    std::uint32_t primitive{};
    std::uint32_t primitives{};
    bool indexed{};
    bool inline_geometry{};
    std::uint32_t start{};
    std::int32_t base_vertex{};
    std::uint32_t min_vertex{};
    std::uint32_t num_vertices{};
    std::uint32_t up_stride{};
    std::uint32_t up_index_format{};
    std::uint32_t mutation_sample{};
    bool raster_applied{};
    bool gl_blend_enabled{};
    std::array<std::uint32_t, 4> gl_blend_factors{};
    std::array<std::uint32_t, 2> gl_blend_ops{};
    std::array<float, 4> gl_blend_color{};
    std::array<std::uint8_t, 4> gl_color_masks{};
    bool gl_depth_enabled{};
    bool gl_depth_write{};
    std::uint32_t gl_depth_func{};
    bool gl_cull_enabled{};
    std::uint32_t gl_front_face{};
    std::uint32_t gl_cull_face{};
    bool gl_scissor_enabled{};
    std::array<std::uint32_t, 4> gl_scissor_rect{};
    bool gl_stencil_enabled{};
    std::uint32_t framebuffer{};
    std::uint32_t color_object{};
    std::uint32_t depth_object{};
    std::uint32_t color_resource{};
    std::uint32_t color_face{};
    std::uint32_t color_level{};
    std::uint32_t depth_format{};
    std::array<std::uint32_t, 20> resolved_textures{};
    std::uint32_t format{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t sampled{};
    std::uint32_t bound{};
    std::uint32_t unbound{};
    std::uint32_t program{};
    StatusCode result{};
    std::uint32_t session{};
    std::uint32_t geometry{};
    bool may_have_submitted{};
    std::uint32_t gl_error{};
};

struct D3d9Bindings {
    std::array<std::uint32_t, 16> textures{};
    std::array<std::uint32_t, 4> vertex_textures{};
    std::array<std::uint32_t, 16> streams{};
    std::uint32_t indices{};
    std::uint32_t vertex_shader{};
    std::uint32_t pixel_shader{};
    std::uint32_t declaration{};
};

struct D3d9BindingsResult {
    Status status{};
    D3d9Bindings live{};
    D3d9Bindings recording{};
    bool recording_active{};
};

struct D3d9BindingSnapshot {
    D3d9Bindings live{};
    D3d9Bindings recording{};
    bool recording_active{};
    std::uint32_t render_target{};
    std::uint32_t depth_stencil{};
};

struct D3d9BlockBindingsResult {
    Status status{};
    D3d9Bindings bindings{};
};

struct D3d9ScissorResult {
    Status status{};
    std::int32_t left{};
    std::int32_t top{};
    std::int32_t right{};
    std::int32_t bottom{};
};

struct D3d9StreamResult {
    Status status{};
    std::uint32_t buffer{};
    std::uint32_t offset{};
    std::uint32_t stride{};
};

struct D3d9LightResult {
    Status status{};
    std::uint32_t light_type{};
    rust::Vec<float> values{};
};

struct D3d9DeclarationResult {
    Status status{};
    rust::Vec<D3d9VertexElement> elements{};
};

rust::Box<D3d9Device> new_d3d9_device();
ValueResult d3d9_available_texture_mem(const D3d9Device &device);
D3d9CreateResult d3d9_create_device(D3d9Device &device, const D3d9DeviceRequest &request);
D3d9CreationParametersResult d3d9_creation_parameters(const D3d9Device &device);
Status d3d9_set_render_state(D3d9Device &device, std::uint32_t state, std::uint32_t value);
ValueResult d3d9_get_render_state(const D3d9Device &device, std::uint32_t state);
Status d3d9_set_texture_stage_state(D3d9Device &device, std::uint32_t stage, std::uint32_t state,
                                    std::uint32_t value);
ValueResult d3d9_get_texture_stage_state(const D3d9Device &device, std::uint32_t stage,
                                         std::uint32_t state);
Status d3d9_set_sampler_state(D3d9Device &device, std::uint32_t sampler, std::uint32_t state,
                              std::uint32_t value);
ValueResult d3d9_get_sampler_state(const D3d9Device &device, std::uint32_t sampler,
                                   std::uint32_t state);
Status d3d9_set_transform(D3d9Device &device, std::uint32_t state, rust::Slice<const float> values);
FloatValuesResult d3d9_get_transform(const D3d9Device &device, std::uint32_t state);
Status d3d9_multiply_transform(D3d9Device &device, std::uint32_t state,
                               rust::Slice<const float> values);
Status d3d9_set_viewport(D3d9Device &device, const Viewport &viewport);
ViewportResult d3d9_get_viewport(const D3d9Device &device);
Status d3d9_set_scissor(D3d9Device &device, std::int32_t left, std::int32_t top, std::int32_t right,
                        std::int32_t bottom);
D3d9ScissorResult d3d9_get_scissor(const D3d9Device &device);
Status d3d9_set_material(D3d9Device &device, rust::Slice<const float> values);
FloatValuesResult d3d9_get_material(const D3d9Device &device);
Status d3d9_set_light(D3d9Device &device, std::uint32_t index, std::uint32_t light_type,
                      rust::Slice<const float> values);
D3d9LightResult d3d9_get_light(const D3d9Device &device, std::uint32_t index);
Status d3d9_set_light_enable(D3d9Device &device, std::uint32_t index, bool enable);
ValueResult d3d9_get_light_enable(const D3d9Device &device, std::uint32_t index);
Status d3d9_set_clip_plane(D3d9Device &device, std::uint32_t index,
                           rust::Slice<const float> values);
FloatValuesResult d3d9_get_clip_plane(const D3d9Device &device, std::uint32_t index);
Status d3d9_set_texture(D3d9Device &device, std::uint32_t stage, std::uint32_t id);
ValueResult d3d9_get_texture(const D3d9Device &device, std::uint32_t stage);
Status d3d9_set_stream_source(D3d9Device &device, std::uint32_t stream, std::uint32_t buffer,
                              std::uint32_t offset, std::uint32_t stride);
D3d9StreamResult d3d9_get_stream_source(const D3d9Device &device, std::uint32_t stream);
Status d3d9_set_stream_freq(D3d9Device &device, std::uint32_t stream, std::uint32_t divider);
ValueResult d3d9_get_stream_freq(const D3d9Device &device, std::uint32_t stream);
Status d3d9_set_indices(D3d9Device &device, std::uint32_t id);
ValueResult d3d9_get_indices(const D3d9Device &device);
ValueResult d3d9_create_fvf_declaration(D3d9Device &device, std::uint32_t fvf);
Status d3d9_set_fvf_binding(D3d9Device &device, std::uint32_t handle, std::uint32_t fvf);
ValueResult d3d9_get_fvf(const D3d9Device &device);
ValueResult d3d9_create_vertex_declaration(D3d9Device &device,
                                           rust::Slice<const D3d9VertexElement> elements);
Status d3d9_destroy_declaration(D3d9Device &device, std::uint32_t handle);
D3d9DeclarationResult d3d9_declaration_elements(const D3d9Device &device, std::uint32_t handle);
Status d3d9_set_vertex_declaration(D3d9Device &device, std::uint32_t handle);
ValueResult d3d9_get_vertex_declaration(const D3d9Device &device);
ValueResult d3d9_create_shader(D3d9Device &device, bool pixel,
                               rust::Slice<const std::uint32_t> code);
D3d9GlslSourceResult d3d9_translate_glsl_source(bool pixel, rust::Slice<const std::uint32_t> code,
                                                D3d9GlslVariant variant);
Status d3d9_destroy_shader(D3d9Device &device, bool pixel, std::uint32_t handle);
Status d3d9_set_shader(D3d9Device &device, bool pixel, std::uint32_t handle);
ValueResult d3d9_get_shader(const D3d9Device &device, bool pixel);
ValuesResult d3d9_shader_function(const D3d9Device &device, bool pixel, std::uint32_t handle);
ValueResult d3d9_shader_size(const D3d9Device &device, bool pixel, std::uint32_t handle);
Status d3d9_set_shader_constants_f(D3d9Device &device, bool pixel, std::uint32_t start,
                                   rust::Slice<const float> values);
FloatValuesResult d3d9_get_shader_constants_f(const D3d9Device &device, bool pixel,
                                              std::uint32_t start, std::uint32_t count);
Status d3d9_set_shader_constants_i(D3d9Device &device, bool pixel, std::uint32_t start,
                                   rust::Slice<const std::int32_t> values);
ValuesResult d3d9_get_shader_constants_i(const D3d9Device &device, bool pixel, std::uint32_t start,
                                         std::uint32_t count);
Status d3d9_set_shader_constants_b(D3d9Device &device, bool pixel, std::uint32_t start,
                                   rust::Slice<const std::uint32_t> values);
ValuesResult d3d9_get_shader_constants_b(const D3d9Device &device, bool pixel, std::uint32_t start,
                                         std::uint32_t count);
ValueResult d3d9_create_state_block(D3d9Device &device, std::uint32_t block_type);
Status d3d9_begin_state_block(D3d9Device &device);
ValueResult d3d9_end_state_block(D3d9Device &device);
Status d3d9_capture_state_block(D3d9Device &device, std::uint32_t handle);
Status d3d9_apply_state_block(D3d9Device &device, std::uint32_t handle);
Status d3d9_destroy_state_block(D3d9Device &device, std::uint32_t handle);
D3d9BlockBindingsResult d3d9_state_block_bindings(const D3d9Device &device, std::uint32_t handle);
D3d9BindingSnapshot d3d9_current_bindings(const D3d9Device &device);
void d3d9_note_binding_refresh(bool unchanged, bool effect_pass);
void d3d9_note_gl_present(D3d9Device &device);
void d3d9_record_gl_draw(const D3d9Device &device, const D3d9GlDrawTrace &trace);
bool d3d9_gl_draw_readback_requested(const D3d9Device &device);
bool d3d9_gl_force_flat_fragment_requested(const D3d9Device &device);
std::uint32_t guest_status_hresult(const Status &status);
rust::Box<GuestTexture> new_guest_texture();
D3d9GuestTextureCreateResult guest_texture_prepare_create(std::size_t callbacks, std::uint32_t out,
                                                          std::uint32_t width, std::uint32_t height,
                                                          std::uint32_t levels, std::uint32_t usage,
                                                          std::uint32_t format, std::uint32_t pool,
                                                          bool shared_handle);
D3d9GuestSurfaceCreateResult
guest_surface_prepare_create(std::size_t callbacks, std::uint32_t out, std::uint32_t width,
                             std::uint32_t height, std::uint32_t format, bool offscreen,
                             std::uint32_t pool_or_multisample, std::uint32_t quality,
                             bool lockable_or_discard, std::uint32_t usage, bool shared_handle);
D3d9GuestRectRequestResult guest_rect_prepare(std::size_t callbacks, std::uint32_t out,
                                              std::uint32_t rect, std::uint32_t level,
                                              std::uint32_t flags);
Status guest_rect_lock(GuestTexture &state, D3d9Resource &resource, std::size_t callbacks,
                       const D3d9GuestRectRequest &request, std::uint32_t out);
Status guest_rect_prepare_unlock(const GuestTexture &state, std::size_t callbacks,
                                 std::uint32_t level);
Status guest_rect_unlock(GuestTexture &state, D3d9Resource &resource, std::size_t callbacks,
                         std::uint32_t level);
Status guest_texture_release(GuestTexture &state, std::size_t callbacks);
Status guest_surface_desc(const D3d9Resource &resource, std::size_t callbacks, std::uint32_t out,
                          std::uint32_t level, bool texture_view);
rust::Box<GuestBuffer> new_guest_buffer();
rust::Box<GuestBufferBudget> new_guest_buffer_budget();
D3d9GuestBufferCreateResult guest_buffer_prepare_create(std::size_t callbacks, std::uint32_t out,
                                                        bool vertex, std::uint32_t length,
                                                        std::uint32_t usage,
                                                        std::uint32_t format_or_fvf,
                                                        std::uint32_t pool, bool shared_handle);
Status guest_publish_interface(std::size_t callbacks, std::uint32_t out, std::uint32_t view);
Status guest_buffer_lock(GuestBuffer &buffer, GuestBufferBudget &budget, D3d9Resource &resource,
                         std::size_t callbacks, std::uint32_t offset, std::uint32_t size,
                         std::uint32_t out, std::uint32_t flags);
Status guest_buffer_unlock(GuestBuffer &buffer, GuestBufferBudget &budget, D3d9Resource &resource,
                           std::size_t callbacks);
Status guest_buffer_sync(GuestBuffer &buffer, D3d9Resource &resource, std::size_t callbacks);
Status guest_buffer_release(GuestBuffer &buffer, GuestBufferBudget &budget, std::size_t callbacks);
Status guest_buffer_descriptor(const D3d9Resource &resource, std::size_t callbacks,
                               std::uint32_t out, bool vertex);
rust::Box<D3d9Resource> new_d3d9_resource();
Status d3d9_create_buffer(const D3d9Device &device, D3d9Resource &resource,
                          const D3d9BufferRequest &request);
D3d9TextureCreateResult d3d9_create_texture(const D3d9Device &device, D3d9Resource &resource,
                                            const D3d9TextureRequest &request);
Status d3d9_create_surface(const D3d9Device &device, D3d9Resource &resource,
                           const D3d9SurfaceRequest &request);
D3dxImageInfoResult d3d9_d3dx_image_info(rust::Slice<const std::uint8_t> bytes);
D3dxCreateResult d3d9_d3dx_create_texture(const D3d9Device &device, D3d9Resource &resource,
                                          const D3dxCreateRequest &request,
                                          rust::Slice<const std::uint8_t> bytes);
D3dxSurfaceReadResult d3d9_d3dx_surface_read(D3d9Device &device, D3d9Resource &resource,
                                             std::uint32_t face, std::uint32_t level,
                                             const D3d9Rect &rect, bool rect_present,
                                             std::uint32_t color_key);
// Lets both levels use the same bytes; false when they differ in format or size.
bool d3d9_d3dx_surface_share(D3d9Resource &target, std::uint32_t face, std::uint32_t level,
                             const D3d9Resource &source, std::uint32_t source_face,
                             std::uint32_t source_level);
Status d3d9_d3dx_surface_store(D3d9Device &device, D3d9Resource &resource, std::uint32_t face,
                               std::uint32_t level, const D3d9Rect &rect, bool rect_present,
                               const D3dxSurfaceData &snapshot, std::uint32_t filter);
Status d3d9_store_render_target_data(D3d9Resource &resource, std::uint32_t face,
                                     std::uint32_t level, std::uint32_t width, std::uint32_t height,
                                     std::uint32_t format, const std::vector<std::uint8_t> &bytes);
D3dxBytesResult d3d9_d3dx_save_surface(D3d9Device &device, D3d9Resource &resource,
                                       std::uint32_t face, std::uint32_t level,
                                       const D3d9Rect &rect, bool rect_present,
                                       std::uint32_t format);
D3dxBytesResult d3d9_d3dx_save_pixels(const D3dxSurfaceData &pixels, const D3d9Rect &rect,
                                      bool rect_present, std::uint32_t format);
D3dxBytesResult d3d9_d3dx_save_texture(D3d9Device &device, D3d9Resource &resource,
                                       std::uint32_t format);
rust::Box<D3dxConstantTable> new_d3dx_constant_table();
D3dxConstantTableDesc d3dx_constant_table_info(const D3dxConstantTable &table);
D3dxConstantTableResult d3dx_constant_table_create(D3dxConstantTable &table,
                                                   rust::Slice<const std::uint32_t> code);
D3dxConstantDescResult d3dx_constant_table_desc(const D3dxConstantTable &table, std::uint32_t node);
std::int32_t d3dx_constant_table_find(const D3dxConstantTable &table, std::uint32_t parent,
                                      rust::Slice<const std::uint8_t> name);
std::int32_t d3dx_constant_table_constant(const D3dxConstantTable &table, std::uint32_t parent,
                                          std::uint32_t index);
std::int32_t d3dx_constant_table_element(const D3dxConstantTable &table, std::uint32_t node,
                                         std::uint32_t index);
std::uint32_t d3dx_constant_table_sampler(const D3dxConstantTable &table, std::uint32_t node);
Status d3dx_constant_table_apply(D3d9Device &device, const D3dxConstantTable &table,
                                 std::uint32_t node, std::uint32_t setter,
                                 rust::Slice<const std::uint8_t> data);
Status d3dx_constant_table_defaults(D3d9Device &device, const D3dxConstantTable &table);
std::uint64_t d3dx_constant_table_input_size(const D3dxConstantTable &table, std::uint32_t node,
                                             std::uint32_t setter, std::uint64_t requested_bytes);
std::uint32_t d3dx_shader_version(rust::Slice<const std::uint32_t> code);
D3dxSemanticsResult d3dx_shader_input_semantics(rust::Slice<const std::uint32_t> code);
D3dxProfilesResult d3dx_shader_profiles(const D3d9Device &device);
D3dxMatrixResult d3dx_matrix_multiply(rust::Slice<const float> a, rust::Slice<const float> b);
D3dxMatrixResult d3dx_matrix_transpose(rust::Slice<const float> a);
D3dxMatrixInverseResult d3dx_matrix_inverse(rust::Slice<const float> a);
rust::Box<D3dxEffect> new_d3dx_effect();
rust::Box<D3dxEffectPool> new_d3dx_effect_pool();
std::uint32_t d3dx_effect_pool_id(const D3dxEffectPool &pool);
D3dxEffectCreateResult d3dx_effect_create(D3dxEffect &effect, D3d9Device &device,
                                          rust::Slice<const std::uint8_t> bytes,
                                          std::uint32_t flags);
Status d3dx_effect_join_pool(D3dxEffect &effect, const D3dxEffectPool &pool,
                             std::uint32_t device_id);
D3dxEffectDescResult d3dx_effect_desc(const D3dxEffect &effect);
D3dxEffectParamDescResult d3dx_effect_param_desc(const D3dxEffect &effect, std::uint32_t handle);
D3dxBytesResult d3dx_effect_param_name(const D3dxEffect &effect, std::uint32_t handle);
D3dxBytesResult d3dx_effect_param_semantic(const D3dxEffect &effect, std::uint32_t handle);
D3dxEffectTechniqueDescResult d3dx_effect_technique_desc(const D3dxEffect &effect,
                                                         std::uint32_t handle);
D3dxEffectPassDescResult d3dx_effect_pass_desc(const D3dxEffect &effect, std::uint32_t handle);
D3dxBytesResult d3dx_effect_pass_shader(const D3dxEffect &effect, std::uint32_t handle, bool pixel);
std::uint32_t d3dx_effect_find(const D3dxEffect &effect, std::uint32_t parent,
                               rust::Slice<const std::uint8_t> name, std::uint32_t kind);
std::uint32_t d3dx_effect_enum(const D3dxEffect &effect, std::uint32_t parent, std::uint32_t index,
                               std::uint32_t kind);
Status d3dx_effect_set(D3dxEffect &effect, std::uint32_t handle, std::uint32_t setter,
                       rust::Slice<const std::uint8_t> data);
Status d3dx_effect_set_raw(D3dxEffect &effect, std::uint32_t handle, std::uint32_t offset,
                           rust::Slice<const std::uint8_t> data);
D3dxBytesResult d3dx_effect_get(const D3dxEffect &effect, std::uint32_t handle, std::uint32_t kind);
D3dxEffectTextureSetResult d3dx_effect_set_texture(D3dxEffect &effect, std::uint32_t handle,
                                                   std::uint32_t id);
ValueResult d3dx_effect_texture(const D3dxEffect &effect, std::uint32_t handle);
D3dxTextureRefCounts d3dx_effect_texture_ref_counts(const D3dxEffect &effect, std::uint32_t first,
                                                    std::uint32_t second);
D3dxTextureRefCounts d3dx_effect_pool_texture_ref_counts(const D3dxEffectPool &pool,
                                                         std::uint32_t first, std::uint32_t second);
Status d3dx_effect_set_technique(D3dxEffect &effect, std::uint32_t handle);
std::uint32_t d3dx_effect_current_technique(const D3dxEffect &effect);
Status d3dx_effect_validate_technique(const D3dxEffect &effect, std::uint32_t handle);
std::uint32_t d3dx_effect_find_next_valid(const D3dxEffect &effect, std::uint32_t handle);
bool d3dx_effect_is_parameter_used(const D3dxEffect &effect, std::uint32_t param,
                                   std::uint32_t tech);
std::uint32_t d3dx_effect_flags(const D3dxEffect &effect, std::uint32_t handle);
std::uint32_t d3dx_effect_pool_id_of(const D3dxEffect &effect);
D3dxEffectShadersResult d3dx_effect_prepare_shaders(D3dxEffect &effect, D3d9Device &device);
ValueResult d3dx_effect_begin(D3dxEffect &effect, D3d9Device &device, std::uint32_t flags);
D3dxEffectRunResult d3dx_effect_begin_pass(D3dxEffect &effect, D3d9Device &device,
                                           std::uint32_t index);
D3dxEffectRunResult d3dx_effect_commit(D3dxEffect &effect, D3d9Device &device);
Status d3dx_effect_batch_finish(D3dxEffect &effect, bool ok);
void d3dx_effect_recycle(D3dxEffect &effect, rust::Vec<D3dxEffectCommand> commands,
                         rust::Vec<float> values);
bool d3dx_effect_batch_active(const D3dxEffect &effect);
Status d3dx_effect_set_state_manager(D3dxEffect &effect, bool active);
Status d3dx_effect_end_pass(D3dxEffect &effect);
Status d3dx_effect_end(D3dxEffect &effect, D3d9Device &device);
Status d3dx_effect_on_lost(D3dxEffect &effect, D3d9Device &device);
Status d3dx_effect_on_reset(D3dxEffect &effect, D3d9Device &device);
void d3dx_effect_release(D3dxEffect &effect);
rust::Vec<std::uint32_t> d3dx_effect_texture_refs(const D3dxEffect &effect);
rust::Vec<std::uint32_t> d3dx_effect_pool_texture_refs(const D3dxEffectPool &pool);
D3d9BindingsResult d3dx_effect_saved_bindings(const D3dxEffect &effect);
void d3dx_effect_shutdown(D3dxEffect &effect, D3d9Device &device);
ValueResult d3d9_resource_type(const D3d9Resource &resource);
D3d9BufferDescriptorResult d3d9_buffer_descriptor(const D3d9Resource &resource);
rust::Slice<const std::uint8_t> d3d9_buffer_bytes(const D3d9Resource &resource);
D3d9TextureDescriptorResult d3d9_texture_descriptor(const D3d9Resource &resource);
D3d9SurfaceDescriptorResult d3d9_surface_descriptor(const D3d9Resource &resource);
D3d9LevelDescriptorResult d3d9_texture_level_descriptor(const D3d9Resource &resource,
                                                        std::uint32_t face, std::uint32_t level);
D3d9LevelDescriptorResult d3d9_texture_volume_descriptor(const D3d9Resource &resource,
                                                         std::uint32_t level);
D3d9LevelLockResult d3d9_level_lock_prepare(D3d9Resource &resource,
                                            const D3d9LevelLockRequest &request);
D3d9LevelLockResult d3d9_level_lock_commit(D3d9Resource &resource,
                                           const D3d9LevelLockRequest &request);
// Immutable storage of one level, shared rather than copied. Null when empty.
std::shared_ptr<const std::vector<std::uint8_t>>
d3d9_level_shared_bytes(const D3d9Resource &resource, std::uint32_t face, std::uint32_t level);
rust::Slice<const std::uint8_t> d3d9_level_bytes(const D3d9Resource &resource, std::uint32_t face,
                                                 std::uint32_t level);
D3d9CpuTextureLevelResult d3d9_cpu_texture_snapshot_level(const D3d9Resource &resource,
                                                          std::uint32_t level);
D3d9CpuTextureLevelResult d3d9_cpu_texture_snapshot_face_level(const D3d9Resource &resource,
                                                               std::uint32_t face,
                                                               std::uint32_t level);
D3d9BufferUnlockResult d3d9_level_unlock(D3d9Resource &resource, std::uint32_t face,
                                         std::uint32_t level,
                                         rust::Slice<const std::uint8_t> bytes);
ValueResult d3d9_set_priority(D3d9Resource &resource, std::uint32_t priority);
ValueResult d3d9_priority(const D3d9Resource &resource);
ValueResult d3d9_set_lod(D3d9Resource &resource, std::uint32_t lod);
ValueResult d3d9_lod(const D3d9Resource &resource);
Status d3d9_set_private_data(D3d9Resource &resource, std::uint32_t view,
                             rust::Slice<const std::uint8_t> guid,
                             rust::Slice<const std::uint8_t> data, std::uint32_t flags);
D3d9PrivateDataResult d3d9_get_private_data(const D3d9Resource &resource, std::uint32_t view,
                                            rust::Slice<const std::uint8_t> guid);
Status d3d9_free_private_data(D3d9Resource &resource, std::uint32_t view,
                              rust::Slice<const std::uint8_t> guid);
Status d3d9_add_dirty_rect(D3d9Resource &resource, std::uint32_t face, std::uint32_t level,
                           bool full_region, const D3d9LockRect &rect);
Status d3d9_add_dirty_box(D3d9Resource &resource, std::uint32_t level, bool full_region,
                          const D3d9LockBox &bounds);
Status d3d9_preload(D3d9Resource &resource);
Status d3d9_set_autogen_filter(D3d9Resource &resource, std::uint32_t filter);
ValueResult d3d9_get_autogen_filter(const D3d9Resource &resource);
Status d3d9_generate_mips(D3d9Resource &resource);
ValueResult d3d9_autogen_capable(const D3d9Resource &resource);
ValueResult d3d9_format_autogen_capable(std::uint32_t format);
Status d3d9_upload_buffer(D3d9Resource &resource);
Status d3d9_upload_level(D3d9Resource &resource, std::uint32_t face, std::uint32_t level);
Status d3d9_readback_level(D3d9Resource &resource, std::uint32_t face, std::uint32_t level);
Status d3d9_readback_level_if_stale(D3d9Resource &resource, std::uint32_t face,
                                    std::uint32_t level);
Status d3d9_register_resource_view(D3d9Device &device, std::uint32_t id,
                                   const D3d9Resource &resource, std::uint32_t face,
                                   std::uint32_t level, bool volume);
Status d3d9_register_implicit_targets(D3d9Device &device, std::uint32_t backbuffer,
                                      std::uint32_t depth);
Status d3d9_begin_scene(D3d9Device &device);
Status d3d9_end_scene(D3d9Device &device);
bool d3d9_in_scene(const D3d9Device &device);
Status d3d9_flush(D3d9Device &device);
Status d3d9_set_render_target(D3d9Device &device, std::uint32_t index, std::uint32_t id,
                              std::uint32_t face, std::uint32_t level, bool volume,
                              bool multiple_render_targets);
Status d3d9_set_depth_stencil(D3d9Device &device, std::uint32_t id, std::uint32_t face,
                              std::uint32_t level, bool volume);
ValueResult d3d9_get_render_target(const D3d9Device &device, std::uint32_t index);
ValueResult d3d9_get_depth_stencil(const D3d9Device &device);
Status d3d9_clear(D3d9Device &device, std::uint32_t flags, std::uint32_t color, float z,
                  std::uint32_t stencil, rust::Slice<const D3d9Rect> rects);
Status d3d9_draw_primitive(D3d9Device &device, std::uint32_t primitive, std::uint32_t start_vertex,
                           std::uint32_t primitive_count);
Status d3d9_draw_indexed_primitive(D3d9Device &device, std::uint32_t primitive,
                                   std::int32_t base_vertex, std::uint32_t min_index,
                                   std::uint32_t num_vertices, std::uint32_t start_index,
                                   std::uint32_t primitive_count);
Status d3d9_draw_primitive_up(D3d9Device &device, std::uint32_t primitive,
                              std::uint32_t primitive_count,
                              rust::Slice<const std::uint8_t> vertices, std::uint32_t stride);
Status d3d9_draw_indexed_primitive_up(D3d9Device &device, std::uint32_t primitive,
                                      std::uint32_t min_vertex, std::uint32_t num_vertices,
                                      std::uint32_t primitive_count,
                                      rust::Slice<const std::uint8_t> indices,
                                      std::uint32_t index_format,
                                      rust::Slice<const std::uint8_t> vertices,
                                      std::uint32_t stride);
Status d3d9_stretch_rect(D3d9Device &device, std::uint32_t src,
                         rust::Slice<const D3d9Rect> src_rect, std::uint32_t dst,
                         rust::Slice<const D3d9Rect> dst_rect, std::uint32_t filter);
Status d3d9_update_surface(D3d9Device &device, D3d9Resource &source, std::uint32_t src_face,
                           std::uint32_t src_level, rust::Slice<const D3d9Rect> src_rect,
                           D3d9Resource &destination, std::uint32_t dst_face,
                           std::uint32_t dst_level, std::int32_t dst_x, std::int32_t dst_y);
Status d3d9_update_texture(D3d9Device &device, D3d9Resource &source, D3d9Resource &destination);
Status d3d9_get_render_target_data(D3d9Device &device, std::uint32_t src, D3d9Resource &destination,
                                   std::uint32_t dst_face, std::uint32_t dst_level);
Status d3d9_color_fill(D3d9Device &device, std::uint32_t dst, rust::Slice<const D3d9Rect> rect,
                       std::uint32_t color);
ValueResult d3d9_create_query(D3d9Device &device, std::uint32_t kind);
Status d3d9_destroy_query(D3d9Device &device, std::uint32_t handle);
ValueResult d3d9_query_type(const D3d9Device &device, std::uint32_t handle);
ValueResult d3d9_query_data_size(std::uint32_t kind);
Status d3d9_query_issue(D3d9Device &device, std::uint32_t handle, std::uint32_t flags);
ValueResult d3d9_query_get_data(D3d9Device &device, std::uint32_t handle,
                                rust::Slice<std::uint8_t> data, std::uint32_t size,
                                std::uint32_t flags);
Status d3d9_register_resource(D3d9Device &device, std::uint32_t id, const D3d9Resource &resource);
Status d3d9_unregister_resource(D3d9Device &device, std::uint32_t id);
ValuesResult d3d9_registered_resource_ids(const D3d9Device &device);
D3d9ResetResult d3d9_reset(D3d9Device &device, const D3d9ResetRequest &request);
ValueResult d3d9_test_cooperative_level(D3d9Device &device);
Status d3d9_prepare_resource_reset(D3d9Device &device, std::uint32_t id,
                                   const D3d9Resource &resource);
Status d3d9_reset_ready(D3d9Device &device);
void d3d9_commit_resource_reset(D3d9Device &device, std::uint32_t id, D3d9Resource &resource);
D3d9ResetResult d3d9_finish_reset(D3d9Device &device);
Status d3d9_abort_reset(D3d9Device &device);
D3d9FrameResult d3d9_present(D3d9Device &device, rust::Slice<const D3d9Rect> src_rect,
                             rust::Slice<const D3d9Rect> dst_rect);
D3d9FrameResult d3d9_present_deferred(D3d9Device &device, rust::Slice<const D3d9Rect> src_rect,
                                      rust::Slice<const D3d9Rect> dst_rect);
D3d9FrameResult d3d9_present_readback(const D3d9Device &device);
FrameHandoffResult d3d9_present_handoff(D3d9Device &device, rust::Slice<const D3d9Rect> src_rect,
                                        rust::Slice<const D3d9Rect> dst_rect);
std::uint32_t present_lease_ready(std::size_t lease);
void release_present_lease(std::size_t lease);
void d3d9_commit_present(D3d9Device &device);
D3d9SurfaceDescriptorResult d3d9_backbuffer_descriptor(const D3d9Device &device);
D3d9SurfaceDescriptorResult d3d9_depthbuffer_descriptor(const D3d9Device &device);
ValueResult d3d9_number_of_swap_chains(const D3d9Device &device);
D3d9DisplayModeResult d3d9_display_mode(const D3d9Device &device,
                                        const D3d9DisplayModeRequest &request);
D3d9PresentParams d3d9_effective_present(const D3d9Device &device);
D3d9CapsResult d3d9_device_caps(const D3d9Device &device);
D3d9CapsResult d3d9_adapter_caps(std::uint32_t adapter);
D3d9AdapterIdentifierResult d3d9_adapter_identifier(std::uint32_t adapter);
Status d3d9_check_device_type(const D3d9CheckDeviceTypeRequest &request);
Status d3d9_check_device_format(const D3d9CheckDeviceFormatRequest &request);
ValueResult d3d9_check_device_multisample_type(const D3d9CheckMultiSampleRequest &request);
Status d3d9_check_depth_stencil_match(const D3d9CheckDepthStencilRequest &request);
Status d3d9_check_device_format_conversion(const D3d9CheckFormatConversionRequest &request);
AdapterInfoResult adapter_info();
void d3d9_native_sync_state(const D3d9Device &src, d3d9_gl::NativeD3d9Device &dst);
const d3d9_gl::NativeDeviceState &d3d9_native_state(const D3d9Device &device);

} // namespace recomp::d3d
