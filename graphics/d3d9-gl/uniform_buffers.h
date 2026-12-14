#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace d3d9_gl {

// Matches d3d9_glsl.rs's stage-disjoint bindings and shader/interface.rs.
// Full register banks are larger than many specialized GLSL blocks; binding
// a larger buffer is legal and avoids allocating on program changes.
struct UniformSnapshot {
    std::array<float, 512 * 4> vs_float{};
    std::array<float, 68> vs_params{};
    std::array<uint32_t, 64> vs_int{};
    std::array<uint32_t, 16> vs_bool{};
    std::array<float, 224 * 4> ps_float{};
    std::array<uint32_t, 28> ps_params{};
    std::array<uint32_t, 64> ps_int{};
    std::array<uint32_t, 16> ps_bool{};
    uint32_t viewport_width = 0, viewport_height = 0, target_height = 0;
    uint32_t alpha_test_enable = 0, alpha_test_func = 8, alpha_test_ref = 0;

    struct Bank {
        const void *data;
        size_t bytes;
    };
    std::array<Bank, 8> banks() const {
        return {{{vs_float.data(), sizeof(vs_float)},
                 {vs_params.data(), sizeof(vs_params)},
                 {vs_int.data(), sizeof(vs_int)},
                 {vs_bool.data(), sizeof(vs_bool)},
                 {ps_float.data(), sizeof(ps_float)},
                 {ps_params.data(), sizeof(ps_params)},
                 {ps_int.data(), sizeof(ps_int)},
                 {ps_bool.data(), sizeof(ps_bool)}}};
    }
};

inline uint32_t float_word(float value) {
    static_assert(sizeof(float) == sizeof(uint32_t), "GLSL float ABI");
    uint32_t word;
    std::memcpy(&word, &value, sizeof(word));
    return word;
}

namespace uniform_detail {
template <class Result> bool ok(const Result &r) {
    return r.status.code == decltype(r.status.code)::Ok;
}
template <class Result, class T, size_t N> bool copy(const Result &r, std::array<T, N> &out) {
    if (!ok(r) || r.values.size() != N)
        return false;
    for (size_t i = 0; i < N; ++i)
        out[i] = r.values[i];
    return true;
}
} // namespace uniform_detail

// Device is the existing D3d9HostDevice interface. Read live state on its
// owner thread (including effect and state-block changes), not setter history.
// No raw integer vertex inputs: the current GL attribute planner performs
// normalization itself. VSP.halfpix is zero because the GLSL translator
// applies its own half-pixel correction after the clip-space conversion.
// target_height, not viewport height, is used to convert window-space VPOS.
template <class Device>
bool capture_uniforms(const Device &device, uint32_t target_height, UniformSnapshot &out) {
    UniformSnapshot s;
    const auto vp = device.viewport();
    if (!uniform_detail::ok(vp) || !vp.viewport.width || !vp.viewport.height || !target_height ||
        uint64_t(vp.viewport.y) + vp.viewport.height > target_height)
        return false;
    s.viewport_width = vp.viewport.width;
    s.viewport_height = vp.viewport.height;
    s.target_height = target_height;
    if (!uniform_detail::copy(device.shader_constants_f(false, 0, 512), s.vs_float) ||
        !uniform_detail::copy(device.shader_constants_f(true, 0, 224), s.ps_float) ||
        !uniform_detail::copy(device.shader_constants_i(false, 0, 16), s.vs_int) ||
        !uniform_detail::copy(device.shader_constants_i(true, 0, 16), s.ps_int) ||
        !uniform_detail::copy(device.shader_constants_b(false, 0, 16), s.vs_bool) ||
        !uniform_detail::copy(device.shader_constants_b(true, 0, 16), s.ps_bool))
        return false;
    for (size_t i = 4; i < s.vs_params.size(); ++i)
        s.vs_params[i] = 1.f;

    // Same raster words as d3d9/draw.rs (no WGPU-specific full-detail override).
    constexpr uint32_t states[] = {24, 15, 25, 35, 28, 34, 36, 37, 38, 194};
    std::array<uint32_t, 10> values{};
    for (size_t i = 0; i < values.size(); ++i) {
        const auto r = device.render_state(states[i]);
        if (!uniform_detail::ok(r))
            return false;
        values[i] = r.value;
    }
    s.ps_params[0] = float_word(float(values[0] > 255 ? 255 : values[0]) / 255.f);
    s.ps_params[1] = values[1] ? values[2] : 8;
    s.alpha_test_enable = values[1] != 0;
    s.alpha_test_func = values[2];
    s.alpha_test_ref = values[0] > 255 ? 255 : values[0];
    s.ps_params[2] = values[3];
    s.ps_params[3] = values[4];
    constexpr uint32_t shifts[] = {16, 8, 0, 24};
    for (size_t i = 0; i < 4; ++i)
        s.ps_params[4 + i] = float_word(float((values[5] >> shifts[i]) & 255) / 255.f);
    s.ps_params[8] = values[6];
    s.ps_params[9] = values[7];
    s.ps_params[10] = values[8];
    s.ps_params[11] = float_word(values[9] ? 1.f : 0.f);
    for (uint32_t stage = 0; stage < 16; ++stage) {
        const auto r = device.sampler_state(stage, 8); // D3DSAMP_MIPMAPLODBIAS
        if (!uniform_detail::ok(r))
            return false;
        s.ps_params[12 + stage] = r.value;
    }
    out = s;
    return true;
}

