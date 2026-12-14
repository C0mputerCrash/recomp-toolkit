#include "../uniform_buffers.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <vector>

using namespace d3d9_gl;

namespace {
enum class Code { Ok, Failed };
struct Status {
    Code code = Code::Ok;
};
template <class T> struct Values {
    Status status{};
    std::vector<T> values;
};
struct Device {
    struct Viewport {
        uint32_t x, y, width, height;
    };
    struct ViewportResult {
        Status status{};
        Viewport viewport;
    };
    struct Value {
        Status status{};
        uint32_t value;
    };
    bool fail = false;
    ViewportResult viewport() const {
        return {{}, {3, 5, 64, 32}};
    }
    Values<float> shader_constants_f(bool pixel, uint32_t start, uint32_t count) const {
        assert(start == 0 && count == (pixel ? 224 : 512));
        return {{}, std::vector<float>(count * 4, pixel ? 2.f : 3.f)};
    }
    Values<uint32_t> shader_constants_i(bool pixel, uint32_t start, uint32_t count) const {
        assert(start == 0 && count == 16);
        return {{}, std::vector<uint32_t>(64, pixel ? 0xffffffffu : 7u)};
    }
    Values<uint32_t> shader_constants_b(bool pixel, uint32_t start, uint32_t count) const {
        assert(start == 0 && count == 16);
        return {{fail ? Code::Failed : Code::Ok}, std::vector<uint32_t>(16, pixel ? 1u : 0u)};
    }
    Value render_state(uint32_t state) const {
        switch (state) {
        case 24:
            return {{}, 128};
        case 15:
            return {{}, 1};
        case 25:
            return {{}, 5};
        case 35:
            return {{}, 2};
        case 28:
            return {{}, 1};
        case 34:
            return {{}, 0x80402010};
        case 36:
            return {{}, float_word(2.f)};
        case 37:
            return {{}, float_word(3.f)};
        case 38:
            return {{}, float_word(.5f)};
        case 194:
            return {{}, 1};
        default:
            assert(false);
            return {};
        }
    }
    Value sampler_state(uint32_t stage, uint32_t state) const {
        assert(stage < 16 && state == 8);
        return {{}, float_word(float(stage) / 2.f)};
    }
};

#if defined(_WIN32)
#define TEST_CALL __stdcall
#else
#define TEST_CALL
#endif
struct Gl {
    static inline std::array<std::vector<uint8_t>, 9> storage;
    static inline std::array<uint32_t, 8> bindings{};
    static inline uint32_t bound = 0, error = 0, next = 1;
    static inline unsigned allocations = 0, uploads = 0, binds = 0, deleted = 0;
    static inline uint32_t fail_on = 0;
    static inline float width = 0, height = 0, target_height = 0;
    static inline float alpha_enable = 0, alpha_func = 0, alpha_ref = 0;
    static void TEST_CALL gen(int32_t n, uint32_t *p) {
        for (int32_t i = 0; i < n; ++i)
            p[i] = next++;
    }
    static void TEST_CALL del(int32_t n, const uint32_t *p) {
        assert(n == 1 && *p);
        storage[*p].clear();
        ++deleted;
    }
    static void TEST_CALL bind(uint32_t target, uint32_t id) {
        assert(target == 0x8a11 && id > 0 && id < storage.size());
        bound = id;
    }
    static void TEST_CALL data(uint32_t target, ptrdiff_t bytes, const void *p, uint32_t usage) {
        assert(target == 0x8a11 && !p && usage == 0x88e8 && bytes > 0);
        storage[bound].resize(size_t(bytes));
        ++allocations;
    }
    static void TEST_CALL sub(uint32_t target, ptrdiff_t offset, ptrdiff_t bytes, const void *p) {
        assert(target == 0x8a11 && offset == 0 && size_t(bytes) == storage[bound].size());
        ++uploads;
        if (bound == fail_on) {
            error = 0x502;
            return;
        }
        std::memcpy(storage[bound].data(), p, size_t(bytes));
    }
    static void TEST_CALL base(uint32_t target, uint32_t slot, uint32_t id) {
        assert(target == 0x8a11 && slot < 8 && id == slot + 1);
        bindings[slot] = id;
        ++binds;
    }
    static void TEST_CALL one(uint32_t program, int32_t location, float v) {
        assert(program == 9);
        switch (location) {
        case 0:
            target_height = v;
            break;
        case 2:
            alpha_enable = v;
            break;
        case 3:
            alpha_func = v;
            break;
        case 4:
            alpha_ref = v;
            break;
        default:
            assert(false);
        }
    }
    static void TEST_CALL two(uint32_t program, int32_t location, float x, float y) {
        assert(program == 9 && location == 1);
        width = x;
        height = y;
    }
    static uint32_t TEST_CALL get_error() {
        auto e = error;
        error = 0;
        return e;
    }
    static UniformApi api() {
        return {gen, del, bind, data, sub, base, one, two, get_error};
    }
};
#undef TEST_CALL
} // namespace