#if defined(_WIN32)
#define D9_UNIFORM_CALL __stdcall
#else
#define D9_UNIFORM_CALL
#endif
struct UniformApi {
    void(D9_UNIFORM_CALL *gen_buffers)(int32_t, uint32_t *) = nullptr;
    void(D9_UNIFORM_CALL *delete_buffers)(int32_t, const uint32_t *) = nullptr;
    void(D9_UNIFORM_CALL *bind_buffer)(uint32_t, uint32_t) = nullptr;
    void(D9_UNIFORM_CALL *buffer_data)(uint32_t, ptrdiff_t, const void *, uint32_t) = nullptr;
    void(D9_UNIFORM_CALL *buffer_sub_data)(uint32_t, ptrdiff_t, ptrdiff_t, const void *) = nullptr;
    void(D9_UNIFORM_CALL *bind_buffer_base)(uint32_t, uint32_t, uint32_t) = nullptr;
    void(D9_UNIFORM_CALL *program_uniform_1f)(uint32_t, int32_t, float) = nullptr;
    void(D9_UNIFORM_CALL *program_uniform_2f)(uint32_t, int32_t, float, float) = nullptr;
    uint32_t(D9_UNIFORM_CALL *get_error)() = nullptr;
};
#undef D9_UNIFORM_CALL

inline bool load_uniform_api(void *(*resolve)(void *, const char *), void *context, UniformApi &out,
                             std::string &error) {
    UniformApi api;
    if (!resolve) {
        error = "null GL uniform resolver";
        return false;
    }
#define D9_LOAD(field, symbol)                                                                     \
    api.field = reinterpret_cast<decltype(api.field)>(resolve(context, "gl" symbol));              \
    if (!api.field) {                                                                              \
        error = "missing gl" symbol;                                                               \
        return false;                                                                              \
    }
    D9_LOAD(gen_buffers, "GenBuffers")
    D9_LOAD(delete_buffers, "DeleteBuffers")
    D9_LOAD(bind_buffer, "BindBuffer")
    D9_LOAD(buffer_data, "BufferData")
    D9_LOAD(buffer_sub_data, "BufferSubData")
    D9_LOAD(bind_buffer_base, "BindBufferBase")
    D9_LOAD(program_uniform_1f, "ProgramUniform1f")
    D9_LOAD(program_uniform_2f, "ProgramUniform2f")
    D9_LOAD(get_error, "GetError")
#undef D9_LOAD
    out = api;
    error.clear();
    return true;
}

enum class UniformStatus { ok, invalid_request, missing_entrypoint, creation_failed, driver_error };
struct UniformResult {
    UniformStatus status = UniformStatus::ok;
    uint32_t gl_error = 0;
};

// One set of 8 fixed-size UBOs per device/context. GL synchronizes updates
// with earlier draws (may stall; no persistent mapping or orphaning assumed).
// Explicit shutdown while current; no destructor GL calls after context loss.
// The owner must not mutate the buffers through another path.
class UniformBuffers {
  public:
    explicit UniformBuffers(UniformApi api) : api_(api) {}
    UniformBuffers(const UniformBuffers &) = delete;
    UniformBuffers &operator=(const UniformBuffers &) = delete;

    UniformResult initialize() {
        if (ready_)
            return {UniformStatus::invalid_request};
        if (!api_.gen_buffers || !api_.delete_buffers || !api_.bind_buffer || !api_.buffer_data ||
            !api_.buffer_sub_data || !api_.bind_buffer_base || !api_.program_uniform_1f ||
            !api_.program_uniform_2f || !api_.get_error)
            return {UniformStatus::missing_entrypoint};
        if (auto e = api_.get_error())
            return {UniformStatus::driver_error, e};
        api_.gen_buffers(8, ids_.data());
        auto e = api_.get_error();
        if (e) {
            shutdown();
            return {UniformStatus::driver_error, e};
        }
        const auto banks = previous_.banks();
        for (size_t i = 0; i < ids_.size(); ++i) {
            if (!ids_[i]) {
                shutdown();
                return {UniformStatus::creation_failed};
            }
            api_.bind_buffer(target, ids_[i]);
            if ((e = api_.get_error()) == 0) {
                api_.buffer_data(target, ptrdiff_t(banks[i].bytes), nullptr, 0x88e8);
                e = api_.get_error();
            }
            if (e) {
                shutdown();
                return {UniformStatus::driver_error, e};
            }
        }
        ready_ = true;
        return {};
    }

    // Program must be a linked translated GLSL program. Metadata flags come
    // from D3d9GlslSourceResult; explicit locations 0/1 are translator ABI.
    // Rebind all slots every draw, even when their contents have not changed.
    // Failure forbids drawing; retry reuploads any uncommitted bank.
    UniformResult bind(uint32_t program, const UniformSnapshot &s, bool uses_viewport_size,
                       bool uses_vpos, bool uses_alpha_test = false) {
        if (!ready_ || !program || !s.viewport_width || !s.viewport_height || !s.target_height)
            return {UniformStatus::invalid_request};
        if (auto e = api_.get_error())
            return {UniformStatus::driver_error, e};
        const auto banks = s.banks();
        const auto old = previous_.banks();
        for (uint32_t i = 0; i < ids_.size(); ++i) {
            if (!valid_[i] || std::memcmp(banks[i].data, old[i].data, banks[i].bytes) != 0) {
                api_.bind_buffer(target, ids_[i]);
                if (auto e = api_.get_error())
                    return {UniformStatus::driver_error, e};
                valid_[i] = false;
                api_.buffer_sub_data(target, 0, ptrdiff_t(banks[i].bytes), banks[i].data);
                if (auto e = api_.get_error())
                    return {UniformStatus::driver_error, e};
            }
            api_.bind_buffer_base(target, i, ids_[i]);
            if (auto e = api_.get_error())
                return {UniformStatus::driver_error, e};
        }
        previous_ = s;
        valid_.fill(true);
        if (uses_viewport_size)
            api_.program_uniform_2f(program, 1, float(s.viewport_width), float(s.viewport_height));
        if (uses_vpos)
            api_.program_uniform_1f(program, 0, float(s.target_height));
        if (uses_alpha_test) {
            api_.program_uniform_1f(program, 2, float(s.alpha_test_enable));
            api_.program_uniform_1f(program, 3, float(s.alpha_test_func));
            api_.program_uniform_1f(program, 4, float(s.alpha_test_ref));
        }
        if (auto e = api_.get_error())
            return {UniformStatus::driver_error, e};
        return {};
    }

    UniformResult shutdown() {
        uint32_t error = 0;
        for (auto &id : ids_) {
            if (id) {
                api_.delete_buffers(1, &id);
                id = 0;
                const auto e = api_.get_error();
                if (!error)
                    error = e;
            }
        }
        ready_ = false;
        valid_.fill(false);
        return error ? UniformResult{UniformStatus::driver_error, error} : UniformResult{};
    }

  private:
    static constexpr uint32_t target = 0x8a11; // GL_UNIFORM_BUFFER
    UniformApi api_;
    std::array<uint32_t, 8> ids_{};
    std::array<bool, 8> valid_{};
    UniformSnapshot previous_{};
    bool ready_ = false;
};

} // namespace d3d9_gl