int main() {
    Device device;
    UniformSnapshot s;
    assert(capture_uniforms(device, 80, s));
    assert(s.vs_float.back() == 3.f && s.ps_float.back() == 2.f);
    assert(s.vs_int[0] == 7 && s.ps_int.back() == 0xffffffffu);
    assert(s.vs_bool.back() == 0 && s.ps_bool.back() == 1);
    assert(s.alpha_test_enable == 1 && s.alpha_test_func == 5 && s.alpha_test_ref == 128);
    for (size_t i = 0; i < 68; ++i)
        assert(s.vs_params[i] == (i < 4 ? 0.f : 1.f));
    assert(s.ps_params[0] == float_word(128.f / 255.f) && s.ps_params[1] == 5);
    assert(s.ps_params[4] == float_word(64.f / 255.f));
    assert(s.ps_params[7] == float_word(128.f / 255.f));
    assert(s.ps_params[27] == float_word(7.5f));
    device.fail = true;
    assert(!capture_uniforms(device, 80, s) && s.ps_bool.back() == 1);
    device.fail = false;
    assert(!capture_uniforms(device, 36, s) && s.target_height == 80);

    UniformBuffers ubo(Gl::api());
    assert(ubo.bind(9, s, true, true).status == UniformStatus::invalid_request);
    assert(ubo.initialize().status == UniformStatus::ok && Gl::allocations == 8);
    assert(ubo.bind(9, s, true, true, true).status == UniformStatus::ok);
    assert(Gl::uploads == 8 && Gl::binds == 8);
    assert(Gl::width == 64 && Gl::height == 32 && Gl::target_height == 80);
    assert(Gl::alpha_enable == 1 && Gl::alpha_func == 5 && Gl::alpha_ref == 128);
    for (size_t i = 0; i < 8; ++i) {
        assert(Gl::bindings[i] == i + 1);
        assert(Gl::storage[i + 1].size() == s.banks()[i].bytes);
        assert(!std::memcmp(Gl::storage[i + 1].data(), s.banks()[i].data, s.banks()[i].bytes));
    }
    assert(ubo.bind(9, s, true, true, true).status == UniformStatus::ok);
    assert(Gl::uploads == 8 && Gl::binds == 16);
    s.ps_float[0] = .25f;
    assert(ubo.bind(9, s, false, false, true).status == UniformStatus::ok && Gl::uploads == 9);
    s.vs_float[0] = 4;
    s.ps_float[0] = .5f;
    Gl::fail_on = 5;
    assert(ubo.bind(9, s, true, true, true).status == UniformStatus::driver_error);
    // Previous committed snapshot must not become a cache hit on retry.
    Gl::fail_on = 0;
    const auto uploads = Gl::uploads;
    assert(ubo.bind(9, s, true, true, true).status == UniformStatus::ok &&
           Gl::uploads == uploads + 2);
    assert(Gl::allocations == 8);
    assert(ubo.shutdown().status == UniformStatus::ok && Gl::deleted == 8);
    assert(ubo.shutdown().status == UniformStatus::ok && Gl::deleted == 8);
}
