#include "../platform/frame_metrics.h"
#include "adapter_profiles.h"
#include "com.h"
#include "dx.h"
#include "../runtime/guest.h"
#include "../runtime/memory.h"
#include "../runtime/low_heap.h"
#include "../runtime/loader.h"
#include <mutex>
#include "host_api.h"
#include "frame_dump.h"
#include "d3d9_constants.inc"
#include "d3d_bridge_helpers.h"
#include "../graphics/d3d9-gl/live_sampler_bindings.h"
#include "../graphics/d3d9-gl/bound_geometry.h"
#include "../graphics/d3d9-gl/geometry_diagnostic_budget.h"
#include "../graphics/d3d9-gl/live_raster.h"
#include "guest_memory.h"
#include "d3dx9shader_shim.h"
#include "d3dx9effect_shim.h"
#include "d3dx9tex.h"
#include "../runtime/import_queue.h"
#include "../runtime/win32.h"
#include "d3d9_queue.h"
#include "../platform/os.h"
#include "../runtime/display_seam.h"
#include <unordered_map>
#include <map>
#include <set>

#include <string.h>
#include <iterator>
#include <algorithm>
#include <initializer_list>
#include <cstdlib>
#include <atomic>
#include <array>
#include <cmath>
#include <exception>
#include <unordered_map>

static std::atomic<uint32_t> g_d3d9_presents{0};
uint32_t dx_d3d9_present_count() {
    return g_d3d9_presents.load(std::memory_order_relaxed);
}
static std::atomic<uint32_t> g_frame_draws{0};
// The loading heuristic only distinguishes at most 64 draws from a busy frame.
// Avoid an atomic read-modify-write for every draw after that threshold.
static inline void note_frame_draw() {
    if (g_frame_draws.load(std::memory_order_relaxed) <= 64)
        g_frame_draws.fetch_add(1, std::memory_order_relaxed);
}
#if defined(_WIN32)
static uint64_t draw_study_shadow_revision() {
    return (d3d9_native_shadow_epoch.load(std::memory_order_relaxed) * 1099511628211ull) ^
           (d3d9_native_buffer_shadow_epoch.load(std::memory_order_relaxed) * 16777619ull) ^
           d3d9_native_texture_shadow_epoch.load(std::memory_order_relaxed);
}
struct DrawBatchStudy {
    struct Key {
        const d3d9_gl::NativeDeviceSnapshot *device = nullptr;
        d3d9_gl::BoundDrawRequest request{};
        uint64_t geometry = 0, sampling = 0, raster = 0, fixed = 0, pixel_constants = 0, shadow = 0;
        uint32_t vertex_shader = 0, pixel_shader = 0;
        uint64_t vertex_constants = 0;
    } last{};
    uint64_t draws = 0, eligible = 0, same = 0, changed = 0, runs = 0, longest = 0, run = 0;
    std::unordered_map<uint64_t, uint64_t> frame_groups;
    uint64_t grouped = 0, groups = 0, largest_group = 0;
    unsigned frames = 0;
    static bool enabled() {
        static const bool value = [] {
            const char *v = os_getenv("RECOMP_D3D9_BATCH_STUDY");
            return v && v[0] == '1';
        }();
        return value;
    }
    void reset_run() {
        last.device = nullptr;
        run = 0;
    }
    void draw(const d3d9_gl::NativeDeviceSnapshot &s, const d3d9_gl::BoundDrawRequest &r) {
        ++draws;
        if (!s.vertex_shader || !s.pixel_shader || s.render_states[27]) {
            reset_run();
            return;
        }
        ++eligible;
        uint64_t hash = 14695981039346656037ull;
        auto add = [&](uint64_t value) { hash = (hash ^ value) * 1099511628211ull; };
        auto bytes = [&](const auto &value) {
            const auto *p = reinterpret_cast<const unsigned char *>(&value);
            for (size_t i = 0; i < sizeof(value); ++i)
                add(p[i]);
        };
        add(reinterpret_cast<uintptr_t>(&s));
        add(s.vertex_shader);
        add(s.pixel_shader);
        add(s.declaration);
        add(s.fvf);
        add(s.indices);
        add(draw_study_shadow_revision());
        add(r.type);
        add(r.start);
        add(uint32_t(r.base_vertex));
        add(r.min_vertex);
        add(r.num_vertices);
        add(r.primitive_count);
        bytes(s.render_states);
        bytes(s.render_state_valid);
        bytes(s.sampler_states);
        bytes(s.sampler_state_valid);
        bytes(s.textures);
        bytes(s.pixel_float_constants);
        bytes(s.pixel_int_constants);
        bytes(s.pixel_bool_constants);
        bytes(s.vertex_int_constants);
        bytes(s.vertex_bool_constants);
        for (const auto &stream : s.streams) {
            add(stream.resource);
            add(stream.offset);
            add(stream.stride);
            add(stream.frequency);
        }
        for (const auto &target : s.render_targets) {
            add(target.view);
            add(target.resource);
            add(target.face);
            add(target.level);
            add(target.volume);
        }
        add(s.depth_stencil.view);
        add(s.depth_stencil.resource);
        add(s.depth_stencil.face);
        add(s.depth_stencil.level);
        add(s.depth_stencil.volume);
        bytes(s.viewport);
        bytes(s.scissor);
        auto [group, inserted] = frame_groups.emplace(hash, 0);
        ++group->second;
        if (inserted)
            ++groups;
        else
            ++grouped;
        largest_group = std::max(largest_group, group->second);
        const auto &p = last.request;
        const bool compatible =
            last.device == &s && last.geometry == s.geometry_revision &&
            last.sampling == s.sampling_revision && last.raster == s.raster_revision &&
            last.fixed == s.fixed_revision && last.pixel_constants == s.constant_revision[1] &&
            last.shadow == draw_study_shadow_revision() && last.vertex_shader == s.vertex_shader &&
            last.pixel_shader == s.pixel_shader && p.type == r.type && p.indexed == r.indexed &&
            p.start == r.start && p.base_vertex == r.base_vertex && p.min_vertex == r.min_vertex &&
            p.num_vertices == r.num_vertices && p.primitive_count == r.primitive_count;
        if (compatible) {
            if (last.vertex_constants == s.constant_revision[0])
                ++same;
            else
                ++changed;
            if (run == 1)
                ++runs;
            longest = std::max(longest, ++run);
        } else {
            run = 1;
        }
        last = {&s,
                r,
                s.geometry_revision,
                s.sampling_revision,
                s.raster_revision,
                s.fixed_revision,
                s.constant_revision[1],
                draw_study_shadow_revision(),
                s.vertex_shader,
                s.pixel_shader,
                s.constant_revision[0]};
    }
    void present() {
        reset_run();
        frame_groups.clear();
        if (++frames < 120)
            return;
        std::fprintf(stderr,
                     "[d3d9-batch-study] frames=%u indexed=%llu eligible=%llu "
                     "adjacent_same=%llu adjacent_vs_changed=%llu runs=%llu longest=%llu "
                     "frame_groups=%llu grouped=%llu largest_group=%llu\n",
                     frames, (unsigned long long)draws, (unsigned long long)eligible,
                     (unsigned long long)same, (unsigned long long)changed,
                     (unsigned long long)runs, (unsigned long long)longest,
                     (unsigned long long)groups, (unsigned long long)grouped,
                     (unsigned long long)largest_group);
        std::fflush(stderr);
        *this = {};
    }
};
static thread_local DrawBatchStudy g_draw_batch_study;
#endif
// Writable native staging must be copied before a draw while a lock is open.
// Track transitions so the usual unlocked case can skip the binding scan.
static std::atomic<uint32_t> g_writable_native_buffers{0};
static void d3d9_note_native_buffer_lock(bool before, bool after) {
    if (before == after)
        return;
    if (after)
        g_writable_native_buffers.fetch_add(1);
    else
        g_writable_native_buffers.fetch_sub(1);
}
// A loading screen shows a still movie in a handful of draws while a worker
// decodes assets, and only one guest thread runs at a time. After such a frame
// the presenting thread hands its time to runnable workers until the budget
// since the previous present is spent.
static void yield_after_light_frame() {
    static const uint64_t budget_ns = [] {
        const char *v = recomp_env("PRESENT_YIELD_MS");
        const unsigned long ms = v ? std::strtoul(v, nullptr, 10) : 0;
        return uint64_t(std::min(ms, 1000ul)) * 1000000u;
    }();
    static uint64_t last = 0;
    const uint32_t draws = g_frame_draws.exchange(0, std::memory_order_relaxed);
    const bool light = draws <= 16 || (draws <= 64 && dx_bink_still_open());
    if (budget_ns && light && last) {
        while (os_monotonic_ns() - last < budget_ns && host_guest_yield()) {
        }
    }
    last = os_monotonic_ns();
}
void sched_metrics_present(uint32_t draws);
static uint32_t g_draws = 0;
static void note_d3d9_present(int w, int h) {
    sched_metrics_present(g_draws);
#if defined(_WIN32)
    if (DrawBatchStudy::enabled())
        g_draw_batch_study.present();
#endif
    g_d3d9_presents.fetch_add(1, std::memory_order_relaxed);
    host_display_note_d3d9_present(w, h);
    yield_after_light_frame();
}

#define MAKE_D3DHRESULT(code) (0x88760000u | (uint32_t)(code))
static const uint32_t D3D_OK9 = 0u;
static const uint32_t D3DERR_NOTAVAILABLE = MAKE_D3DHRESULT(2154);
static const uint32_t D3DERR_INVALIDCALL = MAKE_D3DHRESULT(2156);
static const uint32_t D3DERR_NOTFOUND = MAKE_D3DHRESULT(2150);
static const uint32_t D3DERR_MOREDATA = MAKE_D3DHRESULT(2151);
static const uint32_t D3DERR_DEVICELOST = MAKE_D3DHRESULT(2152);
static const uint32_t D3DERR_DEVICENOTRESET = MAKE_D3DHRESULT(2153);
static constexpr uint32_t D3D9_LOCK_READONLY = 0x00000010u;
static constexpr uint32_t D3D9_PIXEL_SHADER_FLOAT_CONSTANTS = 224;
static recomp::d3d::GuestBufferBudget &d3d9_buffer_budget() {
    static auto budget = recomp::d3d::new_guest_buffer_budget();
    return *budget;
}

namespace {
struct LowBufferArena {
    static constexpr uint32_t base = low_heap::base;
    static uint32_t end() {
        return low_heap::enabled() ? low_heap::split : low_heap::end;
    }
    static uint32_t capacity() {
        return end() - base;
    }
    static constexpr uint32_t page = 8192;
    std::mutex mutex;
    std::array<uint16_t, (low_heap::end - base) / page> runs{};
    uint64_t generation = 0;
    uint32_t used = 0, peak = 0;
    bool available = false;

    bool fits() const {
        if (HEAP_BASE < GUEST_SHIM_END || !gm_valid(base, capacity()) || !loader_image_limit() ||
            loader_image_limit() > base)
            return false;
        for (uint32_t i = 0; i < loader_module_count(); ++i) {
            const auto *module = loader_module(i);
            if (!module || (module->base < end() && uint64_t(module->base) + module->size > base))
                return false;
        }
        return true;
    }

    uint32_t take(uint32_t size) {
        std::lock_guard<std::mutex> guard(mutex);
        if (generation != heap_generation()) {
            generation = heap_generation();
            runs.fill(0);
            used = peak = 0;
            available = fits();
            LOGW("d3d9: low buffer arena %s capacity_mib=%u", available ? "enabled" : "unavailable",
                 capacity() >> 20);
        }
        if (!available || size > capacity() - used)
            return 0;
        const uint32_t count = (size + page - 1) / page;
        // Only the first page of each live allocation stores its length.
        const uint32_t pages = capacity() / page;
        for (uint32_t i = 0, space = 0; i < pages;) {
            if (runs[i]) {
                i += runs[i];
                space = 0;
                continue;
            }
            ++i;
            if (++space == count) {
                runs[i - count] = static_cast<uint16_t>(count);
                used += count * page;
                if ((used >> 23) > (peak >> 23))
                    LOGW("d3d9: low buffer arena used_mib=%u request=%u", used >> 20, size);
                peak = std::max(peak, used);
                return base + (i - count) * page;
            }
        }
        return 0;
    }
};

LowBufferArena low_buffers;

uint32_t allocate_buffer(void *context, uint32_t size, uint32_t align) noexcept {
    if (g_mem && size >= LowBufferArena::page && align && align <= LowBufferArena::page &&
        !(align & (align - 1))) {
        if (const auto address = low_buffers.take(size))
            return address;
    }
    return guest_memory_allocate(context, size, align);
}

uint32_t free_buffer(void *context, uint32_t address, uint64_t generation) noexcept {
    if (HEAP_BASE < GUEST_SHIM_END || address < LowBufferArena::base ||
        address >= LowBufferArena::end())
        return guest_memory_free(context, address, generation);
    std::lock_guard<std::mutex> guard(low_buffers.mutex);
    if (!g_mem || generation != heap_generation() || generation != low_buffers.generation ||
        address % LowBufferArena::page)
        return 0;
    auto &count = low_buffers.runs[(address - LowBufferArena::base) / LowBufferArena::page];
    if (!count)
        return 0;
    low_buffers.used -= count * LowBufferArena::page;
    count = 0;
    return 1;
}
} // namespace

static d3d9_gl::NativeGuestMemory
d3d9_native_guest_memory(const GuestMemoryCallbacks &callbacks) noexcept {
    static const bool enabled = [] {
        const char *value = recomp_env("D3D9_LOW_BUFFER_ARENA");
        return value && strcmp(value, "1") == 0;
    }();
    if (enabled && callbacks.allocate == guest_memory_allocate &&
        callbacks.free == guest_memory_free)
        return {callbacks.context, callbacks.validate, callbacks.read,      callbacks.write,
                allocate_buffer,   free_buffer,        callbacks.generation};
    return {callbacks.context,  callbacks.validate, callbacks.read,      callbacks.write,
            callbacks.allocate, callbacks.free,     callbacks.generation};
}

static uint32_t d3d9_native_guest_buffer_hresult(d3d9_gl::NativeGuestBufferStatus status) {
    switch (status) {
    case d3d9_gl::NativeGuestBufferStatus::ok:
        return D3D_OK9;
    case d3d9_gl::NativeGuestBufferStatus::out_of_memory:
        return E_OUTOFMEMORY;
    case d3d9_gl::NativeGuestBufferStatus::invalid_request:
    case d3d9_gl::NativeGuestBufferStatus::invalid_memory:
    case d3d9_gl::NativeGuestBufferStatus::stale_generation:
    case d3d9_gl::NativeGuestBufferStatus::invalid_resource:
        return D3DERR_INVALIDCALL;
    }
    return D3DERR_INVALIDCALL;
}

static D3d9HostDevice *d3d9_gl_device_for_resource(ComObj *resource) {
    if (!resource || !resource->dev_d3d)
        return nullptr;
    ComObj *device = com_get(resource->dev_d3d);
    if (!device || !device->d3d9_device || !device->d3d9_device->gl_renderer_enabled())
        return nullptr;
    return device->d3d9_device.get();
}

static uint32_t bridge_result(X86 *c, const recomp::d3d::Status &status) {
    if (status.code == recomp::d3d::StatusCode::Ok)
        return D3D_OK9;
    std::string message(status.message.data(), status.message.size());
    const bool fatal = status.code == recomp::d3d::StatusCode::Unsupported ||
                       status.code == recomp::d3d::StatusCode::NotImplemented;
    if (status.code == recomp::d3d::StatusCode::NotAvailable)
        log_once(("d3d9:not-available:" + message).c_str(), "d3d9: %s", message.c_str());
    else if (fatal)
        LOGW("d3d9: aborting on unsupported renderer result: %s", message.c_str());
    else
        LOGW("d3d9: %s", message.c_str());
    if (fatal) {
        fflush(stderr);
        imports_unsupported(c);
    }
    return recomp::d3d::guest_status_hresult(status);
}

static void d3d9_setup_guest_fpu(X86 *c, uint32_t behavior_flags) {
    if (!(behavior_flags & 0x2u))
        x87_set_cw(c, (uint16_t)((c->fpu_cw & ~0x0f3fu) | 0x003fu));
}

#if defined(_WIN32)
static bool d3d9_gl_shader_validation_enabled() {
    static const bool enabled = [] {
#if defined(_MSC_VER)
        char *value = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, "RECOMP_D3D9_GL_VALIDATE_SHADERS") != 0)
            return false;
        const bool result = value && length == 2 && value[0] == '1';
        std::free(value);
        return result;
#else
        const char *value = std::getenv("RECOMP_D3D9_GL_VALIDATE_SHADERS");
        return value && value[0] == '1' && value[1] == '\0';
#endif
    }();
    return enabled;
}

static void d3d9_validate_gl_shader(ComObj *dev, bool pixel, const std::vector<uint32_t> &code) {
    if (!d3d9_gl_shader_validation_enabled() || !dev || !dev->d3d9_device)
        return;
    std::string error = dev->d3d9_device->validate_gl_shader(
        pixel, rust::Slice<const uint32_t>(code.data(), code.size()));
    if (!error.empty()) {
        LOGW("d3d9: translated %s shader failed OpenGL validation (%zu DWORDs): %s",
             pixel ? "pixel" : "vertex", code.size(), error.c_str());
        return;
    }
    static std::atomic<uint32_t> validations = 0;
    const uint32_t count = validations.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count <= 16 || (count % 256) == 0)
        LOGW("d3d9: translated %s shader passed OpenGL validation (%zu DWORDs, count=%u)",
             pixel ? "pixel" : "vertex", code.size(), count);
}

static bool d3d9_gl_program_validation_enabled() {
    static const bool enabled = [] {
#if defined(_MSC_VER)
        char *value = nullptr;
        size_t length = 0;
        if (_dupenv_s(&value, &length, "RECOMP_D3D9_GL_VALIDATE_PROGRAMS") != 0)
            return false;
        const bool result = value && length == 2 && value[0] == '1';
        std::free(value);
        return result;
#else
        const char *value = std::getenv("RECOMP_D3D9_GL_VALIDATE_PROGRAMS");
        return value && value[0] == '1' && value[1] == '\0';
#endif
    }();
    return enabled;
}

static void d3d9_validate_gl_program(ComObj *dev) {
    if (!d3d9_gl_program_validation_enabled() || !dev || !dev->d3d9_device)
        return;
    dev->d3d9_device->flush_native_state();
    try {
        const auto result = dev->d3d9_device->validate_gl_program();
        // CPU-only live sampler eligibility on the first 64 programmable
        // draw attempts. Conservative caps: no optional extensions assumed.
        // This does not bind or upload any GL texture or change WGPU results.
        static std::atomic<uint32_t> sampler_attempts{0};
        if (result.pixel && sampler_attempts.load(std::memory_order_relaxed) < 64 &&
            sampler_attempts.fetch_add(1, std::memory_order_relaxed) < 64) {
            const auto &device = *dev->d3d9_device;
            std::vector<uint32_t> code;
            if (device.native_shader_state_valid &&
                device.native_device.state().shader_bytecode(true, code)) {
                d3d9_gl::shader_ir::GlslShaderSource shader;
                std::string translation_error;
                if (d3d9_gl_translate_native(true, code.data(), code.size(),
                                             d3d9_gl::shader_ir::GlslShaderVariant{}, shader,
                                             translation_error)) {
                    const auto lookup = [dev](uint32_t id) -> const D3d9HostResource * {
                        const auto *r = com_get(id);
                        if (!r || r->dev_d3d != dev->id ||
                            (r->kind != K_D3D9TEXTURE && r->kind != K_D3D9CUBETEXTURE &&
                             r->kind != K_D3D9VOLUMETEXTURE))
                            return nullptr;
                        return r->d3d9_resource.get();
                    };
                    const auto native_lookup = [&](uint32_t id) {
                        const auto *resource = lookup(id);
                        return resource ? resource->native_texture_view(id) : nullptr;
                    };
                    d3d9_gl::LiveSamplerPlan plan;
                    const auto sampled = d3d9_gl::capture_live_samplers(
                        device.native_device.draw_view(), native_lookup, shader,
                        {false, false, 1.f, 2.f}, plan);
                    if (sampled.status != d3d9_gl::LiveSamplerStatus::ok) {
                        uint32_t texture_id = 0, descriptor_status = UINT32_MAX;
                        uint32_t resource_type = 0, format = 0, usage = 0, pool = 0;
                        uint32_t width = 0, height = 0, depth = 0, levels = 0;
                        if (sampled.stage < d3d9_gl::live_sampler_units) {
                            const auto bound =
                                device.texture(d3d9_gl::live_sampler_device_stage(sampled.stage));
                            texture_id = bound.value;
                            if (bound.status.code == recomp::d3d::StatusCode::Ok && bound.value) {
                                const auto *resource = lookup(bound.value);
                                if (resource) {
                                    const auto descriptor = resource->texture_descriptor();
                                    descriptor_status = unsigned(descriptor.status.code);
                                    if (descriptor.status.code == recomp::d3d::StatusCode::Ok) {
                                        resource_type = descriptor.descriptor.resource_type;
                                        format = descriptor.descriptor.format;
                                        usage = descriptor.descriptor.usage;
                                        pool = descriptor.descriptor.pool;
                                        width = descriptor.descriptor.width;
                                        height = descriptor.descriptor.height;
                                        depth = descriptor.descriptor.depth;
                                        levels = descriptor.descriptor.levels;
                                    }
                                }
                            }
                        }
                        LOGW("d3d9: GL sampler eligibility status=%u stage=%u state=%u value=%u "
                             "sampled=0x%x bound=0x%x unbound=0x%x cube=0x%x volume=0x%x "
                             "depth=0x%x texture=%08x descriptor_status=%u type=%u format=%u "
                             "usage=%08x pool=%u size=%ux%ux%u levels=%u",
                             unsigned(sampled.status), sampled.stage, sampled.state, sampled.value,
                             unsigned(shader.sampled_stages), unsigned(plan.bound),
                             unsigned(plan.unbound), unsigned(shader.cube_stages),
                             unsigned(shader.volume_stages), unsigned(shader.depth_stages),
                             texture_id, descriptor_status, resource_type, format, usage, pool,
                             width, height, depth, levels);
                    }
                }
            }
        }
        using d3d9_gl::PairObservation;
        if (result.observation == PairObservation::limit_reached) {
            LOGW("d3d9: GL shader pair diagnostic coverage capped at 1024 distinct pairs");
        } else if (result.observation == PairObservation::first) {
            if (result.uniforms_bound && result.error.empty())
                LOGW("d3d9: GL shader pair linked and uniform blocks bound vs=%u ps=%u",
                     result.vertex, result.pixel);
            else
                LOGW("d3d9: GL shader pair setup failed vs=%u ps=%u: %s", result.vertex,
                     result.pixel, result.error.c_str());
        }
    } catch (const std::exception &exception) {
        log_once("d3d9.gl-pair.exception", "d3d9: GL shader pair diagnostic exception: %s",
                 exception.what());
    }
}
#endif

// Defined with the resources further down.
struct ComObj;
static ComObj *device_backbuffer(ComObj *dev);
static ComObj *device_depthbuffer(ComObj *dev);
static void device_discard_implicit_surfaces(ComObj *dev);
static bool implicit_surface_externally_referenced(uint32_t field);
static void create_texture_wgpu(X86 *c, recomp::d3d::D3d9TextureKind kind);
static void create_surface_wgpu(X86 *c, uint32_t out_index, uint32_t usage);
static ComObj *com_level_view(ComObj *tex, uint32_t face, uint32_t level, bool volume);
static void level_lock_wgpu(X86 *c, ComObj *o, uint32_t face, uint32_t level, bool volume,
                            uint32_t rect_addr, uint32_t box_addr, uint32_t flags, uint32_t out,
                            bool box_output);
static void level_unlock_wgpu(X86 *c, ComObj *o, uint32_t face, uint32_t level);
static ComObj *level_owner(ComObj *o, uint32_t *face, uint32_t *level, bool *volume);

// One scratch block for structures a method fills in for the guest.
static uint32_t g_scratch = 0, g_scratch_size = 0;
static float d3dx_rf(uint32_t addr);
static void d3dx_wf(uint32_t addr, float value);

static ComObj *this_d3d9(X86 *c) {
    ComObj *o = com_this_arg(c);
    return (o && o->kind == K_D3D9) ? o : nullptr;
}
static ComObj *this_device9(X86 *c) {
    ComObj *o = com_this_arg(c);
    return (o && o->kind == K_D3D9DEVICE) ? o : nullptr;
}

static bool d3d9_flush_resource_owner(X86 *c, ComObj *resource) {
    ComObj *device = resource ? com_get(resource->dev_d3d) : nullptr;
    if (!device || !device->d3d9_device)
        return true;
    recomp::d3d::Status status = device->d3d9_device->flush();
    if (status.code == recomp::d3d::StatusCode::Ok)
        return true;
    com_ret(c, bridge_result(c, status));
    return false;
}

static uint32_t g_d3d9_display_owner = 0;

static void d3d9_clear_virtual_display(ComObj *dev) {
    if (!dev || g_d3d9_display_owner != dev->id)
        return;
    g_d3d9_display_owner = 0;
    uint32_t w = 0, h = 0, bpp = 0;
    win32_display_mode(&w, &h, &bpp);
    host_set_display_mode((int)w, (int)h, (int)bpp);
}

static void d3d9_sync_virtual_display(X86 *c, ComObj *dev, uint32_t hwnd) {
    if (!dev || !dev->d3d9_device)
        return;
    recomp::d3d::D3d9PresentParams present = dev->d3d9_device->effective_present();
    if (present.windowed != 0) {
        d3d9_clear_virtual_display(dev);
        if (hwnd)
            win32_uncover_display(c, hwnd);
        return;
    }
    g_d3d9_display_owner = dev->id;
    host_set_display_mode((int)present.width, (int)present.height, 32);
    if (hwnd)
        win32_cover_display(c, hwnd, present.width, present.height);
}

static bool fetch_presented(uint32_t owner, uint32_t *argb, int w, int h) {
    import_queue_drain("GDI readback");
    ComObj *dev = com_get(owner);
    if (!dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device || w <= 0 || h <= 0) {
        log_once("d3d9.fetch.device", "d3d9: GDI refresh has no presentable D3D9 device");
        return false;
    }
    recomp::d3d::D3d9FrameResult result = dev->d3d9_device->present_readback();
    if (result.status.code != recomp::d3d::StatusCode::Ok || result.width != uint32_t(w) ||
        result.height != uint32_t(h) || result.bytes.size() != size_t(w) * h * 4) {
        std::string message(result.status.message.data(), result.status.message.size());
        log_once("d3d9.fetch.readback",
                 "d3d9: GDI could not read back the presented frame (%ux%u): %s", result.width,
                 result.height, message.c_str());
        return false;
    }
    const uint8_t *src = result.bytes.data();
    for (size_t i = 0; i < size_t(w) * h; ++i)
        argb[i] = 0xff000000u | uint32_t(src[i * 4]) << 16 | uint32_t(src[i * 4 + 1]) << 8 |
                  uint32_t(src[i * 4 + 2]);
    return true;
}

static bool read_guest_rect(uint32_t addr, recomp::d3d::D3d9Rect *out) {
    if (!addr || !gm_valid(addr, 16))
        return false;
    out->left = (int32_t)rd32(addr);
    out->top = (int32_t)rd32(addr + 4);
    out->right = (int32_t)rd32(addr + 8);
    out->bottom = (int32_t)rd32(addr + 12);
    return true;
}

static uint32_t d3d9_target_id(ComObj *s) {
    if (!s)
        return 0;
    if (s->d3d9_implicit)
        return s->d3d9_target_depth ? 0xffffffffu : 0u;
    return s->id;
}

static bool d3d9_gl_color_view(ComObj *surface, d3d9_gl::D3d9ColorView &view, std::string &error) {
    if (!surface || surface->d3d9_implicit) {
        error = "D3D9 GL StretchRect surface is not an explicit color view";
        return false;
    }
    const uint32_t resource_id = surface->d3d9_parent ? surface->d3d9_parent : surface->id;
    const ComObj *owner = com_get(resource_id);
    if (!owner || !owner->d3d9_resource) {
        error = "D3D9 GL StretchRect surface has no owner resource";
        return false;
    }
    d3d9_gl::D3d9ColorView result;
    result.view_id = surface->id;
    result.resource_id = resource_id;
    result.face = surface->d3d9_face;
    result.level = surface->d3d9_level;
    result.volume = surface->d3d9_volume;
    const auto *native_view = owner->d3d9_resource->native_resource_view(surface->id);
    if (native_view) {
        const auto descriptor = native_view->texture_descriptor();
        if (descriptor.status.code != d3d9_gl::NativeStatusCode::Ok) {
            error = "D3D9 GL StretchRect native resource descriptor is unavailable";
            return false;
        }
        result.resource_type = descriptor.descriptor.resource_type;
        result.format = descriptor.descriptor.format;
        result.width = descriptor.descriptor.width;
        result.height = descriptor.descriptor.height;
        result.usage = descriptor.descriptor.usage;
        result.levels = descriptor.descriptor.levels;
        if (result.resource_type == 1) {
            result.levels = 1;
            result.multisample = descriptor.descriptor.multisample_type;
        } else {
            const auto level = native_view->texture_level_descriptor(result.face, result.level);
            if (level.status.code != d3d9_gl::NativeStatusCode::Ok) {
                error = "D3D9 GL StretchRect native texture level is unavailable";
                return false;
            }
            result.format = level.descriptor.format;
        }
    } else {
        const auto texture = owner->d3d9_resource->texture_descriptor();
        if (texture.status.code == recomp::d3d::StatusCode::Ok) {
            const auto level =
                owner->d3d9_resource->texture_level_descriptor(result.face, result.level);
            if (level.status.code != recomp::d3d::StatusCode::Ok) {
                error = "D3D9 GL StretchRect texture level descriptor is unavailable";
                return false;
            }
            result.resource_type = texture.descriptor.resource_type;
            result.format = level.descriptor.format;
            result.width = texture.descriptor.width;
            result.height = texture.descriptor.height;
            result.usage = texture.descriptor.usage;
            result.levels = texture.descriptor.levels;
        } else {
            const auto descriptor = surface->d3d9_resource
                                        ? surface->d3d9_resource->surface_descriptor()
                                        : recomp::d3d::D3d9SurfaceDescriptorResult{};
            if (descriptor.status.code != recomp::d3d::StatusCode::Ok) {
                error = "D3D9 GL StretchRect surface descriptor is unavailable";
                return false;
            }
            result.resource_type = descriptor.descriptor.resource_type;
            result.format = descriptor.descriptor.format;
            result.width = descriptor.descriptor.width;
            result.height = descriptor.descriptor.height;
            result.usage = descriptor.descriptor.usage;
            result.levels = 1;
            result.multisample = descriptor.descriptor.multisample_type;
        }
    }
    view = result;
    error.clear();
    return true;
}

static void return_surface_handle(X86 *c, ComObj *s, uint32_t out) {
    if (!s) {
        com_ret(c, D3DERR_NOTFOUND);
        return;
    }
    com_addref(s);
    uint32_t view_ = com_view(s, IF_D3DSURFACE9);
    if (!view_) {
        com_release(s);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out, view_);
    com_ret(c, D3D_OK9);
}

static void d3d9_ref_add(uint32_t id) {
    if (ComObj *o = com_get(id))
        com_retain_internal(o);
}
static void d3d9_ref_del(uint32_t id) {
    if (ComObj *o = com_get(id))
        com_release_internal(o);
}
static uint32_t d3d9_view_id(const std::unordered_map<uint32_t, uint32_t> &map, uint32_t handle) {
    if (!handle)
        return 0u;
    auto it = map.find(handle);
    return it == map.end() ? 0u : it->second;
}
static std::array<uint32_t, kD3d9BindingSlots>
d3d9_binding_ids(ComObj *dev, const recomp::d3d::D3d9Bindings &bindings) {
    std::array<uint32_t, kD3d9BindingSlots> out{};
    std::copy(bindings.textures.begin(), bindings.textures.end(), out.begin());
    std::copy(bindings.streams.begin(), bindings.streams.end(), out.begin() + 16);
    out[32] = bindings.indices;
    out[33] = d3d9_view_id(dev->d3d9_device->shader_views, bindings.vertex_shader);
    out[34] = d3d9_view_id(dev->d3d9_device->shader_views, bindings.pixel_shader);
    out[35] = d3d9_view_id(dev->d3d9_device->decl_views, bindings.declaration);
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    std::copy(bindings.vertex_textures.begin(), bindings.vertex_textures.end(),
              out.begin() + kD3d9VertexTextureBindingSlot);
#endif
    return out;
}
static std::set<uint32_t> d3d9_binding_set(ComObj *dev, const recomp::d3d::D3d9Bindings &bindings) {
    std::set<uint32_t> out;
    for (uint32_t id : d3d9_binding_ids(dev, bindings))
        if (id)
            out.insert(id);
    return out;
}
static void d3d9_reconcile(std::set<uint32_t> &current, const std::set<uint32_t> &desired) {
    for (uint32_t id : current)
        if (!desired.count(id))
            d3d9_ref_del(id);
    for (uint32_t id : desired)
        if (!current.count(id))
            d3d9_ref_add(id);
    current = desired;
}
static bool d3d9_reconcile_bindings(std::array<uint32_t, kD3d9BindingSlots> &snapshot,
                                    const std::array<uint32_t, kD3d9BindingSlots> &ids) {
    if (snapshot == ids)
        return true;
    std::array<uint32_t, kD3d9BindingSlots> released;
    size_t count = 0;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (snapshot[i] == ids[i])
            continue;
        if (ids[i])
            d3d9_ref_add(ids[i]);
        if (snapshot[i])
            released[count++] = snapshot[i];
    }
    for (size_t i = 0; i < count; ++i)
        d3d9_ref_del(released[i]);
    snapshot = ids;
    return false;
}
static bool d3d9_fvf_decl_view(ComObj *dev, uint32_t handle);

static void d3d9_refresh_bindings(ComObj *dev, bool effect_pass = false) {
    if (!dev || !dev->d3d9_device)
        return;
    recomp::d3d::D3d9BindingSnapshot result = dev->d3d9_device->current_bindings();
    if (effect_pass && result.live.declaration)
        d3d9_fvf_decl_view(dev, result.live.declaration);
    auto *host = dev->d3d9_device.get();
    auto live = d3d9_binding_ids(dev, result.live);
    size_t slot = 36;
    for (uint32_t target : {result.render_target, result.depth_stencil}) {
        if (target && target != 0xffffffffu)
            live[slot] = target;
        ++slot;
    }
    if (host->gl_renderer_enabled()) {
        for (uint32_t index = 1; index < 4; ++index) {
            const auto target = host->render_target(index);
            if (target.status.code == recomp::d3d::StatusCode::Ok && target.value != 0xffffffffu)
                live[37 + index] = target.value;
        }
    }
    auto recording = result.recording_active ? d3d9_binding_ids(dev, result.recording)
                                             : std::array<uint32_t, kD3d9BindingSlots>{};
    const bool live_unchanged = d3d9_reconcile_bindings(host->live_bindings, live);
    const bool recording_unchanged = d3d9_reconcile_bindings(host->recording_bindings, recording);
    static const bool count_refreshes = [] {
        const char *value = os_getenv("RECOMP_D3D9_STATS");
        return value && strcmp(value, "1") == 0;
    }();
    if (count_refreshes)
        recomp::d3d::d3d9_note_binding_refresh(live_unchanged && recording_unchanged, effect_pass);
}
static void d3d9_refresh_effect_bindings(ComObj *dev, bool pass) {
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    auto &host = *dev->d3d9_device;
    const auto &native = recomp::d3d::d3d9_native_state(*host.value);
    if (!host.recording_block && !native.recording_state_block()) {
        const auto &state = native.snapshot();
        if (pass && state.declaration)
            d3d9_fvf_decl_view(dev, state.declaration);
        std::array<uint32_t, kD3d9BindingSlots> released;
        size_t count = 0;
        auto bind = [&](size_t slot, uint32_t id) {
            auto &current = host.live_bindings[slot];
            if (current == id)
                return;
            if (id)
                d3d9_ref_add(id);
            if (current)
                released[count++] = current;
            current = id;
        };
        for (size_t i = 0; i < 16; ++i)
            bind(i, state.textures[i]);
        bind(33, d3d9_view_id(host.shader_views, state.vertex_shader));
        bind(34, d3d9_view_id(host.shader_views, state.pixel_shader));
        bind(35, d3d9_view_id(host.decl_views, state.declaration));
        for (size_t i = 0; i < 4; ++i)
            bind(kD3d9VertexTextureBindingSlot + i, state.textures[17 + i]);
        for (size_t i = 0; i < count; ++i)
            d3d9_ref_del(released[i]);
        return;
    }
#endif
    d3d9_refresh_bindings(dev, pass);
}
static void d3d9_bind_slot(ComObj *dev, size_t slot, uint32_t id) {
    D3d9HostDevice *host = dev->d3d9_device.get();
    if (host->recording_block) {
        d3d9_refresh_bindings(dev);
        return;
    }
    uint32_t &current = host->live_bindings[slot];
    if (current == id)
        return;
    if (id)
        d3d9_ref_add(id);
    if (current)
        d3d9_ref_del(current);
    current = id;
}
static bool d3d9_sync_locked_buffers(X86 *c, ComObj *dev) {
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return false;
    }
    // None of the bound buffers was locked when the draw was queued.
    if (import_queue_on_worker())
        return true;
    if (dev->d3d9_device->gl_renderer_enabled() && !g_writable_native_buffers.load())
        return true;
    auto callbacks = guest_memory_callbacks();
    const auto native_memory = d3d9_native_guest_memory(callbacks);
    auto *host = dev && dev->d3d9_device ? dev->d3d9_device.get() : nullptr;
    for (size_t slot = 16; slot <= 32; ++slot) {
        ComObj *o = com_get(dev->d3d9_device->live_bindings[slot]);
        if (!o || !o->d3d9_resource)
            continue;
        auto &resource = *o->d3d9_resource;
        if (host && host->gl_renderer_enabled() && resource.native_shadow_resources) {
            const bool sync_pending = resource.native_guest_buffer.sync_pending();
            const auto native_status = resource.native_guest_buffer.sync(
                *resource.native_shadow_resources, o->id, native_memory);
            if (native_status != d3d9_gl::NativeGuestBufferStatus::ok) {
                resource.mark_native_buffer_shadow_dirty();
                com_ret(c, d3d9_native_guest_buffer_hresult(native_status));
                return false;
            }
            if (sync_pending)
                resource.mark_native_buffer_shadow_clean(o->id);
            continue;
        }
        if (!resource.guest_buffer)
            continue;
        auto status = recomp::d3d::guest_buffer_sync(**resource.guest_buffer, *resource.value,
                                                     reinterpret_cast<uintptr_t>(&callbacks));
        if (status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, status));
            return false;
        }
    }
    return true;
}
static void d3d9_refresh_block_bindings(ComObj *dev, uint32_t handle) {
    if (!dev || !dev->d3d9_device)
        return;
    recomp::d3d::D3d9BlockBindingsResult result = dev->d3d9_device->state_block_bindings(handle);
    std::set<uint32_t> &refs = dev->d3d9_device->block_refs[handle];
    if (result.status.code == recomp::d3d::StatusCode::Ok)
        d3d9_reconcile(refs, d3d9_binding_set(dev, result.bindings));
}
static void d3d9_drop_block_refs(ComObj *dev, uint32_t handle) {
    if (!dev || !dev->d3d9_device)
        return;
    auto it = dev->d3d9_device->block_refs.find(handle);
    if (it == dev->d3d9_device->block_refs.end())
        return;
    for (uint32_t id : it->second)
        d3d9_ref_del(id);
    dev->d3d9_device->block_refs.erase(it);
}
static void d3d9_drop_all_refs(ComObj *dev) {
    if (!dev || !dev->d3d9_device)
        return;
    D3d9HostDevice *host = dev->d3d9_device.get();
    for (uint32_t id : host->live_bindings)
        if (id)
            d3d9_ref_del(id);
    for (uint32_t id : host->recording_bindings)
        if (id)
            d3d9_ref_del(id);
    host->live_bindings.fill(0);
    host->recording_bindings.fill(0);
    for (auto &entry : host->block_refs)
        for (uint32_t id : entry.second)
            d3d9_ref_del(id);
    host->block_refs.clear();
}
static ComObj *d3d9_make_object(ComObj *dev, ComKind kind, ComIface iface, uint32_t handle,
                                uint32_t out) {
    ComObj *o = com_new(kind);
    if (!o)
        return nullptr;
    o->dev_d3d = dev->id;
    o->d3d9_state_handle = handle;
    com_retain_internal(dev);
    o->d3d9_owner_retained = true;
    uint32_t view = com_view(o, iface);
    if (!view) {
        com_release(o);
        return nullptr;
    }
    com_out_ptr(out, view);
    return o;
}

// ---------------------------------------------------------------------------
// IDirect3D9
// ---------------------------------------------------------------------------
// One adapter, the host window's display. A game that enumerates further gets
// an honest "there is only one".
void D9_RegisterSoftwareDevice(X86 *c) {
    com_ret(c, D3DERR_NOTAVAILABLE);
}
void D9_GetAdapterCount(X86 *c) {
    set_eax(c, 1);
}

// D3DADAPTER_IDENTIFIER9: two 512-byte strings, a 32-byte device name, the
// driver version, four ids, the identifier GUID and the WHQL level.
void D9_GetAdapterIdentifier(X86 *c) {
    uint32_t out = arg(c, 3);
    if (!out || !this_d3d9(c) || arg(c, 1) != 0 || !gm_valid(out, 1100)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9AdapterIdentifierResult result =
        recomp::d3d::d3d9_adapter_identifier(arg(c, 1));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    memset(gm_ptr(out), 0, 1100);
    std::string description(result.description.data(), result.description.size());
    const AdapterProfile *profile = adapter_profile();
    gm_put_str(out, profile ? profile->driver : "wgpu", 512);
    gm_put_str(out + 512, profile ? profile->description : description.c_str(), 512);
    gm_put_str(out + 1024, "\\\\.\\DISPLAY1", 32);
    wr32(out + 1056, profile ? profile->driver_version_low : result.driver_version_low);
    wr32(out + 1060, profile ? profile->driver_version_high : result.driver_version_high);
    wr32(out + 1064, profile ? profile->vendor_id : result.vendor_id);
    wr32(out + 1068, profile ? profile->device_id : result.device_id);
    wr32(out + 1072, result.sub_sys_id);
    wr32(out + 1076, result.revision);
    wr32(out + 1096, result.whql_level);
    com_ret(c, D3D_OK9);
}

static uint32_t d3d9_display_format(uint32_t bpp) {
    return bpp == 32 ? 22u : bpp == 16 ? 23u : 0u;
}
static recomp::d3d::D3d9DisplayMode d3d9_current_display_mode() {
    uint32_t w = 0, h = 0, bpp = 0;
    win32_display_mode(&w, &h, &bpp);
    recomp::d3d::D3d9DisplayMode mode{};
    mode.width = w;
    mode.height = h;
    mode.refresh_rate = (uint32_t)std::lround(host_display_refresh_rate());
    mode.format = d3d9_display_format(bpp);
    return mode;
}
static uint32_t desktop_format9() {
    return d3d9_current_display_mode().format;
}

static void add_display_mode(std::vector<recomp::d3d::D3d9DisplayMode> &modes, uint32_t w,
                             uint32_t h) {
    if (!w || !h)
        return;
    for (const auto &m : modes)
        if (m.width == w && m.height == h)
            return;
    recomp::d3d::D3d9DisplayMode mode{};
    mode.width = w;
    mode.height = h;
    mode.refresh_rate = (uint32_t)std::lround(host_display_refresh_rate());
    mode.format = d3d9_display_format(32);
    modes.push_back(mode);
}

static std::vector<recomp::d3d::D3d9DisplayMode> d3d9_display_modes() {
    std::vector<recomp::d3d::D3d9DisplayMode> modes;
    static const uint32_t kStandard[][2] = {
        {640, 480},   {800, 600},   {1024, 768},  {1152, 864},  {1280, 720},  {1280, 800},
        {1280, 960},  {1280, 1024}, {1366, 768},  {1400, 1050}, {1440, 900},  {1600, 900},
        {1600, 1200}, {1680, 1050}, {1920, 1080}, {1920, 1200}, {1920, 1440}, {2048, 1536},
        {2560, 1440}, {2560, 1600}, {2560, 1920},
    };
    int32_t host_w = 0, host_h = 0;
    const bool has_host_mode = host_display_screen(&host_w, &host_h);
    const char *limit = os_getenv("RECOMP_D3D9_LIMIT_DISPLAY_MODES");
    const bool limit_modes = has_host_mode && limit && strcmp(limit, "1") == 0;
    for (const auto &m : kStandard)
        if (!limit_modes || (m[0] <= uint32_t(host_w) && m[1] <= uint32_t(host_h)))
            add_display_mode(modes, m[0], m[1]);
    if (has_host_mode)
        add_display_mode(modes, (uint32_t)host_w, (uint32_t)host_h);
    return modes;
}

static recomp::d3d::D3d9DisplayMode
d3d9_device_display_mode(const recomp::d3d::D3d9PresentParams &present) {
    if (present.windowed != 0 || !present.width || !present.height)
        return d3d9_current_display_mode();
    recomp::d3d::D3d9DisplayMode mode{};
    mode.width = present.width;
    mode.height = present.height;
    mode.refresh_rate = present.fullscreen_refresh_rate
                            ? present.fullscreen_refresh_rate
                            : (uint32_t)std::lround(host_display_refresh_rate());
    mode.format = d3d9_display_format(32);
    return mode;
}

static void put_mode(uint32_t p, const recomp::d3d::D3d9DisplayMode &mode) {
    if (!p)
        return;
    wr32(p + 0, mode.width);
    wr32(p + 4, mode.height);
    wr32(p + 8, mode.refresh_rate);
    wr32(p + 12, mode.format);
}

void D9_GetAdapterModeCount(X86 *c) {
    if (!this_d3d9(c) || arg(c, 1) != 0 || arg(c, 2) != d3d9_display_format(32)) {
        set_eax(c, 0);
        return;
    }
    set_eax(c, (uint32_t)d3d9_display_modes().size());
}

static void put_display_mode(uint32_t p) {
    if (!p)
        return;
    put_mode(p, d3d9_current_display_mode());
}
void D9_EnumAdapterModes(X86 *c) {
    ComObj *d3d = this_d3d9(c);
    uint32_t out = arg(c, 4);
    uint32_t format = d3d9_display_format(32);
    if (!d3d || arg(c, 1) != 0 || !out || !gm_valid(out, 16) || arg(c, 2) != format) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    std::vector<recomp::d3d::D3d9DisplayMode> modes = d3d9_display_modes();
    uint32_t mode = arg(c, 3);
    if (mode >= modes.size()) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    put_mode(out, modes[mode]);
    com_ret(c, D3D_OK9);
}
void D9_GetAdapterDisplayMode(X86 *c) {
    ComObj *d3d = this_d3d9(c);
    uint32_t out = arg(c, 2);
    if (!d3d || arg(c, 1) != 0 || !out || !gm_valid(out, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (desktop_format9() == 0) {
        com_ret(c, D3DERR_NOTAVAILABLE);
        return;
    }
    put_display_mode(out);
    com_ret(c, D3D_OK9);
}
void D9_CheckDeviceType(X86 *c) {
    if (!this_d3d9(c)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9CheckDeviceTypeRequest request{};
    request.adapter = arg(c, 1);
    request.device_type = arg(c, 2);
    request.adapter_format = arg(c, 3);
    request.backbuffer_format = arg(c, 4);
    request.windowed = arg(c, 5);
    com_ret(c, bridge_result(c, recomp::d3d::d3d9_check_device_type(request)));
}
void D9_CheckDeviceFormat(X86 *c) {
    if (!this_d3d9(c)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9CheckDeviceFormatRequest request{};
    request.adapter = arg(c, 1);
    request.device_type = arg(c, 2);
    request.adapter_format = arg(c, 3);
    request.usage = arg(c, 4);
    request.resource_type = arg(c, 5);
    request.check_format = arg(c, 6);
    com_ret(c, bridge_result(c, recomp::d3d::d3d9_check_device_format(request)));
}
// D3DMULTISAMPLE_TYPE and quality as a sample count: 2x and 4x, which every
// Apple GPU renders. NONMASKABLE (1) offers them as quality levels 0 and 1.
static uint32_t multisample_count(uint32_t type, uint32_t quality) {
    if (type == 1)
        return quality == 0 ? 2 : 4;
    if (type >= 2)
        return type >= 4 ? 4 : 2;
    return 0;
}
// (this, Adapter, DeviceType, SurfaceFormat, Windowed, MultiSampleType,
// pQualityLevels)
void D9_CheckDeviceMultiSampleType(X86 *c) {
    uint32_t quality = arg(c, 6);
    if (!this_d3d9(c) || (quality && !gm_valid(quality, 4))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9CheckMultiSampleRequest request{};
    request.adapter = arg(c, 1);
    request.device_type = arg(c, 2);
    request.surface_format = arg(c, 3);
    request.windowed = arg(c, 4);
    request.multisample_type = arg(c, 5);
    recomp::d3d::ValueResult result = recomp::d3d::d3d9_check_device_multisample_type(request);
    if (result.status.code == recomp::d3d::StatusCode::Ok && quality)
        wr32(quality, result.value);
    com_ret(c, bridge_result(c, result.status));
}
void D9_CheckDepthStencilMatch(X86 *c) {
    if (!this_d3d9(c)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9CheckDepthStencilRequest request{};
    request.adapter = arg(c, 1);
    request.device_type = arg(c, 2);
    request.adapter_format = arg(c, 3);
    request.render_target_format = arg(c, 4);
    request.depth_stencil_format = arg(c, 5);
    com_ret(c, bridge_result(c, recomp::d3d::d3d9_check_depth_stencil_match(request)));
}
void D9_CheckDeviceFormatConversion(X86 *c) {
    if (!this_d3d9(c)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9CheckFormatConversionRequest request{};
    request.adapter = arg(c, 1);
    request.device_type = arg(c, 2);
    request.source_format = arg(c, 3);
    request.destination_format = arg(c, 4);
    com_ret(c, bridge_result(c, recomp::d3d::d3d9_check_device_format_conversion(request)));
}

static void write_device_caps(uint32_t out, const recomp::d3d::D3d9CapsResult &result) {
    constexpr uint32_t vertex_shader_version = 196;
    constexpr uint32_t pixel_shader_version = 204;
    constexpr uint32_t pixel_shader_20_caps = 264;
    constexpr uint32_t max_vertex_shader_instructions = 296;
    constexpr uint32_t max_pixel_shader_instructions = 300;
    memcpy(gm_ptr(out), result.caps.data(), 304);
    const char *shader_model_override = os_getenv("RECOMP_D3D9_EXPERIMENTAL_SM3");
    const bool shader_model_3 = shader_model_override ? strcmp(shader_model_override, "1") == 0
                                                      : RECOMP_D3D9_SHADER_MODEL >= 3;
    if (shader_model_3) {
        wr32(out + vertex_shader_version, 0xfffe0300u);
        wr32(out + pixel_shader_version, 0xffff0300u);
        wr32(out + max_vertex_shader_instructions, 512);
        wr32(out + max_pixel_shader_instructions, 512);
    }
    if (!RECOMP_D3D9_ADVERTISE_PIXEL_SHADERS) {
        wr32(out + pixel_shader_version, 0);
        memset(gm_ptr(out + pixel_shader_20_caps), 0, 5 * sizeof(uint32_t));
    }
}

static void configure_d3d9_shader_model() {
    const char *shader_model_override = os_getenv("RECOMP_D3D9_EXPERIMENTAL_SM3");
    const bool explicit_override = shader_model_override && *shader_model_override;
    if (!explicit_override && RECOMP_D3D9_SHADER_MODEL >= 3) {
        os_setenv("RECOMP_D3D9_EXPERIMENTAL_SM3", "1");
        shader_model_override = os_getenv("RECOMP_D3D9_EXPERIMENTAL_SM3");
    }
    const bool shader_model_3 = shader_model_override ? strcmp(shader_model_override, "1") == 0
                                                      : RECOMP_D3D9_SHADER_MODEL >= 3;
    const char *source = explicit_override ? "environment" : "game_config";
    fprintf(stderr, "[d3d9] shader capabilities: model=%d source=%s\n", shader_model_3 ? 3 : 2,
            source);
}

static bool d3d9_gl_backend_requested() {
    const char *backend = os_getenv("RECOMP_D3D9_BACKEND");
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    return !backend || !*backend || strcmp(backend, "gl") == 0;
#else
    return backend && strcmp(backend, "gl") == 0;
#endif
}

static void d3d9_log_backend(const char *selected) {
    const char *requested = os_getenv("RECOMP_D3D9_BACKEND");
    fprintf(stderr, "[d3d9] backend=%s requested=%s\n", selected,
            requested && *requested ? requested : "unset");
    if (requested && *requested && strcmp(requested, "gl") != 0 && strcmp(requested, "wgpu") != 0 &&
        strcmp(requested, "deko3d") != 0)
        LOGW("d3d9: RECOMP_D3D9_BACKEND=%s is not gl, wgpu or deko3d; rendering with %s", requested,
             selected);
}

void D9_GetDeviceCaps(X86 *c) {
    uint32_t out = arg(c, 3);
    if (!this_d3d9(c) || arg(c, 1) != 0 || arg(c, 2) < D3DDEVTYPE_HAL || arg(c, 2) > 3 || !out ||
        !gm_valid(out, 304)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (arg(c, 2) != D3DDEVTYPE_HAL) {
        com_ret(c, D3DERR_NOTAVAILABLE);
        return;
    }
    recomp::d3d::D3d9CapsResult result = recomp::d3d::d3d9_adapter_caps(arg(c, 1));
    if (result.status.code != recomp::d3d::StatusCode::Ok || result.caps.size() != 304) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    write_device_caps(out, result);
    com_ret(c, D3D_OK9);
}
void D9_GetAdapterMonitor(X86 *c) {
    if (!this_d3d9(c) || arg(c, 1) != 0) {
        set_eax(c, 0);
        return;
    }
    set_eax(c, 1); // a non-null HMONITOR
}

void D9_CreateDevice(X86 *c) {
    ComObj *d3d = this_d3d9(c);
    uint32_t present = arg(c, 5), out = arg(c, 6);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_out_ptr(out, 0);
    if (!d3d) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!present || !gm_valid(present, 56)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9DeviceRequest request{};
    request.adapter = arg(c, 1);
    request.device_type = arg(c, 2);
    request.behavior_flags = arg(c, 4);
    request.full_detail_mips = RECOMP_D3D9_FULL_DETAIL_MIPS;
    request.present.width = rd32(present + 0);
    request.present.height = rd32(present + 4);
    request.present.format = rd32(present + 8);
    request.present.count = rd32(present + 12);
    request.present.multisample_type = rd32(present + 16);
    request.present.multisample_quality = rd32(present + 20);
    request.present.swap_effect = rd32(present + 24);
    request.present.windowed = rd32(present + 32);
    request.present.enable_auto_depth_stencil = rd32(present + 36);
    request.present.auto_depth_stencil_format = rd32(present + 40);
    request.present.flags = rd32(present + 44);
    request.present.fullscreen_refresh_rate = rd32(present + 48);
    request.present.presentation_interval = rd32(present + 52);
    uint32_t focus_window = arg(c, 3);
    uint32_t device_window = rd32(present + 28);
    if (!device_window)
        device_window = focus_window;
    if (focus_window && !host_window_rect(focus_window, nullptr, nullptr, nullptr, nullptr)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (request.present.windowed) {
        int32_t w = 0, h = 0;
        if (!device_window || !host_window_rect(device_window, nullptr, nullptr, &w, &h) ||
            w <= 0 || h <= 0) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        if (!request.present.width)
            request.present.width = (uint32_t)w;
        if (!request.present.height)
            request.present.height = (uint32_t)h;
    } else if (!focus_window || !win32_top_level(focus_window) || !device_window ||
               !win32_top_level(device_window)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    request.display_mode = d3d9_device_display_mode(request.present);
    ComObj *dev = com_new(K_D3D9DEVICE);
    if (!dev) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    dev->dev_d3d = d3d->id;
    com_addref(d3d);
    dev->d3d9_focus_window = focus_window;
    dev->hwnd = device_window;
    dev->d3d9_device = std::make_shared<D3d9HostDevice>();
    uint16_t previous_cw = c->fpu_cw;
    d3d9_setup_guest_fpu(c, request.behavior_flags);
    LOGW("d3d9: CreateDevice windowed=%u %ux%u fmt=%u count=%u msaa=%u/%u swap=%u flags=0x%x "
         "refresh=%u interval=0x%x behavior=0x%x desktop=%ux%u fmt=%u FPU CW %04x -> %04x",
         request.present.windowed, request.present.width, request.present.height,
         request.present.format, request.present.count, request.present.multisample_type,
         request.present.multisample_quality, request.present.swap_effect, request.present.flags,
         request.present.fullscreen_refresh_rate, request.present.presentation_interval,
         request.behavior_flags, request.display_mode.width, request.display_mode.height,
         request.display_mode.format, previous_cw, c->fpu_cw);
    recomp::d3d::D3d9CreateResult result =
        recomp::d3d::d3d9_create_device(*dev->d3d9_device->value, request);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_release(dev);
        com_ret(c, bridge_result(c, result.status));
        return;
    }
#if defined(RECOMP_D3D9_DEKO3D)
    {
        std::string error;
        const uint32_t depth =
            result.present.enable_auto_depth_stencil ? result.present.auto_depth_stencil_format : 0;
        if (!dev->d3d9_device->enable_deko_renderer(result.present.width, result.present.height,
                                                    result.present.format, depth, error)) {
            com_release(dev);
            com_ret(c, bridge_result(c, recomp::d3d::Status{recomp::d3d::StatusCode::Unsupported,
                                                            rust::String(error.c_str())}));
            return;
        }
        LOGW("d3d9: selected experimental deko3d backend (%ux%u)", result.present.width,
             result.present.height);
    }
#else
    if (d3d9_gl_backend_requested()) {
        std::string error;
        const uint32_t depth_format =
            result.present.enable_auto_depth_stencil ? result.present.auto_depth_stencil_format : 0;
        if (!dev->d3d9_device->enable_gl_renderer(result.present.width, result.present.height,
                                                  result.present.format, depth_format, error)) {
            com_release(dev);
            com_ret(c, bridge_result(c, recomp::d3d::Status{recomp::d3d::StatusCode::Unsupported,
                                                            rust::String(error.c_str())}));
            return;
        }
        LOGW("d3d9: selected experimental OpenGL backend (%ux%u, format=%u, depth=%u); "
             "bound-buffer and UP draw paths are enabled; render-target/effect coverage remains "
             "partial",
             result.present.width, result.present.height, result.present.format, depth_format);
    }
#endif
    d3d9_log_backend(dev->d3d9_device->deko_enabled() ? "deko3d"
                     : d3d9_gl_backend_requested()    ? "gl"
                                                      : "wgpu");
    uint32_t view = com_view(dev, IF_D3DDEVICE9);
    if (!view) {
        com_release(dev);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    wr32(present + 0, result.present.width);
    wr32(present + 4, result.present.height);
    wr32(present + 8, result.present.format);
    wr32(present + 12, result.present.count);
    wr32(present + 16, result.present.multisample_type);
    wr32(present + 20, result.present.multisample_quality);
    wr32(present + 24, result.present.swap_effect);
    wr32(present + 36, result.present.enable_auto_depth_stencil);
    wr32(present + 40, result.present.auto_depth_stencil_format);
    wr32(present + 44, result.present.flags);
    wr32(present + 48, result.present.fullscreen_refresh_rate);
    wr32(present + 52, result.present.presentation_interval);
    dev->width = result.present.width;
    dev->height = result.present.height;
    dev->d3d9_backbuffer_count = result.present.count ? result.present.count : 1;
    dev->bpp = 32;
    d3d9_sync_virtual_display(c, dev, dev->hwnd);
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

static ComObj *device_backbuffer(ComObj *dev);
static ComObj *device_depthbuffer(ComObj *dev);

// DIVERGENCE(original): accept gamma updates without changing host output.
void Dev_SetGammaRamp(X86 *c) {
    log_once("d3d9.device.SetGammaRamp",
             "d3d9: SetGammaRamp ignored; gamma correction is not implemented");
    com_ret(c, 0);
}

// (this, pRect)
void Dev_SetScissorRect(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t r = arg(c, 1);
    if (!dev || !dev->d3d9_device || !r || !gm_valid(r, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(
                   c, dev->d3d9_device->set_scissor((int32_t)rd32(r), (int32_t)rd32(r + 4),
                                                    (int32_t)rd32(r + 8), (int32_t)rd32(r + 12))));
}

static ComObj *device_backbuffer(ComObj *dev);
static ComObj *device_depthbuffer(ComObj *dev);

static void d3d9_reset_transaction(ComObj *dev, recomp::d3d::D3d9ResetRequest &request,
                                   recomp::d3d::D3d9ResetResult &result) {
    recomp::d3d::ValuesResult ids = dev->d3d9_device->registered_resource_ids();
    if (ids.status.code != recomp::d3d::StatusCode::Ok) {
        result.present = request.present;
        result.status = ids.status;
        return;
    }
    const auto &bindings = dev->d3d9_device->live_bindings;
    std::vector<ComObj *> retained;
    for (uint32_t id : ids.values) {
        ComObj *o = com_get(id);
        if (!o || !o->d3d9_resource || o->d3d9_parent || o->d3d9_implicit ||
            o->dev_d3d != dev->id) {
            LOGW("d3d9: reset holder %u is not a root resource of this device", id);
            result.present = request.present;
            result.status.code = recomp::d3d::StatusCode::InvalidArgument;
            return;
        }
        if (o->refs == o->internal_refs &&
            o->refs == std::count(bindings.begin(), bindings.end(), id))
            request.binding_only_resources.push_back(id);
        else
            retained.push_back(o);
    }
    result = dev->d3d9_device->reset(request);
    if (result.status.code != recomp::d3d::StatusCode::Ok)
        return;
    for (ComObj *o : retained) {
        recomp::d3d::Status prepared =
            dev->d3d9_device->prepare_resource_reset(o->id, *o->d3d9_resource);
        if (prepared.code != recomp::d3d::StatusCode::Ok) {
            dev->d3d9_device->abort_reset();
            result.status = prepared;
            return;
        }
    }
    recomp::d3d::Status ready = dev->d3d9_device->reset_ready();
    if (ready.code != recomp::d3d::StatusCode::Ok) {
        dev->d3d9_device->abort_reset();
        result.status = ready;
        return;
    }
    for (ComObj *o : retained)
        dev->d3d9_device->commit_resource_reset(o->id, *o->d3d9_resource);
    result = dev->d3d9_device->finish_reset();
    d3d9_refresh_bindings(dev);
}

void Dev_Reset(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t present = arg(c, 1);
    if (!dev || !present) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!dev->d3d9_device || !gm_valid(present, 56)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9ResetRequest request{};
    request.present.width = rd32(present + 0);
    request.present.height = rd32(present + 4);
    request.present.format = rd32(present + 8);
    request.present.count = rd32(present + 12);
    request.present.multisample_type = rd32(present + 16);
    request.present.multisample_quality = rd32(present + 20);
    request.present.swap_effect = rd32(present + 24);
    request.present.windowed = rd32(present + 32);
    request.present.enable_auto_depth_stencil = rd32(present + 36);
    request.present.auto_depth_stencil_format = rd32(present + 40);
    request.present.flags = rd32(present + 44);
    request.present.fullscreen_refresh_rate = rd32(present + 48);
    request.present.presentation_interval = rd32(present + 52);
    uint32_t focus_window = dev->d3d9_focus_window;
    uint32_t device_window = rd32(present + 28);
    if (!device_window)
        device_window = focus_window;
    bool windowed = request.present.windowed != 0;
    request.window_valid = false;
    if (windowed) {
        int32_t w = 0, h = 0;
        if (device_window && host_window_rect(device_window, nullptr, nullptr, &w, &h) && w > 0 &&
            h > 0) {
            if (!request.present.width)
                request.present.width = (uint32_t)w;
            if (!request.present.height)
                request.present.height = (uint32_t)h;
            request.window_valid = true;
        }
    } else {
        request.window_valid = focus_window && win32_top_level(focus_window) && device_window &&
                               win32_top_level(device_window);
    }
    request.implicit_external_refs = implicit_surface_externally_referenced(dev->d3d9_backbuffer) ||
                                     implicit_surface_externally_referenced(dev->d3d9_depthbuffer);
    request.display_mode = d3d9_device_display_mode(request.present);
    recomp::d3d::D3d9ResetResult result{};
    d3d9_reset_transaction(dev, request, result);
    wr32(present + 0, result.present.width);
    wr32(present + 4, result.present.height);
    wr32(present + 8, result.present.format);
    wr32(present + 12, result.present.count);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    gdi_forget_surface(dev->id);
    if (dev->hwnd != device_window)
        win32_uncover_display(c, dev->hwnd);
    dev->hwnd = device_window;
    dev->d3d9_backbuffer_count = result.present.count ? result.present.count : 1;
    device_discard_implicit_surfaces(dev);
    d3d9_sync_virtual_display(c, dev, dev->hwnd);
    LOGW("d3d9: Reset to %ux%u windowed=%u", request.present.width, request.present.height,
         request.present.windowed);
    com_ret(c, D3D_OK9);
}

void Dev_TestCooperativeLevel(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->test_cooperative_level();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (result.value == 1) {
        com_ret(c, D3DERR_DEVICELOST);
        return;
    }
    if (result.value == 2) {
        com_ret(c, D3DERR_DEVICENOTRESET);
        return;
    }
    com_ret(c, D3D_OK9);
}

void Dev_ValidateDevice(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t passes = arg(c, 1);
    if (!dev || !dev->d3d9_device || (passes && !gm_valid(passes, 4))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    auto result = dev->d3d9_device->test_cooperative_level();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (result.value != 0) {
        com_ret(c, D3DERR_DEVICELOST);
        return;
    }
    // The renderer implements supported texture blending in a single pass.
    // Detailed state validation occurs when building the draw pipeline.
    if (passes)
        wr32(passes, 1);
    com_ret(c, D3D_OK9);
}

void Dev_GetAvailableTextureMem(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->available_texture_mem();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        std::string message(result.status.message.data(), result.status.message.size());
        if (result.status.code == recomp::d3d::StatusCode::Unsupported ||
            message.find("only on the Metal backend") != std::string::npos) {
            log_once("d3d9.available_texture_mem.fallback",
                     "d3d9: GetAvailableTextureMem fallback (512 MB) on non-Metal backend");
            set_eax(c, 512u * 1024u * 1024u);
            return;
        }
        LOGW("d3d9: GetAvailableTextureMem: %s", message.c_str());
        imports_unsupported(c);
        return;
    }
    set_eax(c, result.value);
}
void Dev_GetNumberOfSwapChains(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    set_eax(c, dev->d3d9_device->number_of_swap_chains().value);
}
// (this, iSwapChain, pMode)
void Dev_GetDisplayMode(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !out || !gm_valid(out, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (arg(c, 1) != 0 || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9DisplayMode mode = d3d9_current_display_mode();
    recomp::d3d::D3d9DisplayModeRequest request{};
    request.swap_chain = arg(c, 1);
    request.width = mode.width;
    request.height = mode.height;
    request.refresh_rate = mode.refresh_rate;
    request.format = mode.format;
    recomp::d3d::D3d9DisplayModeResult result = dev->d3d9_device->display_mode(request);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    wr32(out + 0, result.width);
    wr32(out + 4, result.height);
    wr32(out + 8, result.refresh_rate);
    wr32(out + 12, result.format);
    com_ret(c, D3D_OK9);
}
void Dev_GetDirect3D(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *d3d = dev ? com_get(dev->dev_d3d) : nullptr;
    uint32_t out = arg(c, 1);
    if (!d3d || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t view = com_view(d3d, IF_D3D9);
    if (!view) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_addref(d3d);
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}
void Dev_GetCreationParameters(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9CreationParametersResult result =
        recomp::d3d::d3d9_creation_parameters(*dev->d3d9_device->value);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    wr32(out + 0, result.parameters.adapter);
    wr32(out + 4, result.parameters.device_type);
    wr32(out + 8, dev->d3d9_focus_window);
    wr32(out + 12, result.parameters.behavior_flags);
    com_ret(c, D3D_OK9);
}
void Dev_GetDeviceCaps(X86 *c) {
    uint32_t out = arg(c, 1);
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 304)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9CapsResult result = dev->d3d9_device->caps();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (result.caps.size() >= 304)
        write_device_caps(out, result);
    com_ret(c, D3D_OK9);
}
void Dev_EvictManagedResources(X86 *c) {
    com_ret(c, this_device9(c) ? D3D_OK9 : D3DERR_INVALIDCALL);
}
void Dev_SetSoftwareVertexProcessing(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    dev->d3d9_software_vp = arg(c, 1) != 0;
    com_ret(c, D3D_OK9);
}
void Dev_GetSoftwareVertexProcessing(X86 *c) {
    ComObj *dev = this_device9(c);
    com_ret(c, (dev && dev->d3d9_software_vp) ? 1u : 0u);
}
void Dev_BeginScene(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(c, dev->d3d9_device->begin_scene()));
}
void Dev_EndScene(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(c, dev->d3d9_device->end_scene()));
}
// Defined with the resources below.
static ComObj *device_backbuffer(ComObj *dev);

// (this, Count, pRects, Flags, Color, Z, Stencil). Only the colour target is
// real so far: a 32-bit surface is filled with the colour, over the listed
// D3DRECTs or the whole surface.
void Dev_Clear(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t count = arg(c, 1), rects = arg(c, 2), flags = arg(c, 3), color = arg(c, 4);
    if (!dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if ((!count && rects) ||
        (count && (count > 0x0fffffffu || !rects || !gm_fits(rects, count * 16u)))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    std::vector<recomp::d3d::D3d9Rect> list;
    list.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        recomp::d3d::D3d9Rect r;
        uint32_t a = rects + i * 16u;
        r.left = (int32_t)rd32(a);
        r.top = (int32_t)rd32(a + 4);
        r.right = (int32_t)rd32(a + 8);
        r.bottom = (int32_t)rd32(a + 12);
        list.push_back(r);
    }
    float z;
    uint32_t zbits = arg(c, 5);
    memcpy(&z, &zbits, 4);
    rust::Slice<const recomp::d3d::D3d9Rect> rect_slice(list.empty() ? nullptr : list.data(),
                                                        list.size());
    const auto lookup = [dev](uint32_t id) -> D3d9HostResource * {
        ComObj *resource = com_get(id);
        if (!resource || resource->dev_d3d != dev->id)
            return nullptr;
        return resource->d3d9_resource.get();
    };
    com_ret(c, bridge_result(
                   c, dev->d3d9_device->clear(lookup, flags, color, z, arg(c, 6), rect_slice)));
}

// (this, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion). The back
// buffer goes to the host as a 32-bit frame: the first thing this module puts
// on screen.
void Dev_Present(X86 *c) {
    FRAME_METRIC_SCOPE(Present);
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (arg(c, 3) && arg(c, 3) != dev->hwnd) {
        LOGW("d3d9: Present hDestWindowOverride %08x is not the device window %08x", arg(c, 3),
             dev->hwnd);
        imports_unsupported(c);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9Rect sr{}, dr{};
    bool have_src = arg(c, 1) != 0;
    bool have_dst = arg(c, 2) != 0;
    if ((have_src && !read_guest_rect(arg(c, 1), &sr)) ||
        (have_dst && !read_guest_rect(arg(c, 2), &dr))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    rust::Slice<const recomp::d3d::D3d9Rect> srs(have_src ? &sr : nullptr, have_src ? 1 : 0);
    rust::Slice<const recomp::d3d::D3d9Rect> drs(have_dst ? &dr : nullptr, have_dst ? 1 : 0);
    const auto present_params = dev->d3d9_device->effective_present();
    const bool fullscreen = present_params.windowed == 0;
    if (dev->d3d9_device->gl_renderer_enabled()) {
        bool direct_presented = false;
        auto result = dev->d3d9_device->present(srs, drs, &direct_presented);
        if (result.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, result.status));
            return;
        }
        if (direct_presented && result.width && result.height && result.bytes.empty()) {
            note_d3d9_present(int(result.width), int(result.height));
            com_ret(c, D3D_OK9);
            return;
        }
        if (!result.width || !result.height || direct_presented ||
            result.bytes.size() != size_t(result.width) * result.height * 4u) {
            com_ret(c,
                    bridge_result(
                        c, recomp::d3d::Status{
                               recomp::d3d::StatusCode::Backend,
                               rust::String("D3D9 GL Present returned invalid RGBA8 dimensions")}));
            return;
        }
        dx_dump_frame_rgba(result.bytes.data(), result.width, result.height);
        std::vector<uint32_t> argb(size_t(result.width) * result.height);
        for (size_t i = 0; i < argb.size(); ++i)
            argb[i] = 0xff000000u | uint32_t(result.bytes[i * 4]) << 16 |
                      uint32_t(result.bytes[i * 4 + 1]) << 8 | uint32_t(result.bytes[i * 4 + 2]);
        gdi_present_surface(dev->id, dev->hwnd, argb.data(), int(result.width), int(result.height),
                            fullscreen, !fullscreen);
        note_d3d9_present(int(result.width), int(result.height));
        com_ret(c, D3D_OK9);
        return;
    }
    int32_t client_w = 0, client_h = 0;
    const bool direct =
        fullscreen ||
        (host_window_visible(dev->hwnd) &&
         host_window_rect(dev->hwnd, nullptr, nullptr, &client_w, &client_h) &&
         client_w == int32_t(present_params.width) && client_h == int32_t(present_params.height));
    bool presented = false;
    if (!dx_dump_enabled() && direct && host_display_defer_d3d9_readback()) {
        auto result = dev->d3d9_device->present_deferred(srs, drs);
        if (result.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, result.status));
            return;
        }
        // Keep the latest presented image available to GDI on demand,
        // exactly as for native texture handoff.
        gdi_present_external(dev->id, dev->hwnd, (int)result.width, (int)result.height, fullscreen,
                             !fullscreen, fetch_presented);
        note_d3d9_present((int)result.width, (int)result.height);
        presented = true;
    }
    if (!presented && !dx_dump_enabled() && direct && dev->d3d9_device->native_present_available) {
        auto result = dev->d3d9_device->present_handoff(srs, drs);
        if (result.status.code == recomp::d3d::StatusCode::Ok) {
            presented = host_display_present_owned_texture(
                result.handoff.texture, (int)result.handoff.width, (int)result.handoff.height,
                reinterpret_cast<void *>(result.handoff.lease),
                [](void *lease) {
                    return recomp::d3d::present_lease_ready(reinterpret_cast<size_t>(lease));
                },
                [](void *lease) {
                    recomp::d3d::release_present_lease(reinterpret_cast<size_t>(lease));
                });
            if (presented) {
                dev->d3d9_device->commit_present();
                gdi_present_external(dev->id, dev->hwnd, (int)result.handoff.width,
                                     (int)result.handoff.height, fullscreen, !fullscreen,
                                     fetch_presented);
            } else {
                dev->d3d9_device->native_present_available = false;
                LOGW("d3d9: presenter declined native texture handoff; using RGBA readback");
            }
        } else if (result.status.code != recomp::d3d::StatusCode::Unsupported) {
            com_ret(c, bridge_result(c, result.status));
            return;
        } else {
            dev->d3d9_device->native_present_available = false;
            std::string message(result.status.message.data(), result.status.message.size());
            LOGW("d3d9: %s; using RGBA readback", message.c_str());
        }
    }
    if (!presented) {
        recomp::d3d::D3d9FrameResult result = dev->d3d9_device->present(srs, drs);
        if (result.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, result.status));
            return;
        }
        if (!result.bytes.empty() && result.width && result.height) {
            dx_dump_frame_rgba(result.bytes.data(), result.width, result.height);
            const size_t count = size_t(result.width) * result.height;
            std::vector<uint32_t> argb(count);
            for (size_t i = 0; i < count; ++i)
                argb[i] = 0xff000000u | uint32_t(result.bytes[i * 4]) << 16 |
                          uint32_t(result.bytes[i * 4 + 1]) << 8 |
                          uint32_t(result.bytes[i * 4 + 2]);
            gdi_present_surface(dev->id, dev->hwnd, argb.data(), (int)result.width,
                                (int)result.height, fullscreen, !fullscreen);
        }
    }
    const uint32_t immediate = 0x80000000u;
    uint32_t interval = present_params.presentation_interval;
    if (RECOMP_D3D9_PACE_FULLSCREEN_PRESENT && fullscreen && interval == immediate)
        interval = 1;
    if (interval != immediate) {
        const int refreshes = interval >= 8u ? 4 : interval >= 4u ? 3 : interval == 2u ? 2 : 1;
        const double delay = host_present_refresh_delay(refreshes);
        if (delay > 0)
            guest_sleep_ms((uint32_t)(delay * 1000.0));
    }
    com_ret(c, D3D_OK9);
}

static void d3d9_free_staging(D3d9Staging &staging) {
    if (staging.addr)
        heap_free(staging.addr);
    staging = {};
}

static void d3d9_release_staging(D3d9HostResource *h,
                                 d3d9_gl::NativeGuestBufferBudget *native_budget) {
    if (!h)
        return;
    if (h->native_guest_buffer.staging_address()) {
        const bool was_writable = h->native_guest_buffer.sync_pending();
        auto callbacks = guest_memory_callbacks();
        const auto status = native_budget ? h->native_guest_buffer.release(
                                                *native_budget, d3d9_native_guest_memory(callbacks))
                                          : d3d9_gl::NativeGuestBufferStatus::invalid_request;
        d3d9_note_native_buffer_lock(was_writable, h->native_guest_buffer.sync_pending());
        if (status != d3d9_gl::NativeGuestBufferStatus::ok)
            LOGW("d3d9: native GL guest buffer release failed (%u)", static_cast<unsigned>(status));
    }
    if (h->guest_buffer) {
        auto callbacks = guest_memory_callbacks();
        auto status = recomp::d3d::guest_buffer_release(**h->guest_buffer, d3d9_buffer_budget(),
                                                        reinterpret_cast<uintptr_t>(&callbacks));
        if (status.code != recomp::d3d::StatusCode::Ok)
            LOGW("d3d9: guest buffer release failed: %s", status.message.c_str());
        h->guest_buffer.reset();
    }
    if (h->guest_texture) {
        auto callbacks = guest_memory_callbacks();
        auto status = recomp::d3d::guest_texture_release(**h->guest_texture,
                                                         reinterpret_cast<uintptr_t>(&callbacks));
        if (status.code != recomp::d3d::StatusCode::Ok)
            LOGW("d3d9: guest texture release failed: %s", status.message.c_str());
        h->guest_texture.reset();
    }
    for (auto &entry : h->staging)
        d3d9_free_staging(entry.second);
    h->staging.clear();
}

static void d3d9_resource_destroy(ComObj *o) {
    D3d9HostDevice *native_device = nullptr;
    if (o->d3d9_resource && o->dev_d3d) {
        if (ComObj *dev = com_get(o->dev_d3d)) {
            if (dev->d3d9_device) {
                native_device = dev->d3d9_device.get();
                dev->d3d9_device->unregister_resource(o->id, *o->d3d9_resource);
            }
        }
    }
    if (!o->d3d9_parent && o->d3d9_resource)
        d3d9_release_staging(o->d3d9_resource.get(),
                             native_device ? &native_device->native_buffer_budget : nullptr);
    o->d3d9_resource.reset();
    if (o->d3d9_parent_retained) {
        o->d3d9_parent_retained = false;
        if (ComObj *parent = com_get(o->d3d9_parent))
            com_release_internal(parent);
    }
    o->d3d9_parent = 0;
    if (o->d3d9_owner_retained) {
        o->d3d9_owner_retained = false;
        if (ComObj *dev = com_get(o->dev_d3d))
            com_release_internal(dev);
    }
    o->dev_d3d = 0;
}

static const uint32_t USAGE_RENDERTARGET = 1, USAGE_DEPTHSTENCIL = 2;

static void d3d9_register_wgpu_resource(ComObj *dev, ComObj *o) {
    if (!dev || !dev->d3d9_device || !o || !o->d3d9_resource)
        return;
    recomp::d3d::Status status = dev->d3d9_device->register_resource(o->id, *o->d3d9_resource);
    if (status.code != recomp::d3d::StatusCode::Ok) {
        std::string message(status.message.data(), status.message.size());
        LOGW("d3d9: register resource %u failed: %s", o->id, message.c_str());
    }
}

static void create_buffer_wgpu(X86 *c, recomp::d3d::D3d9BufferKind kind) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 5);
    auto callbacks = guest_memory_callbacks();
    bool vertex = kind == recomp::d3d::D3d9BufferKind::Vertex;
    auto prepared = recomp::d3d::guest_buffer_prepare_create(
        reinterpret_cast<uintptr_t>(&callbacks), out, vertex, arg(c, 1), arg(c, 2), arg(c, 3),
        arg(c, 4), arg(c, 6) != 0);
    if (prepared.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, prepared.status));
        return;
    }
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    auto resource = std::make_shared<D3d9HostResource>();
    recomp::d3d::Status status = resource->create_buffer(*dev->d3d9_device, prepared.request);
    if (status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, status));
        return;
    }
    ComKind resource_kind = vertex ? K_D3D9VB : K_D3D9IB;
    ComIface resource_iface = vertex ? IF_D3DVERTEXBUFFER9 : IF_D3DINDEXBUFFER9;
    ComObj *buffer = com_new(resource_kind);
    if (!buffer) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    buffer->d3d9_resource = std::move(resource);
    buffer->dev_d3d = dev->id;
    com_retain_internal(dev);
    buffer->d3d9_owner_retained = true;
    d3d9_register_wgpu_resource(dev, buffer);
    uint32_t view = com_view(buffer, resource_iface);
    if (!view) {
        com_release(buffer);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    status =
        recomp::d3d::guest_publish_interface(reinterpret_cast<uintptr_t>(&callbacks), out, view);
    if (status.code != recomp::d3d::StatusCode::Ok) {
        com_release(buffer);
        com_ret(c, bridge_result(c, status));
        return;
    }
    com_ret(c, D3D_OK9);
}

static ComObj *level_owner(ComObj *o, uint32_t *face, uint32_t *level, bool *volume) {
    *face = 0;
    *level = 0;
    *volume = false;
    if (!o)
        return nullptr;
    if (o->d3d9_parent) {
        *face = o->d3d9_face;
        *level = o->d3d9_level;
        *volume = o->d3d9_volume;
        return com_get(o->d3d9_parent);
    }
    return o;
}

static ComObj *com_level_view(ComObj *tex, uint32_t face, uint32_t level, bool volume) {
    if (!tex || !tex->d3d9_resource)
        return nullptr;
    uint32_t slot;
    if (volume)
        slot = level;
    else if (tex->kind == K_D3D9CUBETEXTURE)
        slot = face + 6u * level;
    else
        slot = level;
    if (tex->d3d9_levels.size() <= slot)
        tex->d3d9_levels.resize(slot + 1, 0);
    ComObj *s = com_get(tex->d3d9_levels[slot]);
    if (s) {
        com_addref(s);
        return s;
    }
    s = com_new(volume ? K_D3D9VOLUME : K_D3D9SURFACE);
    if (!s)
        return nullptr;
    s->d3d9_resource = tex->d3d9_resource;
    s->d3d9_parent = tex->id;
    s->d3d9_face = face;
    s->d3d9_level = level;
    s->d3d9_volume = volume;
    s->dev_d3d = tex->dev_d3d;
    if (ComObj *dev = com_get(tex->dev_d3d)) {
        com_retain_internal(dev);
        s->d3d9_owner_retained = true;
    }
    com_retain_internal(tex);
    s->d3d9_parent_retained = true;
    tex->d3d9_levels[slot] = s->id;
    if (s->dev_d3d) {
        if (ComObj *dev = com_get(s->dev_d3d)) {
            if (dev->d3d9_device) {
                recomp::d3d::Status status = dev->d3d9_device->register_resource_view(
                    s->id, *s->d3d9_resource, face, level, volume);
                if (!d3d_bridge_ok(status)) {
                    tex->d3d9_levels[slot] = 0;
                    com_release(s);
                    return nullptr;
                }
            }
        }
    }
    return s;
}

static void create_texture_wgpu(X86 *c, recomp::d3d::D3d9TextureKind kind) {
    ComObj *dev = this_device9(c);
    recomp::d3d::D3d9TextureRequest request{};
    request.kind = kind;
    uint32_t out = 0;
    ComIface iface = IF_D3DTEXTURE9;
    ComKind com_kind = K_D3D9TEXTURE;
    switch (kind) {
    case recomp::d3d::D3d9TextureKind::Texture2D:
        out = arg(c, 7);
        break;
    case recomp::d3d::D3d9TextureKind::Cube:
        request.width = request.height = arg(c, 1);
        request.levels = arg(c, 2);
        request.usage = arg(c, 3);
        request.format = arg(c, 4);
        request.pool = arg(c, 5);
        out = arg(c, 6);
        request.shared_handle = arg(c, 7) != 0;
        iface = IF_D3DCUBETEXTURE9;
        com_kind = K_D3D9CUBETEXTURE;
        break;
    case recomp::d3d::D3d9TextureKind::Volume:
        request.width = arg(c, 1);
        request.height = arg(c, 2);
        request.depth = arg(c, 3);
        request.levels = arg(c, 4);
        request.usage = arg(c, 5);
        request.format = arg(c, 6);
        request.pool = arg(c, 7);
        out = arg(c, 8);
        request.shared_handle = arg(c, 9) != 0;
        iface = IF_D3DVOLUMETEXTURE9;
        com_kind = K_D3D9VOLUMETEXTURE;
        break;
    }
    request.depth = request.depth ? request.depth : 1;
    auto callbacks = guest_memory_callbacks();
    if (kind == recomp::d3d::D3d9TextureKind::Texture2D) {
        auto prepared = recomp::d3d::guest_texture_prepare_create(
            reinterpret_cast<uintptr_t>(&callbacks), out, arg(c, 1), arg(c, 2), arg(c, 3),
            arg(c, 4), arg(c, 5), arg(c, 6), arg(c, 8) != 0);
        if (prepared.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, prepared.status));
            return;
        }
        request = std::move(prepared.request);
    } else {
        if (!out || !gm_valid(out, 4)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        com_out_ptr(out, 0);
    }
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    auto resource = std::make_shared<D3d9HostResource>();
    recomp::d3d::D3d9TextureCreateResult result =
        resource->create_texture(*dev->d3d9_device, request);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    ComObj *tex = com_new(com_kind);
    if (!tex) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    tex->d3d9_resource = std::move(resource);
    tex->dev_d3d = dev->id;
    com_retain_internal(dev);
    tex->d3d9_owner_retained = true;
    d3d9_register_wgpu_resource(dev, tex);
    uint32_t view = com_view(tex, iface);
    if (!view) {
        com_release(tex);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    auto status =
        recomp::d3d::guest_publish_interface(reinterpret_cast<uintptr_t>(&callbacks), out, view);
    if (status.code != recomp::d3d::StatusCode::Ok) {
        com_release(tex);
        com_ret(c, bridge_result(c, status));
        return;
    }
    com_ret(c, D3D_OK9);
}

static void create_surface_wgpu(X86 *c, uint32_t out_index, uint32_t usage) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, out_index);
    auto callbacks = guest_memory_callbacks();
    bool offscreen = out_index == 5;
    auto prepared = recomp::d3d::guest_surface_prepare_create(
        reinterpret_cast<uintptr_t>(&callbacks), out, arg(c, 1), arg(c, 2), arg(c, 3), offscreen,
        arg(c, 4), offscreen ? 0 : arg(c, 5), !offscreen && arg(c, 6) != 0, usage,
        arg(c, offscreen ? 6 : 8) != 0);
    if (prepared.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, prepared.status));
        return;
    }
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    auto resource = std::make_shared<D3d9HostResource>();
    recomp::d3d::Status status = resource->create_surface(*dev->d3d9_device, prepared.request);
    if (status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, status));
        return;
    }
    ComObj *s = com_new(K_D3D9SURFACE);
    if (!s) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    s->d3d9_resource = std::move(resource);
    s->dev_d3d = dev->id;
    com_retain_internal(dev);
    s->d3d9_owner_retained = true;
    d3d9_register_wgpu_resource(dev, s);
    uint32_t view = com_view(s, IF_D3DSURFACE9);
    if (!view) {
        com_release(s);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    status =
        recomp::d3d::guest_publish_interface(reinterpret_cast<uintptr_t>(&callbacks), out, view);
    if (status.code != recomp::d3d::StatusCode::Ok) {
        com_release(s);
        com_ret(c, bridge_result(c, status));
        return;
    }
    com_ret(c, D3D_OK9);
}

static bool d3dx_srcinfo_ok(uint32_t addr) {
    return addr == 0 || gm_valid(addr, 28);
}

static bool d3dx_palette_ok(uint32_t addr) {
    return addr == 0 || gm_valid(addr, 1024);
}

static bool d3dx_read_file(const std::string &path, std::vector<uint8_t> &bytes) {
    if (path.empty())
        return false;
    int fd = os_fd_open(path.c_str(), OS_O_RDONLY);
    if (fd < 0)
        return false;
    OsStat st{};
    if (os_fd_stat(fd, &st) != 0 || !st.is_regular || !st.size || st.size > INT32_MAX) {
        os_fd_close(fd);
        return false;
    }
    bytes.resize((size_t)st.size);
    size_t got = 0;
    while (got < bytes.size()) {
        int64_t n = os_fd_read(fd, bytes.data() + got, bytes.size() - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    os_fd_close(fd);
    return got == bytes.size();
}

static bool d3dx_write_file(const std::string &path, const uint8_t *data, size_t size) {
    if (path.empty())
        return false;
    int fd = os_fd_open(path.c_str(), OS_O_WRONLY | OS_O_CREAT | OS_O_TRUNC);
    if (fd < 0)
        return false;
    size_t put = 0;
    while (put < size) {
        int64_t n = os_fd_write(fd, data + put, size - put);
        if (n <= 0)
            break;
        put += (size_t)n;
    }
    os_fd_close(fd);
    return put == size;
}

static void d3dx_write_info(uint32_t addr, const recomp::d3d::D3dxImageInfo &info) {
    if (!addr || !gm_valid(addr, 28))
        return;
    wr32(addr + 0, info.width);
    wr32(addr + 4, info.height);
    wr32(addr + 8, info.depth);
    wr32(addr + 12, info.mip_levels);
    wr32(addr + 16, info.format);
    wr32(addr + 20, info.resource_type);
    wr32(addr + 24, info.image_file_format);
}

static ComKind d3dx_com_kind(recomp::d3d::D3d9TextureKind kind) {
    switch (kind) {
    case recomp::d3d::D3d9TextureKind::Cube:
        return K_D3D9CUBETEXTURE;
    case recomp::d3d::D3d9TextureKind::Volume:
        return K_D3D9VOLUMETEXTURE;
    default:
        return K_D3D9TEXTURE;
    }
}

static ComIface d3dx_iface(recomp::d3d::D3d9TextureKind kind) {
    switch (kind) {
    case recomp::d3d::D3d9TextureKind::Cube:
        return IF_D3DCUBETEXTURE9;
    case recomp::d3d::D3d9TextureKind::Volume:
        return IF_D3DVOLUMETEXTURE9;
    default:
        return IF_D3DTEXTURE9;
    }
}

static void d3dx_finish_create(X86 *c, ComObj *dev,
                               const std::shared_ptr<D3d9HostResource> &resource,
                               const recomp::d3d::D3dxCreateResult &result,
                               recomp::d3d::D3d9TextureKind kind, uint32_t out_addr,
                               uint32_t srcinfo_addr) {
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    d3dx_write_info(srcinfo_addr, result.info);
    ComObj *tex = com_new(d3dx_com_kind(kind));
    if (!tex) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    tex->d3d9_resource = resource;
    tex->dev_d3d = dev->id;
    com_retain_internal(dev);
    tex->d3d9_owner_retained = true;
    d3d9_register_wgpu_resource(dev, tex);
    uint32_t view = com_view(tex, d3dx_iface(kind));
    if (!view) {
        com_release(tex);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out_addr, view);
    com_ret(c, D3D_OK9);
}

// The D3DXCreate{Texture,CubeTexture,VolumeTexture}FromFileInMemoryEx family:
// same load as the file variant, only the source is a guest buffer. `from_memory`
// shifts the dimension arguments by one, because memory adds SrcDataSize.
static void d3dx_create_ex(X86 *c, recomp::d3d::D3d9TextureKind kind, bool from_memory) {
    ComObj *dev = this_device9(c);
    const uint32_t a = from_memory ? 3 : 2;
    recomp::d3d::D3dxCreateRequest request{};
    request.kind = kind;
    uint32_t out_addr = 0, srcinfo_addr = 0, palette_addr = 0;
    switch (kind) {
    case recomp::d3d::D3d9TextureKind::Texture2D:
        request.width = arg(c, a);
        request.height = arg(c, a + 1);
        request.levels = arg(c, a + 2);
        request.usage = arg(c, a + 3);
        request.format = arg(c, a + 4);
        request.pool = arg(c, a + 5);
        request.filter = arg(c, a + 6);
        request.mip_filter = arg(c, a + 7);
        request.color_key = arg(c, a + 8);
        srcinfo_addr = arg(c, a + 9);
        palette_addr = arg(c, a + 10);
        out_addr = arg(c, a + 11);
        request.depth = 1;
        break;
    case recomp::d3d::D3d9TextureKind::Cube:
        request.width = request.height = arg(c, a);
        request.levels = arg(c, a + 1);
        request.usage = arg(c, a + 2);
        request.format = arg(c, a + 3);
        request.pool = arg(c, a + 4);
        request.filter = arg(c, a + 5);
        request.mip_filter = arg(c, a + 6);
        request.color_key = arg(c, a + 7);
        srcinfo_addr = arg(c, a + 8);
        palette_addr = arg(c, a + 9);
        out_addr = arg(c, a + 10);
        request.depth = 1;
        break;
    case recomp::d3d::D3d9TextureKind::Volume:
        request.width = arg(c, a);
        request.height = arg(c, a + 1);
        request.depth = arg(c, a + 2);
        request.levels = arg(c, a + 3);
        request.usage = arg(c, a + 4);
        request.format = arg(c, a + 5);
        request.pool = arg(c, a + 6);
        request.filter = arg(c, a + 7);
        request.mip_filter = arg(c, a + 8);
        request.color_key = arg(c, a + 9);
        srcinfo_addr = arg(c, a + 10);
        palette_addr = arg(c, a + 11);
        out_addr = arg(c, a + 12);
        break;
    default:
        break;
    }
    if (!dev || !dev->d3d9_device || !out_addr || !gm_valid(out_addr, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!d3dx_srcinfo_ok(srcinfo_addr) || !d3dx_palette_ok(palette_addr)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (palette_addr) {
        imports_unsupported(c);
        return;
    }
    com_out_ptr(out_addr, 0);
    std::vector<uint8_t> bytes;
    if (from_memory) {
        uint32_t data_addr = arg(c, 1), size = arg(c, 2);
        if (!data_addr || !size || !gm_valid(data_addr, size)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        bytes.assign((const uint8_t *)gm_ptr(data_addr), (const uint8_t *)gm_ptr(data_addr) + size);
    } else {
        uint32_t file_addr = arg(c, 1);
        if (!file_addr || !gm_valid(file_addr, 1)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        std::string path = win32_host_path_op(gm_str(file_addr, 1024), WIN32_FILE_READ);
        if (!d3dx_read_file(path, bytes)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
    }
    auto resource = std::make_shared<D3d9HostResource>();
    recomp::d3d::D3dxCreateResult result = resource->create_d3dx_texture(
        *dev->d3d9_device, request, rust::Slice<const uint8_t>(bytes.data(), bytes.size()));
    d3dx_finish_create(c, dev, resource, result, kind, out_addr, srcinfo_addr);
}

static void d3dx_create_from_file_ex(X86 *c, recomp::d3d::D3d9TextureKind kind) {
    d3dx_create_ex(c, kind, false);
}

static void d3dx_create_from_memory_ex(X86 *c, recomp::d3d::D3d9TextureKind kind) {
    d3dx_create_ex(c, kind, true);
}

static void d3dx_create_from_memory(X86 *c, recomp::d3d::D3d9TextureKind kind) {
    ComObj *dev = this_device9(c);
    uint32_t data_addr = arg(c, 1), size = arg(c, 2), out_addr = arg(c, 3);
    if (!dev || !dev->d3d9_device || !out_addr || !gm_valid(out_addr, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_out_ptr(out_addr, 0);
    if (!data_addr || !size || !gm_valid(data_addr, size)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxCreateRequest request{};
    request.kind = kind;
    request.width = 0xFFFFFFFFu;
    request.height = 0xFFFFFFFFu;
    request.depth = 0xFFFFFFFFu;
    request.levels = 0xFFFFFFFFu;
    request.usage = 0;
    request.format = 0;
    request.pool = 1;
    request.filter = 0xFFFFFFFFu;
    request.mip_filter = 0xFFFFFFFFu;
    request.color_key = 0;
    auto resource = std::make_shared<D3d9HostResource>();
    recomp::d3d::D3dxCreateResult result = resource->create_d3dx_texture(
        *dev->d3d9_device, request,
        rust::Slice<const uint8_t>((const uint8_t *)gm_ptr(data_addr), size));
    d3dx_finish_create(c, dev, resource, result, kind, out_addr, 0);
}

void X_D3DXGetImageInfoFromFileInMemory(X86 *c) {
    uint32_t data_addr = arg(c, 0), size = arg(c, 1), info_addr = arg(c, 2);
    if (!data_addr || !size || !gm_valid(data_addr, size) || !d3dx_srcinfo_ok(info_addr)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxImageInfoResult result =
        d3dx_image_info(rust::Slice<const uint8_t>((const uint8_t *)gm_ptr(data_addr), size));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    d3dx_write_info(info_addr, result.info);
    com_ret(c, D3D_OK9);
}

void X_D3DXCreateTextureFromFileExA(X86 *c) {
    d3dx_create_from_file_ex(c, recomp::d3d::D3d9TextureKind::Texture2D);
}
void X_D3DXCreateCubeTextureFromFileExA(X86 *c) {
    d3dx_create_from_file_ex(c, recomp::d3d::D3d9TextureKind::Cube);
}
void X_D3DXCreateVolumeTextureFromFileExA(X86 *c) {
    d3dx_create_from_file_ex(c, recomp::d3d::D3d9TextureKind::Volume);
}
void X_D3DXCreateTextureFromFileInMemory(X86 *c) {
    d3dx_create_from_memory(c, recomp::d3d::D3d9TextureKind::Texture2D);
}
void X_D3DXCreateCubeTextureFromFileInMemory(X86 *c) {
    d3dx_create_from_memory(c, recomp::d3d::D3d9TextureKind::Cube);
}
void X_D3DXCreateVolumeTextureFromFileInMemory(X86 *c) {
    d3dx_create_from_memory(c, recomp::d3d::D3d9TextureKind::Volume);
}
void X_D3DXCreateTextureFromFileInMemoryEx(X86 *c) {
    d3dx_create_from_memory_ex(c, recomp::d3d::D3d9TextureKind::Texture2D);
}
void X_D3DXCreateCubeTextureFromFileInMemoryEx(X86 *c) {
    d3dx_create_from_memory_ex(c, recomp::d3d::D3d9TextureKind::Cube);
}
void X_D3DXCreateVolumeTextureFromFileInMemoryEx(X86 *c) {
    d3dx_create_from_memory_ex(c, recomp::d3d::D3d9TextureKind::Volume);
}

static uint8_t d3dx_fill_byte(float value) {
    if (!(value > 0.0f))
        return 0;
    if (value >= 1.0f)
        return 255;
    return (uint8_t)(value * 255.0f + 0.5f);
}

static uint32_t d3dx_fill_pixel(uint32_t format, const float c[4], uint8_t out[4]) {
    uint8_t r = d3dx_fill_byte(c[0]), g = d3dx_fill_byte(c[1]), b = d3dx_fill_byte(c[2]),
            a = d3dx_fill_byte(c[3]);
    auto put = [out](std::initializer_list<uint8_t> v) {
        std::copy(v.begin(), v.end(), out);
        return (uint32_t)v.size();
    };
    switch (format) {
    case 20:
        return put({b, g, r});
    case 21:
        return put({b, g, r, a});
    case 22:
        return put({b, g, r, 255});
    case 28:
        return put({a});
    case 32:
        return put({r, g, b, a});
    case 33:
        return put({r, g, b, 255});
    case 50:
        return put({r});
    case 51:
        return put({r, a});
    default:
        return 0;
    }
}

void X_D3DXFillVolumeTexture(X86 *c) {
    ComObj *tex = com_this(arg(c, 0), IF_D3DVOLUMETEXTURE9);
    uint32_t callback = arg(c, 1), user = arg(c, 2);
    if (!tex || !tex->d3d9_resource || !callback) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9TextureDescriptorResult td = tex->d3d9_resource->texture_descriptor();
    if (td.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, td.status));
        return;
    }
    const float zero[4] = {};
    uint8_t pixel[4];
    uint32_t bytes = d3dx_fill_pixel(td.descriptor.format, zero, pixel);
    if (!bytes) {
        LOGW("d3dx9: D3DXFillVolumeTexture: unsupported format %u", td.descriptor.format);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t scratch = heap_alloc(64, true, 16);
    if (!scratch) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    uint32_t out = scratch, coord = scratch + 16, texel = scratch + 28, lock = scratch + 40;
    uint32_t result = D3D_OK9;
    for (uint32_t level = 0; level < td.descriptor.levels; ++level) {
        recomp::d3d::D3d9LevelDescriptorResult ld =
            tex->d3d9_resource->texture_volume_descriptor(level);
        if (ld.status.code != recomp::d3d::StatusCode::Ok) {
            result = bridge_result(c, ld.status);
            break;
        }
        level_lock_wgpu(c, tex, 0, level, true, 0, 0, 0, lock, true);
        result = c->r[0];
        if (result != D3D_OK9)
            break;
        uint32_t pitch = rd32(lock), slice_pitch = rd32(lock + 4), bits = rd32(lock + 8);
        uint32_t w = ld.descriptor.width, h = ld.descriptor.height, d = ld.descriptor.depth;
        for (uint32_t z = 0; z < d; ++z) {
            for (uint32_t y = 0; y < h; ++y) {
                for (uint32_t x = 0; x < w; ++x) {
                    memset(gm_ptr(out), 0, 16);
                    d3dx_wf(coord, ((float)x + 0.5f) / (float)w);
                    d3dx_wf(coord + 4, ((float)y + 0.5f) / (float)h);
                    d3dx_wf(coord + 8, ((float)z + 0.5f) / (float)d);
                    d3dx_wf(texel, 1.0f / (float)w);
                    d3dx_wf(texel + 4, 1.0f / (float)h);
                    d3dx_wf(texel + 8, 1.0f / (float)d);
                    guest_call(c, callback, out, coord, texel, user);
                    float color[4] = {d3dx_rf(out), d3dx_rf(out + 4), d3dx_rf(out + 8),
                                      d3dx_rf(out + 12)};
                    d3dx_fill_pixel(td.descriptor.format, color, pixel);
                    memcpy(gm_ptr(bits + z * slice_pitch + y * pitch + x * bytes), pixel, bytes);
                }
            }
        }
        level_unlock_wgpu(c, tex, 0, level);
        if (c->r[0] != D3D_OK9) {
            result = c->r[0];
            break;
        }
    }
    heap_free(scratch);
    com_ret(c, result);
}

static bool d3dx_rect(uint32_t addr, recomp::d3d::D3d9Rect &rect, bool &present) {
    present = false;
    rect.left = rect.top = rect.right = rect.bottom = 0;
    if (!addr)
        return true;
    if (!gm_valid(addr, 16))
        return false;
    present = true;
    rect.left = (int32_t)rd32(addr + 0);
    rect.top = (int32_t)rd32(addr + 4);
    rect.right = (int32_t)rd32(addr + 8);
    rect.bottom = (int32_t)rd32(addr + 12);
    return true;
}

static ComObj *d3dx_device_of(ComObj *node) {
    if (!node)
        return nullptr;
    ComObj *dev = com_get(node->dev_d3d);
    if (!dev || !dev->d3d9_device)
        return nullptr;
    return dev;
}

void X_D3DXLoadSurfaceFromSurface(X86 *c) {
    ComObj *dst = com_this(arg(c, 0));
    ComObj *src = com_this(arg(c, 3));
    if (!dst || !src || dst->kind != K_D3D9SURFACE || src->kind != K_D3D9SURFACE) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!d3dx_palette_ok(arg(c, 1)) || !d3dx_palette_ok(arg(c, 4))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9Rect drect{}, srect{};
    bool dpresent = false, spresent = false;
    if (!d3dx_rect(arg(c, 2), drect, dpresent) || !d3dx_rect(arg(c, 5), srect, spresent)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t df = 0, dl = 0, sf = 0, sl = 0;
    bool dv = false, sv = false;
    ComObj *downer = level_owner(dst, &df, &dl, &dv);
    ComObj *sowner = level_owner(src, &sf, &sl, &sv);
    ComObj *dev = d3dx_device_of(downer);
    if (!downer || !sowner || !downer->d3d9_resource || !sowner->d3d9_resource || !dev) {
        imports_unsupported(c);
        return;
    }
    if (downer->dev_d3d != sowner->dev_d3d || dv || sv) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t filter = arg(c, 6), color_key = arg(c, 7);
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    if (!dpresent && !spresent && !color_key &&
        dev->d3d9_device->d3dx_surface_share(*downer->d3d9_resource, df, dl, *sowner->d3d9_resource,
                                             sf, sl)) {
        com_ret(c, 0);
        return;
    }
#endif
    recomp::d3d::D3dxSurfaceReadResult read = dev->d3d9_device->d3dx_surface_read(
        *sowner->d3d9_resource, sf, sl, srect, spresent, color_key);
    if (read.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, read.status));
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->d3dx_surface_store(
        *downer->d3d9_resource, df, dl, drect, dpresent, *read.snapshot, filter);
    com_ret(c, bridge_result(c, status));
}

static bool d3dx_encode_surface(X86 *c, recomp::d3d::D3dxBytesResult &result) {
    uint32_t format = arg(c, 1);
    ComObj *src = com_this(arg(c, 2));
    if (!src || src->kind != K_D3D9SURFACE) {
        com_ret(c, D3DERR_INVALIDCALL);
        return false;
    }
    if (!d3dx_palette_ok(arg(c, 3))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return false;
    }
    recomp::d3d::D3d9Rect rect{};
    bool present = false;
    if (!d3dx_rect(arg(c, 4), rect, present)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return false;
    }
    uint32_t face = 0, level = 0;
    bool volume = false;
    ComObj *owner = level_owner(src, &face, &level, &volume);
    ComObj *dev = d3dx_device_of(owner);
    if (!owner || !owner->d3d9_resource || !dev || volume) {
        com_ret(c, D3DERR_INVALIDCALL);
        return false;
    }
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    if (dev->d3d9_device->gl_renderer_enabled()) {
        const bool backbuffer = src->d3d9_implicit && !src->d3d9_target_depth;
        d3d9_gl::D3d9ColorView view;
        std::string error;
        if (backbuffer || (d3d9_gl_color_view(src, view, error) && (view.usage & 1u))) {
            recomp::d3d::D3dxSurfaceData pixels;
            result.status =
                dev->d3d9_device->read_color_target(backbuffer ? nullptr : &view, pixels);
            if (result.status.code == recomp::d3d::StatusCode::Ok)
                result = recomp::d3d::d3d9_d3dx_save_pixels(pixels, rect, present, format);
            if (result.status.code != recomp::d3d::StatusCode::Ok)
                com_ret(c, bridge_result(c, result.status));
            return result.status.code == recomp::d3d::StatusCode::Ok;
        }
    }
#endif
    result = dev->d3d9_device->d3dx_save_surface(*owner->d3d9_resource, face, level, rect, present,
                                                 format);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return false;
    }
    return true;
}

void X_D3DXSaveSurfaceToFileA(X86 *c) {
    uint32_t file_addr = arg(c, 0);
    if (!file_addr || !gm_valid(file_addr, 1)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxBytesResult result;
    if (!d3dx_encode_surface(c, result))
        return;
    std::string path = win32_host_path_op(gm_str(file_addr, 1024), WIN32_FILE_WRITE);
    if (!d3dx_write_file(path, result.bytes.data(), result.bytes.size())) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, D3D_OK9);
}

void X_D3DXSaveSurfaceToFileInMemory(X86 *c) {
    uint32_t out = arg(c, 0);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out, 0);
    recomp::d3d::D3dxBytesResult result;
    if (!d3dx_encode_surface(c, result))
        return;
    uint32_t view = d3dx_make_buffer(result.bytes.data(), (uint32_t)result.bytes.size());
    if (!view) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    wr32(out, view);
    com_ret(c, D3D_OK9);
}

void X_D3DXSaveTextureToFileA(X86 *c) {
    uint32_t file_addr = arg(c, 0), format = arg(c, 1);
    ComObj *src = com_this(arg(c, 2));
    if (!src || (src->kind != K_D3D9TEXTURE && src->kind != K_D3D9CUBETEXTURE &&
                 src->kind != K_D3D9VOLUMETEXTURE)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!d3dx_palette_ok(arg(c, 3))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t face = 0, level = 0;
    bool volume = false;
    ComObj *owner = level_owner(src, &face, &level, &volume);
    ComObj *dev = d3dx_device_of(owner);
    if (!owner || !owner->d3d9_resource || !dev || !file_addr || !gm_valid(file_addr, 1)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxBytesResult result =
        dev->d3d9_device->d3dx_save_texture(*owner->d3d9_resource, format);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    std::string path = win32_host_path_op(gm_str(file_addr, 1024), WIN32_FILE_WRITE);
    if (!d3dx_write_file(path, result.bytes.data(), result.bytes.size())) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, D3D_OK9);
}

static float d3dx_rf(uint32_t addr) {
    uint32_t bits = rd32(addr);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}
static void d3dx_wf(uint32_t addr, float value) {
    uint32_t bits;
    memcpy(&bits, &value, 4);
    wr32(addr, bits);
}

static void d3d9_stage_shader(uint32_t addr, std::vector<uint32_t> &out);

static bool d3dx_stage_shader(uint32_t addr, std::vector<uint32_t> &out) {
    d3d9_stage_shader(addr, out);
    return !out.empty();
}

static ComObj *d3dx_ctab_this(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || o->kind != K_D3DXCONSTANTTABLE || !o->d3dx_ctab)
        return nullptr;
    return o;
}

static int d3dx_ctab_node_of(ComObj *o, uint32_t handle) {
    if (!o->d3dx_ctab_handles || handle < o->d3dx_ctab_handles)
        return -1;
    uint32_t offset = handle - o->d3dx_ctab_handles;
    if (offset % 4 || offset / 4 >= o->d3dx_ctab_nodes)
        return -1;
    return (int)(offset / 4);
}

static int d3dx_ctab_resolve(ComObj *o, uint32_t handle) {
    if (!handle)
        return -1;
    int node = d3dx_ctab_node_of(o, handle);
    if (node >= 0)
        return node;
    if (!gm_valid(handle, 1))
        return -1;
    std::string name = gm_str(handle, 16384);
    if (name.empty() || !gm_valid(handle, name.size() + 1) || rd8(handle + name.size()) != 0)
        return -1;
    return recomp::d3d::d3dx_constant_table_find(
        *o->d3dx_ctab->value, 0xffffffffu,
        rust::Slice<const uint8_t>((const uint8_t *)name.data(), name.size()));
}

static uint32_t d3dx_ctab_handle(ComObj *o, int node) {
    if (node < 0 || (uint32_t)node >= o->d3dx_ctab_nodes || !o->d3dx_ctab_handles)
        return 0;
    return o->d3dx_ctab_handles + (uint32_t)node * 4;
}

static bool d3dx_ctab_desc(ComObj *o, int node, recomp::d3d::D3dxConstantDesc &desc) {
    if (node < 0)
        return false;
    recomp::d3d::D3dxConstantDescResult result =
        recomp::d3d::d3dx_constant_table_desc(*o->d3dx_ctab->value, (uint32_t)node);
    if (result.status.code != recomp::d3d::StatusCode::Ok)
        return false;
    desc = result.desc;
    return true;
}

static void d3dx_ctab_apply_to(X86 *c, uint32_t device_addr, uint32_t handle, uint32_t setter,
                               const uint8_t *data, size_t size) {
    ComObj *o = d3dx_ctab_this(c);
    int node = o ? d3dx_ctab_resolve(o, handle) : -1;
    if (node < 0) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = com_this(device_addr);
    if (!dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = recomp::d3d::d3dx_constant_table_apply(
        *dev->d3d9_device->value, *o->d3dx_ctab->value, (uint32_t)node, setter,
        rust::Slice<const uint8_t>(data, size));
    if (status.code == recomp::d3d::StatusCode::Ok)
        dev->d3d9_device->sync_native_state_from_bridge();
    com_ret(c, status.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, status));
}

static bool d3dx_ctab_input_size(X86 *c, uint32_t handle, uint32_t setter, uint64_t requested,
                                 size_t &size) {
    ComObj *o = d3dx_ctab_this(c);
    int node = o ? d3dx_ctab_resolve(o, handle) : -1;
    if (node < 0) {
        com_ret(c, D3DERR_INVALIDCALL);
        return false;
    }
    size = (size_t)recomp::d3d::d3dx_constant_table_input_size(*o->d3dx_ctab->value, (uint32_t)node,
                                                               setter, requested);
    return true;
}

static void d3dx_ctab_apply_guest(X86 *c, uint32_t device_addr, uint32_t handle, uint32_t setter,
                                  uint32_t data_addr, uint32_t count, uint32_t element) {
    size_t size = 0;
    if (!d3dx_ctab_input_size(c, handle, setter, (uint64_t)count * element, size))
        return;
    if (!data_addr || !gm_fits(data_addr, size)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    const uint8_t *data = (const uint8_t *)gm_ptr(data_addr);
    d3dx_ctab_apply_to(c, device_addr, handle, setter, data, (size_t)size);
}

static void d3dx_ctab_pointer_array(X86 *c, uint32_t setter, uint32_t element) {
    uint32_t device_addr = arg(c, 1), handle = arg(c, 2), values_addr = arg(c, 3),
             count = arg(c, 4);
    size_t size = 0;
    if (!d3dx_ctab_input_size(c, handle, setter, (uint64_t)count * element, size))
        return;
    count = (uint32_t)(size / element);
    std::vector<uint8_t> gathered;
    if (!values_addr || !gm_fits_n(values_addr, count, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (count) {
        gathered.reserve((size_t)count * element);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t pointer = rd32(values_addr + i * 4);
            if (!pointer || !gm_valid(pointer, element)) {
                com_ret(c, D3DERR_INVALIDCALL);
                return;
            }
            const uint8_t *bytes = (const uint8_t *)gm_ptr(pointer);
            gathered.insert(gathered.end(), bytes, bytes + element);
        }
    }
    d3dx_ctab_apply_to(c, device_addr, handle, setter, gathered.data(), gathered.size());
}

void D3DXBuffer_GetBufferPointer(X86 *c) {
    ComObj *o = com_this(arg(c, 0));
    set_eax(c, o && o->kind == K_D3DXCONSTANTTABLE ? o->d3dx_ctab_buffer : 0);
}

void D3DXBuffer_GetBufferSize(X86 *c) {
    ComObj *o = com_this(arg(c, 0));
    set_eax(c, o && o->kind == K_D3DXCONSTANTTABLE ? o->d3dx_ctab_size : 0);
}

void D3DXConstantTable_GetDesc(X86 *c) {
    ComObj *o = d3dx_ctab_this(c);
    uint32_t desc = arg(c, 1);
    if (!o || !desc || !gm_valid(desc, 12)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxConstantTableDesc info =
        recomp::d3d::d3dx_constant_table_info(*o->d3dx_ctab->value);
    wr32(desc + 0, o->d3dx_ctab_buffer + info.creator_offset);
    wr32(desc + 4, info.version);
    wr32(desc + 8, info.constants);
    com_ret(c, D3D_OK9);
}

void D3DXConstantTable_GetConstantDesc(X86 *c) {
    ComObj *o = d3dx_ctab_this(c);
    uint32_t handle = arg(c, 1), desc_addr = arg(c, 2), count_addr = arg(c, 3);
    int node = o ? d3dx_ctab_resolve(o, handle) : -1;
    recomp::d3d::D3dxConstantDesc desc;
    if (node < 0 || !d3dx_ctab_desc(o, node, desc)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if ((count_addr && !gm_valid(count_addr, 4)) || (desc_addr && !gm_valid(desc_addr, 48))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (desc_addr) {
        wr32(desc_addr + 0, o->d3dx_ctab_buffer + desc.name_offset);
        wr32(desc_addr + 4, desc.register_set);
        wr32(desc_addr + 8, desc.register_index);
        wr32(desc_addr + 12, desc.register_count);
        wr32(desc_addr + 16, desc.class_);
        wr32(desc_addr + 20, desc.type_);
        wr32(desc_addr + 24, desc.rows);
        wr32(desc_addr + 28, desc.columns);
        wr32(desc_addr + 32, desc.elements);
        wr32(desc_addr + 36, desc.struct_members);
        wr32(desc_addr + 40, desc.bytes);
        wr32(desc_addr + 44,
             desc.default_offset == 0xffffffffu ? 0 : o->d3dx_ctab_buffer + desc.default_offset);
    }
    if (count_addr)
        wr32(count_addr, 1);
    com_ret(c, D3D_OK9);
}

void D3DXConstantTable_GetSamplerIndex(X86 *c) {
    ComObj *o = d3dx_ctab_this(c);
    int node = o ? d3dx_ctab_resolve(o, arg(c, 1)) : -1;
    set_eax(c, node < 0 ? 0xffffffffu
                        : recomp::d3d::d3dx_constant_table_sampler(*o->d3dx_ctab->value,
                                                                   (uint32_t)node));
}

void D3DXConstantTable_GetConstant(X86 *c) {
    ComObj *o = d3dx_ctab_this(c);
    uint32_t handle = arg(c, 1);
    int parent = o && handle ? d3dx_ctab_resolve(o, handle) : -1;
    if (!o || (handle && parent < 0)) {
        set_eax(c, 0);
        return;
    }
    int node = recomp::d3d::d3dx_constant_table_constant(
        *o->d3dx_ctab->value, handle ? (uint32_t)parent : 0xffffffffu, arg(c, 2));
    set_eax(c, d3dx_ctab_handle(o, node));
}

void D3DXConstantTable_GetConstantByName(X86 *c) {
    ComObj *o = d3dx_ctab_this(c);
    uint32_t handle = arg(c, 1), name_addr = arg(c, 2);
    if (!o || !name_addr || !gm_valid(name_addr, 1)) {
        set_eax(c, 0);
        return;
    }
    int parent = handle ? d3dx_ctab_resolve(o, handle) : -1;
    if (handle && parent < 0) {
        set_eax(c, 0);
        return;
    }
    uint32_t parent_arg = handle ? (uint32_t)parent : 0xffffffffu;
    std::string name = gm_str(name_addr, 16384);
    if (!gm_valid(name_addr, name.size() + 1) || rd8(name_addr + name.size()) != 0) {
        set_eax(c, 0);
        return;
    }
    int node = recomp::d3d::d3dx_constant_table_find(
        *o->d3dx_ctab->value, parent_arg,
        rust::Slice<const uint8_t>((const uint8_t *)name.data(), name.size()));
    set_eax(c, d3dx_ctab_handle(o, node));
}

void D3DXConstantTable_GetConstantElement(X86 *c) {
    ComObj *o = d3dx_ctab_this(c);
    int node = o ? d3dx_ctab_resolve(o, arg(c, 1)) : -1;
    int element = node < 0 ? -1
                           : recomp::d3d::d3dx_constant_table_element(*o->d3dx_ctab->value,
                                                                      (uint32_t)node, arg(c, 2));
    set_eax(c, o ? d3dx_ctab_handle(o, element) : 0);
}

void D3DXConstantTable_SetDefaults(X86 *c) {
    ComObj *o = d3dx_ctab_this(c);
    ComObj *dev = com_this(arg(c, 1));
    if (!o || !dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status =
        recomp::d3d::d3dx_constant_table_defaults(*dev->d3d9_device->value, *o->d3dx_ctab->value);
    if (status.code == recomp::d3d::StatusCode::Ok)
        dev->d3d9_device->sync_native_state_from_bridge();
    com_ret(c, status.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, status));
}

void D3DXConstantTable_SetValue(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetValue, arg(c, 3), arg(c, 4), 1);
}

void D3DXConstantTable_SetBool(X86 *c) {
    uint32_t value = arg(c, 3);
    d3dx_ctab_apply_to(c, arg(c, 1), arg(c, 2), kD3dxSetBool, (const uint8_t *)&value, 4);
}

void D3DXConstantTable_SetBoolArray(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetBoolArray, arg(c, 3), arg(c, 4), 4);
}

void D3DXConstantTable_SetInt(X86 *c) {
    uint32_t value = arg(c, 3);
    d3dx_ctab_apply_to(c, arg(c, 1), arg(c, 2), kD3dxSetInt, (const uint8_t *)&value, 4);
}

void D3DXConstantTable_SetIntArray(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetIntArray, arg(c, 3), arg(c, 4), 4);
}

void D3DXConstantTable_SetFloat(X86 *c) {
    uint32_t value = arg(c, 3);
    d3dx_ctab_apply_to(c, arg(c, 1), arg(c, 2), kD3dxSetFloat, (const uint8_t *)&value, 4);
}

void D3DXConstantTable_SetFloatArray(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetFloatArray, arg(c, 3), arg(c, 4), 4);
}

void D3DXConstantTable_SetVector(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetVector, arg(c, 3), 1, 16);
}

void D3DXConstantTable_SetVectorArray(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetVectorArray, arg(c, 3), arg(c, 4), 16);
}

void D3DXConstantTable_SetMatrix(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetMatrix, arg(c, 3), 1, 64);
}

void D3DXConstantTable_SetMatrixArray(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetMatrixArray, arg(c, 3), arg(c, 4), 64);
}

void D3DXConstantTable_SetMatrixPointerArray(X86 *c) {
    d3dx_ctab_pointer_array(c, kD3dxSetMatrixPointerArray, 64);
}

void D3DXConstantTable_SetMatrixTranspose(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetMatrixTranspose, arg(c, 3), 1, 64);
}

void D3DXConstantTable_SetMatrixTransposeArray(X86 *c) {
    d3dx_ctab_apply_guest(c, arg(c, 1), arg(c, 2), kD3dxSetMatrixTransposeArray, arg(c, 3),
                          arg(c, 4), 64);
}

void D3DXConstantTable_SetMatrixTransposePointerArray(X86 *c) {
    d3dx_ctab_pointer_array(c, kD3dxSetMatrixTransposePointerArray, 64);
}

void d3dx_ctab_destroy(ComObj *o) {
    if (o->d3dx_ctab_buffer) {
        heap_free(o->d3dx_ctab_buffer);
        o->d3dx_ctab_buffer = 0;
    }
    if (o->d3dx_ctab_handles) {
        heap_free(o->d3dx_ctab_handles);
        o->d3dx_ctab_handles = 0;
    }
    o->d3dx_ctab.reset();
}

void X_D3DXGetShaderVersion(X86 *c) {
    uint32_t addr = arg(c, 0);
    uint32_t version = addr && gm_valid(addr, 4) ? rd32(addr) : 0;
    set_eax(c, recomp::d3d::d3dx_shader_version(rust::Slice<const uint32_t>(&version, 1)));
}

void X_D3DXGetShaderInputSemantics(X86 *c) {
    uint32_t code_addr = arg(c, 0), semantics_addr = arg(c, 1), count_addr = arg(c, 2);
    if (!code_addr || !gm_valid(code_addr, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    std::vector<uint32_t> code;
    if (!d3dx_stage_shader(code_addr, code)) {
        com_ret(c, MAKE_D3DHRESULT(2905));
        return;
    }
    recomp::d3d::D3dxSemanticsResult result = recomp::d3d::d3dx_shader_input_semantics(
        rust::Slice<const uint32_t>(code.data(), code.size()));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    uint32_t count = (uint32_t)result.semantics.size();
    if ((count_addr && !gm_valid(count_addr, 4)) ||
        (semantics_addr && !gm_fits_n(semantics_addr, count, 8))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (count_addr)
        wr32(count_addr, count);
    if (semantics_addr && count) {
        for (uint32_t i = 0; i < count; ++i) {
            wr32(semantics_addr + i * 8, result.semantics[i].usage);
            wr32(semantics_addr + i * 8 + 4, result.semantics[i].usage_index);
        }
    }
    com_ret(c, D3D_OK9);
}

uint32_t d3dx_create_constant_table(X86 *c, const uint32_t *code, size_t count, uint32_t &view) {
    view = 0;
    auto host = std::make_shared<D3dxConstantTableHost>();
    recomp::d3d::D3dxConstantTableResult result = recomp::d3d::d3dx_constant_table_create(
        *host->value, rust::Slice<const uint32_t>(code, count));
    if (result.invalid_bytecode)
        return D3D_OK9;
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        // Explicit GetShaderConstantTable retains its existing fatal-unsupported
        // policy. A compile request reports a failed reflection result instead.
        return c ? bridge_result(c, result.status)
                 : recomp::d3d::guest_status_hresult(result.status);
    }
    uint32_t buffer = 0;
    if (!result.buffer.empty()) {
        buffer = heap_alloc((uint32_t)result.buffer.size(), true, 16);
        if (!buffer) {
            return E_OUTOFMEMORY;
        }
        memcpy(gm_ptr(buffer), result.buffer.data(), result.buffer.size());
    }
    uint32_t handles = 0;
    if (result.node_count) {
        handles = heap_alloc(result.node_count * 4, true, 16);
        if (!handles) {
            heap_free(buffer);
            return E_OUTOFMEMORY;
        }
    }
    ComObj *o = com_new(K_D3DXCONSTANTTABLE);
    if (!o) {
        heap_free(buffer);
        heap_free(handles);
        return E_OUTOFMEMORY;
    }
    o->d3dx_ctab = host;
    o->d3dx_ctab_buffer = buffer;
    o->d3dx_ctab_size = (uint32_t)result.buffer.size();
    o->d3dx_ctab_handles = handles;
    o->d3dx_ctab_nodes = result.node_count;
    view = com_view(o, IF_D3DXCONSTANTTABLE);
    if (!view) {
        com_release(o);
        return E_OUTOFMEMORY;
    }
    return D3D_OK9;
}

void X_D3DXGetShaderConstantTable(X86 *c) {
    uint32_t code_addr = arg(c, 0), out_addr = arg(c, 1);
    if (!out_addr || !gm_valid(out_addr, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out_addr, 0);
    if (!code_addr || !gm_valid(code_addr, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    std::vector<uint32_t> code;
    if (!d3dx_stage_shader(code_addr, code)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t view = 0;
    uint32_t hr = d3dx_create_constant_table(c, code.data(), code.size(), view);
    if (hr == D3D_OK9 && view)
        com_out_ptr(out_addr, view);
    com_ret(c, hr);
}

static std::map<std::string, uint32_t> &d3dx_profile_strings() {
    static std::map<std::string, uint32_t> cache;
    return cache;
}

void d3dx_shader_helpers_reset() {
    d3dx_profile_strings().clear();
}

static ComObj *efx_this(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || o->kind != K_D3DXEFFECT || !o->d3dx_effect)
        return nullptr;
    return o;
}

static D3dxEffectHost *efx_host(ComObj *o) {
    return o && o->d3dx_effect ? o->d3dx_effect.get() : nullptr;
}

bool d3d9_effect_knows_handle(uint32_t effect, uint32_t handle) {
    ComObj *o = com_this(effect);
    if (!o || o->kind != K_D3DXEFFECT || !o->d3dx_effect)
        return false;
    return o->d3dx_effect->handle_reverse.count(handle) != 0;
}

void d3d9_note_guest_frame() {
    sched_metrics_present(g_draws);
}

static ComObj *efx_device(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx)
        return nullptr;
    ComObj *dev = com_get(fx->d3dx_effect->device_id);
    if (!dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device)
        return nullptr;
    return dev;
}

static void efx_status(X86 *c, recomp::d3d::Status result) {
    com_ret(c, result.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, result));
}

static uint32_t efx_guest_string(D3dxEffectHost *host, const std::vector<uint8_t> &bytes) {
    std::string key((const char *)bytes.data(), bytes.size());
    auto it = host->strings.find(key);
    if (it != host->strings.end())
        return it->second;
    uint32_t addr = heap_alloc((uint32_t)bytes.size() + 1, true, 16);
    if (!addr)
        return 0;
    if (!bytes.empty())
        memcpy(gm_ptr(addr), bytes.data(), bytes.size());
    ((uint8_t *)gm_ptr(addr))[bytes.size()] = 0;
    host->strings.emplace(std::move(key), addr);
    return addr;
}

static bool efx_texture_kind(ComKind kind) {
    return kind == K_D3D9TEXTURE || kind == K_D3D9CUBETEXTURE || kind == K_D3D9VOLUMETEXTURE;
}

static const uint32_t EFX_KNOWN_CREATION_FLAGS = 0x1fbffu;

static uint32_t efx_wrap_handle(ComObj *fx, uint32_t token) {
    if (!token)
        return 0;
    D3dxEffectHost *host = efx_host(fx);
    auto it = host->handle_tokens.find(token);
    if (it != host->handle_tokens.end())
        return it->second;
    uint32_t addr = heap_alloc(4, false, 16);
    if (!addr)
        return 0;
    wr32(addr, token);
    host->handle_tokens.emplace(token, addr);
    host->handle_reverse.emplace(addr, token);
    return addr;
}

static uint32_t efx_resolve_handle(ComObj *fx, uint32_t guest_handle, uint32_t kind) {
    if (!guest_handle)
        return 0;
    D3dxEffectHost *host = efx_host(fx);
    auto &recent = host->recent_handles[(guest_handle >> 4 ^ guest_handle >> 9) & 63];
    if (recent.first == guest_handle)
        return recent.second;
    auto it = host->handle_reverse.find(guest_handle);
    if (it != host->handle_reverse.end()) {
        recent = {guest_handle, it->second};
        return it->second;
    }
    std::string text = gm_str(guest_handle, 16384);
    if (text.empty())
        return 0;
    rust::Slice<const uint8_t> name((const uint8_t *)text.data(), text.size());
    if (kind <= 2) {
        uint32_t token = recomp::d3d::d3dx_effect_find(*host->value, 0, name, kind);
        if (token)
            return token;
    }
    for (uint32_t candidate : {0u, 1u, 2u}) {
        uint32_t token = recomp::d3d::d3dx_effect_find(*host->value, 0, name, candidate);
        if (token)
            return token;
    }
    return 0;
}

static void efx_free_handles(D3dxEffectHost *host) {
    for (auto &entry : host->handle_tokens)
        heap_free(entry.second);
    host->handle_tokens.clear();
    host->handle_reverse.clear();
    host->recent_handles.fill({});
}

static void efx_reconcile_refs(std::set<uint32_t> &current, const std::set<uint32_t> &desired) {
    for (uint32_t id : current)
        if (!desired.count(id))
            if (ComObj *o = com_get(id))
                com_release(o);
    for (uint32_t id : desired)
        if (!current.count(id))
            if (ComObj *o = com_get(id))
                com_addref(o);
    current = desired;
}

static bool efx_texture_ref_allowed(uint32_t id, uint32_t device_id, bool check_device) {
    if (!id)
        return false;
    ComObj *o = com_get(id);
    return o && efx_texture_kind(o->kind) && (!check_device || o->dev_d3d == device_id);
}

static void efx_reconcile_texture_ref(std::set<uint32_t> &refs, uint32_t id, uint32_t count) {
    if (!id)
        return;
    if (count) {
        if (refs.insert(id).second)
            if (ComObj *o = com_get(id))
                com_addref(o);
    } else if (refs.erase(id)) {
        if (ComObj *o = com_get(id))
            com_release(o);
    }
}

static void efx_update_texture_refs(ComObj *fx, bool shared, uint32_t old_id, uint32_t new_id) {
    D3dxEffectHost *host = efx_host(fx);
    if (!host || old_id == new_id)
        return;
    if (shared && host->pool_obj) {
        if (ComObj *pool = com_get(host->pool_obj); pool && pool->d3dx_effect_pool) {
            auto counts = recomp::d3d::d3dx_effect_pool_texture_ref_counts(
                *pool->d3dx_effect_pool->value, old_id, new_id);
            if (!efx_texture_ref_allowed(new_id, 0, false))
                counts.second = 0;
            efx_reconcile_texture_ref(pool->d3dx_effect_pool->texture_refs, old_id, counts.first);
            efx_reconcile_texture_ref(pool->d3dx_effect_pool->texture_refs, new_id, counts.second);
            return;
        }
    }
    auto counts = recomp::d3d::d3dx_effect_texture_ref_counts(*host->value, old_id, new_id);
    if (!efx_texture_ref_allowed(new_id, host->device_id, true))
        counts.second = 0;
    // The usual change swaps one texture for another. Reuse the set node.
    auto &refs = host->texture_refs;
    if (old_id && new_id && !counts.first && counts.second && !refs.count(new_id)) {
        if (auto node = refs.extract(old_id)) {
            node.value() = new_id;
            refs.insert(std::move(node));
            if (ComObj *o = com_get(new_id))
                com_addref(o);
            if (ComObj *o = com_get(old_id))
                com_release(o);
            return;
        }
    }
    efx_reconcile_texture_ref(refs, old_id, counts.first);
    efx_reconcile_texture_ref(refs, new_id, counts.second);
}

static void efx_refresh_textures(ComObj *fx) {
    D3dxEffectHost *host = efx_host(fx);
    if (!host)
        return;
    std::set<uint32_t> desired;
    for (uint32_t id : recomp::d3d::d3dx_effect_texture_refs(*host->value)) {
        if (!id)
            continue;
        ComObj *o = com_get(id);
        if (o && efx_texture_kind(o->kind) && o->dev_d3d == host->device_id)
            desired.insert(id);
    }
    efx_reconcile_refs(host->texture_refs, desired);
}

static void efx_refresh_pool_textures(ComObj *pool) {
    if (!pool || !pool->d3dx_effect_pool)
        return;
    std::set<uint32_t> desired;
    for (uint32_t id : recomp::d3d::d3dx_effect_pool_texture_refs(*pool->d3dx_effect_pool->value)) {
        if (!id)
            continue;
        ComObj *o = com_get(id);
        if (o && efx_texture_kind(o->kind))
            desired.insert(id);
    }
    efx_reconcile_refs(pool->d3dx_effect_pool->texture_refs, desired);
}

static void efx_refresh_saved(ComObj *dev, ComObj *fx) {
    EFFECT_METRIC_SCOPE(SavedBindings);
    D3dxEffectHost *host = efx_host(fx);
    if (!host || !dev || !dev->d3d9_device)
        return;
    recomp::d3d::D3d9BindingsResult result = recomp::d3d::d3dx_effect_saved_bindings(*host->value);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_reconcile_refs(host->saved_refs, {});
        return;
    }
    efx_reconcile_refs(host->saved_refs, d3d9_binding_set(dev, result.live));
}

static void efx_drop_saved(ComObj *fx) {
    D3dxEffectHost *host = efx_host(fx);
    if (host)
        efx_reconcile_refs(host->saved_refs, {});
}

static recomp::d3d::Status efx_publish_shaders(ComObj *dev, ComObj *fx) {
    D3dxEffectHost *host = efx_host(fx);
    recomp::d3d::D3dxEffectShadersResult result =
        recomp::d3d::d3dx_effect_prepare_shaders(*host->value, *dev->d3d9_device->value);
    if (result.status.code != recomp::d3d::StatusCode::Ok)
        return result.status;
    std::set<uint32_t> added;
    auto publish = [&](uint32_t handle, bool pixel) -> bool {
        if (!handle || dev->d3d9_device->shader_views.count(handle))
            return true;
        ComObj *o = com_new(pixel ? K_D3D9PS : K_D3D9VS);
        if (!o)
            return false;
        o->dev_d3d = dev->id;
        o->d3d9_state_handle = handle;
        com_internalize(o);
        dev->d3d9_device->shader_views[handle] = o->id;
        host->published_shaders.insert(o->id);
        added.insert(o->id);
        return true;
    };
    bool published = true;
    for (uint32_t handle : result.vertex)
        if (!publish(handle, false)) {
            published = false;
            break;
        }
    if (published)
        for (uint32_t handle : result.pixel)
            if (!publish(handle, true)) {
                published = false;
                break;
            }
    if (!published) {
        for (uint32_t handle : result.vertex)
            if (!dev->d3d9_device->shader_views.count(handle))
                dev->d3d9_device->destroy_shader(false, handle);
        for (uint32_t handle : result.pixel)
            if (!dev->d3d9_device->shader_views.count(handle))
                dev->d3d9_device->destroy_shader(true, handle);
        for (uint32_t id : added)
            if (ComObj *o = com_get(id)) {
                if (o->d3d9_state_handle)
                    dev->d3d9_device->shader_views.erase(o->d3d9_state_handle);
                host->published_shaders.erase(id);
                com_release_internal(o);
            }
        return recomp::d3d::Status{recomp::d3d::StatusCode::OutOfMemory,
                                   rust::String("ID3DXEffect: shader view allocation failed")};
    }
    return recomp::d3d::Status{recomp::d3d::StatusCode::Ok, rust::String()};
}

static const uint32_t EFX_MANAGER_ADDREF = 1 * 4;
static const uint32_t EFX_MANAGER_RELEASE = 2 * 4;
static const uint32_t EFX_MANAGER_SET_TRANSFORM = 3 * 4;
static const uint32_t EFX_MANAGER_SET_RENDER_STATE = 7 * 4;
static const uint32_t EFX_MANAGER_SET_TEXTURE = 8 * 4;
static const uint32_t EFX_MANAGER_SET_TEXTURE_STAGE_STATE = 9 * 4;
static const uint32_t EFX_MANAGER_SET_SAMPLER_STATE = 10 * 4;
static const uint32_t EFX_MANAGER_SET_FVF = 12 * 4;
static const uint32_t EFX_MANAGER_SET_VERTEX_SHADER = 13 * 4;
static const uint32_t EFX_MANAGER_SET_VERTEX_SHADER_CONSTANT_F = 14 * 4;
static const uint32_t EFX_MANAGER_SET_PIXEL_SHADER = 17 * 4;
static const uint32_t EFX_MANAGER_SET_PIXEL_SHADER_CONSTANT_F = 18 * 4;

static bool efx_manager_valid(uint32_t manager) {
    if (!manager || !gm_valid(manager, 4))
        return false;
    uint32_t vtbl = rd32(manager);
    return vtbl && gm_valid(vtbl, 21 * 4);
}

static uint32_t efx_manager_method(uint32_t manager, uint32_t offset, const char *name) {
    uint32_t vtbl = efx_manager_valid(manager) ? rd32(manager) : 0;
    if (!vtbl || !gm_valid(vtbl + offset, 4)) {
        LOGW("d3d9: ID3DXEffectStateManager::%s vtable slot is not readable", name);
        return 0;
    }
    uint32_t fn = rd32(vtbl + offset);
    if (!fn || !gm_valid(fn, 1)) {
        LOGW("d3d9: ID3DXEffectStateManager::%s target is not a readable guest address", name);
        return 0;
    }
    return fn;
}

void d3dx_effect_destroy(ComObj *o) {
    if (!o->d3dx_effect)
        return;
    D3dxEffectHost *host = o->d3dx_effect.get();
    for (auto &entry : host->strings)
        heap_free(entry.second);
    host->strings.clear();
    for (auto &entry : host->pass_shaders) {
        if (entry.second.first)
            heap_free(entry.second.first);
        if (entry.second.second)
            heap_free(entry.second.second);
    }
    host->pass_shaders.clear();
    if (host->dispatch_scratch)
        heap_free(host->dispatch_scratch);
    host->dispatch_scratch = 0;
    host->dispatch_scratch_size = 0;
    efx_free_handles(host);
    efx_reconcile_refs(host->texture_refs, {});
    efx_reconcile_refs(host->saved_refs, {});
    if (host->state_manager) {
        X86 *c = guest_current_context();
        if (!c) {
            LOGW("d3d9: ID3DXEffectStateManager::Release requires a guest context");
            std::abort();
        } else {
            uint32_t release =
                efx_manager_method(host->state_manager, EFX_MANAGER_RELEASE, "Release");
            if (!release) {
                LOGW("d3d9: ID3DXEffectStateManager::Release unavailable during effect destroy");
                std::abort();
            } else
                guest_call(c, release, host->state_manager);
        }
        host->state_manager = 0;
    }
    ComObj *pool = com_get(host->pool_obj);
    ComObj *dev = com_get(host->device_id);
    if (dev && dev->d3d9_device) {
        recomp::d3d::d3dx_effect_release(*host->value);
        recomp::d3d::d3dx_effect_shutdown(*host->value, *dev->d3d9_device->value);
    }
    for (uint32_t id : host->published_shaders)
        if (ComObj *shader = com_get(id))
            com_release_internal(shader);
    host->published_shaders.clear();
    if (pool && pool->d3dx_effect_pool)
        efx_refresh_pool_textures(pool);
    if (pool)
        com_release(pool);
    if (dev)
        com_release(dev);
    o->d3dx_effect.reset();
}

void d3dx_effect_pool_destroy(ComObj *o) {
    if (!o || !o->d3dx_effect_pool)
        return;
    efx_reconcile_refs(o->d3dx_effect_pool->texture_refs, {});
    o->d3dx_effect_pool.reset();
}

void X_D3DX33CreateEffectPool(X86 *c) {
    uint32_t out = arg(c, 0);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out, 0);
    auto host = std::make_shared<D3dxEffectPoolHost>();
    ComObj *o = com_new(K_D3DXEFFECTPOOL);
    if (!o) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    o->d3dx_effect_pool = host;
    uint32_t view = com_view(o, IF_D3DXEFFECTPOOL33);
    if (!view) {
        com_release(o);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

void efx_create(X86 *c, ComObj *dev, uint32_t pool_addr, uint32_t flags, uint32_t out,
                const uint8_t *bytes, size_t size) {
    ComObj *pool = pool_addr ? com_this(pool_addr) : nullptr;
    if (pool_addr && (!pool || pool->kind != K_D3DXEFFECTPOOL || !pool->d3dx_effect_pool)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (flags & ~EFX_KNOWN_CREATION_FLAGS) {
        com_ret(c, bridge_result(
                       c, recomp::d3d::Status{recomp::d3d::StatusCode::Unsupported,
                                              rust::String("D3DXCreateEffect: "
                                                           "unknown effect creation flags")}));
        return;
    }
    auto host = std::make_shared<D3dxEffectHost>();
    host->device_id = dev->id;
    recomp::d3d::D3dxEffectCreateResult result = recomp::d3d::d3dx_effect_create(
        *host->value, *dev->d3d9_device->value, rust::Slice<const uint8_t>(bytes, size), flags);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    com_addref(dev);
    if (pool) {
        recomp::d3d::Status join = recomp::d3d::d3dx_effect_join_pool(
            *host->value, *pool->d3dx_effect_pool->value, dev->id);
        if (join.code != recomp::d3d::StatusCode::Ok) {
            recomp::d3d::d3dx_effect_release(*host->value);
            com_release(dev);
            com_ret(c, bridge_result(c, join));
            return;
        }
        com_addref(pool);
        host->pool_obj = pool->id;
    }
    ComObj *o = com_new(K_D3DXEFFECT);
    if (!o) {
        recomp::d3d::d3dx_effect_release(*host->value);
        if (pool)
            com_release(pool);
        com_release(dev);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    o->d3dx_effect = host;
    uint32_t view = com_view(o, IF_D3DXEFFECT33);
    if (!view) {
        com_release(o);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    efx_refresh_textures(o);
    if (pool)
        efx_refresh_pool_textures(pool);
    recomp::d3d::Status publish = efx_publish_shaders(dev, o);
    if (publish.code != recomp::d3d::StatusCode::Ok) {
        com_release(o);
        com_ret(c, bridge_result(c, publish));
        return;
    }
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

void X_D3DXCreateEffectFromFileA(X86 *c) {
    uint32_t device_addr = arg(c, 0), file = arg(c, 1), flags = arg(c, 4);
    uint32_t pool_addr = arg(c, 5), out = arg(c, 6), errors = arg(c, 7);
    if (errors && gm_valid(errors, 4))
        wr32(errors, 0);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out, 0);
    ComObj *dev = com_this(device_addr);
    if (!dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device || !file) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    std::string path = win32_host_path_op(gm_str(file, 1024), WIN32_FILE_READ);
    std::vector<uint8_t> bytes;
    if (!d3dx_read_file(path, bytes)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    efx_create(c, dev, pool_addr, flags, out, bytes.data(), bytes.size());
}

void Efx_GetDesc(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t desc = arg(c, 1);
    if (!fx || !desc || !gm_valid(desc, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxEffectDescResult result = recomp::d3d::d3dx_effect_desc(*efx_host(fx)->value);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    wr32(desc + 0, 0);
    wr32(desc + 4, result.desc.parameters);
    wr32(desc + 8, result.desc.techniques);
    wr32(desc + 12, result.desc.functions);
    com_ret(c, D3D_OK9);
}

void Efx_GetParameterDesc(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t desc = arg(c, 2);
    if (!fx || !desc || !gm_valid(desc, 44)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxEffectParamDescResult result = recomp::d3d::d3dx_effect_param_desc(
        *efx_host(fx)->value, efx_resolve_handle(fx, arg(c, 1), 0));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    std::vector<uint8_t> name(result.name.begin(), result.name.end());
    std::vector<uint8_t> semantic(result.semantic.begin(), result.semantic.end());
    uint32_t name_addr = name.empty() ? 0 : efx_guest_string(efx_host(fx), name);
    if (!name.empty() && !name_addr) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    uint32_t semantic_addr = semantic.empty() ? 0 : efx_guest_string(efx_host(fx), semantic);
    if (!semantic.empty() && !semantic_addr) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    wr32(desc + 0, name_addr);
    wr32(desc + 4, semantic_addr);
    wr32(desc + 8, result.desc.class_);
    wr32(desc + 12, result.desc.type_);
    wr32(desc + 16, result.desc.rows);
    wr32(desc + 20, result.desc.columns);
    wr32(desc + 24, result.desc.elements);
    wr32(desc + 28, result.desc.annotations);
    wr32(desc + 32, result.desc.struct_members);
    wr32(desc + 36, result.desc.flags);
    wr32(desc + 40, result.desc.bytes);
    com_ret(c, D3D_OK9);
}

void Efx_GetTechniqueDesc(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t desc = arg(c, 2);
    if (!fx || !desc || !gm_valid(desc, 12)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxEffectTechniqueDescResult result = recomp::d3d::d3dx_effect_technique_desc(
        *efx_host(fx)->value, efx_resolve_handle(fx, arg(c, 1), 1));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    std::vector<uint8_t> name(result.name.begin(), result.name.end());
    uint32_t name_addr = name.empty() ? 0 : efx_guest_string(efx_host(fx), name);
    if (!name.empty() && !name_addr) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    wr32(desc + 0, name_addr);
    wr32(desc + 4, result.desc.passes);
    wr32(desc + 8, result.desc.annotations);
    com_ret(c, D3D_OK9);
}

void Efx_GetPassDesc(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t desc = arg(c, 2);
    if (!fx || !desc || !gm_valid(desc, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    D3dxEffectHost *host = efx_host(fx);
    uint32_t pass = efx_resolve_handle(fx, arg(c, 1), 2);
    recomp::d3d::D3dxEffectPassDescResult result =
        recomp::d3d::d3dx_effect_pass_desc(*host->value, pass);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    std::vector<uint8_t> name(result.name.begin(), result.name.end());
    uint32_t name_addr = name.empty() ? 0 : efx_guest_string(host, name);
    if (!name.empty() && !name_addr) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    wr32(desc + 0, name_addr);
    wr32(desc + 4, result.desc.annotations);
    auto it = host->pass_shaders.find(pass);
    if (it == host->pass_shaders.end()) {
        auto copy_shader = [](const rust::Vec<uint8_t> &bytes) -> uint32_t {
            if (bytes.empty())
                return 0;
            uint32_t addr = heap_alloc((uint32_t)bytes.size(), false, 16);
            if (addr)
                memcpy(gm_ptr(addr), bytes.data(), bytes.size());
            return addr;
        };
        uint32_t vertex = copy_shader(result.desc.vertex_shader);
        uint32_t pixel = copy_shader(result.desc.pixel_shader);
        if ((!result.desc.vertex_shader.empty() && !vertex) ||
            (!result.desc.pixel_shader.empty() && !pixel)) {
            if (vertex)
                heap_free(vertex);
            if (pixel)
                heap_free(pixel);
            com_ret(c, E_OUTOFMEMORY);
            return;
        }
        it = host->pass_shaders.emplace(pass, std::make_pair(vertex, pixel)).first;
    }
    wr32(desc + 8, it->second.first);
    wr32(desc + 12, it->second.second);
    com_ret(c, D3D_OK9);
}

void Efx_GetParameter(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        set_eax(c, 0);
        return;
    }
    uint32_t parent = efx_resolve_handle(fx, arg(c, 1), 0);
    set_eax(c, efx_wrap_handle(
                   fx, recomp::d3d::d3dx_effect_enum(*efx_host(fx)->value, parent, arg(c, 2), 0)));
}

void Efx_GetParameterElement(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        set_eax(c, 0);
        return;
    }
    uint32_t parent = efx_resolve_handle(fx, arg(c, 1), 0);
    set_eax(c, efx_wrap_handle(
                   fx, recomp::d3d::d3dx_effect_enum(*efx_host(fx)->value, parent, arg(c, 2), 4)));
}

void Efx_GetParameterByName(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t name = arg(c, 2);
    if (!fx || !name) {
        set_eax(c, 0);
        return;
    }
    uint32_t parent = efx_resolve_handle(fx, arg(c, 1), 0);
    std::string text = gm_str(name, 16384);
    set_eax(c,
            efx_wrap_handle(
                fx, recomp::d3d::d3dx_effect_find(
                        *efx_host(fx)->value, parent,
                        rust::Slice<const uint8_t>((const uint8_t *)text.data(), text.size()), 0)));
}

void Efx_GetParameterBySemantic(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t semantic = arg(c, 2);
    set_eax(c, 0);
    if (!fx || !semantic)
        return;
    std::string want = gm_str(semantic, 16384);
    D3dxEffectHost *host = efx_host(fx);
    uint32_t parent = efx_resolve_handle(fx, arg(c, 1), 0);
    for (uint32_t index = 0;; ++index) {
        uint32_t handle = recomp::d3d::d3dx_effect_enum(*host->value, parent, index, 0);
        if (!handle)
            break;
        recomp::d3d::D3dxBytesResult name =
            recomp::d3d::d3dx_effect_param_semantic(*host->value, handle);
        std::string text(name.bytes.begin(), name.bytes.end());
        if (text == want) {
            set_eax(c, efx_wrap_handle(fx, handle));
            return;
        }
    }
}

void Efx_GetTechnique(X86 *c) {
    ComObj *fx = efx_this(c);
    set_eax(c, fx ? efx_wrap_handle(
                        fx, recomp::d3d::d3dx_effect_enum(*efx_host(fx)->value, 0, arg(c, 1), 1))
                  : 0);
}

void Efx_GetTechniqueByName(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t name = arg(c, 1);
    if (!fx || !name) {
        set_eax(c, 0);
        return;
    }
    std::string text = gm_str(name, 16384);
    set_eax(c,
            efx_wrap_handle(
                fx, recomp::d3d::d3dx_effect_find(
                        *efx_host(fx)->value, 0,
                        rust::Slice<const uint8_t>((const uint8_t *)text.data(), text.size()), 1)));
}

void Efx_GetPass(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        set_eax(c, 0);
        return;
    }
    uint32_t technique = efx_resolve_handle(fx, arg(c, 1), 1);
    set_eax(c, efx_wrap_handle(fx, recomp::d3d::d3dx_effect_enum(*efx_host(fx)->value, technique,
                                                                 arg(c, 2), 2)));
}

void Efx_GetPassByName(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t name = arg(c, 2);
    if (!fx || !name) {
        set_eax(c, 0);
        return;
    }
    uint32_t technique = efx_resolve_handle(fx, arg(c, 1), 1);
    std::string text = gm_str(name, 16384);
    set_eax(c,
            efx_wrap_handle(
                fx, recomp::d3d::d3dx_effect_find(
                        *efx_host(fx)->value, technique,
                        rust::Slice<const uint8_t>((const uint8_t *)text.data(), text.size()), 2)));
}

void Efx_GetAnnotation(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        set_eax(c, 0);
        return;
    }
    uint32_t object = efx_resolve_handle(fx, arg(c, 1), 3);
    set_eax(c, efx_wrap_handle(
                   fx, recomp::d3d::d3dx_effect_enum(*efx_host(fx)->value, object, arg(c, 2), 3)));
}

void Efx_GetAnnotationByName(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t name = arg(c, 2);
    if (!fx || !name) {
        set_eax(c, 0);
        return;
    }
    uint32_t object = efx_resolve_handle(fx, arg(c, 1), 3);
    std::string text = gm_str(name, 16384);
    set_eax(c,
            efx_wrap_handle(
                fx, recomp::d3d::d3dx_effect_find(
                        *efx_host(fx)->value, object,
                        rust::Slice<const uint8_t>((const uint8_t *)text.data(), text.size()), 3)));
}

static void efx_apply(X86 *c, uint32_t setter, const uint8_t *data, size_t size) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t handle = efx_resolve_handle(fx, arg(c, 1), 0);
    efx_status(c, recomp::d3d::d3dx_effect_set(*efx_host(fx)->value, handle, setter,
                                               rust::Slice<const uint8_t>(data, size)));
}

static void efx_set_array_n(X86 *c, uint32_t setter, uint32_t element, uint32_t count) {
    uint32_t addr = arg(c, 2);
    if (!addr || !count || !gm_fits_n(addr, count, element)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    efx_apply(c, setter, (const uint8_t *)gm_ptr(addr), (size_t)count * element);
}

static void efx_set_array(X86 *c, uint32_t setter, uint32_t element) {
    efx_set_array_n(c, setter, element, arg(c, 3));
}

void Efx_SetValue(X86 *c) {
    uint32_t addr = arg(c, 2), size = arg(c, 3);
    if (size && (!addr || !gm_valid(addr, size))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    efx_apply(c, 0, size ? (const uint8_t *)gm_ptr(addr) : nullptr, size);
}

void Efx_SetRawValue(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t addr = arg(c, 2), offset = arg(c, 3), bytes = arg(c, 4);
    if (!fx || (bytes && (!addr || !gm_valid(addr, bytes)))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t handle = efx_resolve_handle(fx, arg(c, 1), 0);
    efx_status(
        c, recomp::d3d::d3dx_effect_set_raw(
               *efx_host(fx)->value, handle, offset,
               rust::Slice<const uint8_t>(bytes ? (const uint8_t *)gm_ptr(addr) : nullptr, bytes)));
}

void Efx_SetBool(X86 *c) {
    uint32_t value = arg(c, 2) ? 1 : 0;
    efx_apply(c, 1, (const uint8_t *)&value, 4);
}
void Efx_SetBoolArray(X86 *c) {
    efx_set_array(c, 2, 4);
}
void Efx_SetInt(X86 *c) {
    uint32_t value = arg(c, 2);
    efx_apply(c, 3, (const uint8_t *)&value, 4);
}
void Efx_SetIntArray(X86 *c) {
    efx_set_array(c, 4, 4);
}
void Efx_SetFloat(X86 *c) {
    uint32_t value = arg(c, 2);
    efx_apply(c, 5, (const uint8_t *)&value, 4);
}
void Efx_SetFloatArray(X86 *c) {
    efx_set_array(c, 6, 4);
}
void Efx_SetVector(X86 *c) {
    efx_set_array_n(c, 7, 16, 1);
}
void Efx_SetVectorArray(X86 *c) {
    efx_set_array(c, 8, 16);
}
void Efx_SetMatrix(X86 *c) {
    efx_set_array_n(c, 9, 64, 1);
}
void Efx_SetMatrixArray(X86 *c) {
    efx_set_array(c, 10, 64);
}
void Efx_SetMatrixTranspose(X86 *c) {
    efx_set_array_n(c, 12, 64, 1);
}
void Efx_SetMatrixTransposeArray(X86 *c) {
    efx_set_array(c, 13, 64);
}

static void efx_set_pointer_array(X86 *c, uint32_t setter) {
    uint32_t addr = arg(c, 2), count = arg(c, 3);
    if (!addr || !count || !gm_fits_n(addr, count, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    std::vector<uint8_t> gathered;
    gathered.reserve((size_t)count * 64);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t pointer = rd32(addr + i * 4);
        if (!pointer || !gm_valid(pointer, 64)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        const uint8_t *bytes = (const uint8_t *)gm_ptr(pointer);
        gathered.insert(gathered.end(), bytes, bytes + 64);
    }
    efx_apply(c, setter, gathered.data(), gathered.size());
}

void Efx_SetMatrixPointerArray(X86 *c) {
    efx_set_pointer_array(c, 11);
}
void Efx_SetMatrixTransposePointerArray(X86 *c) {
    efx_set_pointer_array(c, 14);
}

static void efx_get(X86 *c, uint32_t kind, uint64_t limit) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t addr = arg(c, 2);
    uint32_t handle = efx_resolve_handle(fx, arg(c, 1), 0);
    recomp::d3d::D3dxBytesResult result =
        recomp::d3d::d3dx_effect_get(*efx_host(fx)->value, handle, kind);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    size_t bytes = std::min<size_t>(result.bytes.size(), (size_t)limit);
    if (bytes && (!addr || !gm_valid(addr, (uint32_t)bytes))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (bytes)
        memcpy(gm_ptr(addr), result.bytes.data(), bytes);
    com_ret(c, D3D_OK9);
}

static uint64_t efx_array_bytes(uint32_t count, uint32_t element) {
    return (uint64_t)count * element;
}

void Efx_GetValue(X86 *c) {
    efx_get(c, 3, arg(c, 3));
}
void Efx_GetBool(X86 *c) {
    efx_get(c, 2, 4);
}
void Efx_GetInt(X86 *c) {
    efx_get(c, 1, 4);
}
void Efx_GetFloat(X86 *c) {
    efx_get(c, 0, 4);
}
void Efx_GetBoolArray(X86 *c) {
    efx_get(c, 6, efx_array_bytes(arg(c, 3), 4));
}
void Efx_GetIntArray(X86 *c) {
    efx_get(c, 5, efx_array_bytes(arg(c, 3), 4));
}
void Efx_GetFloatArray(X86 *c) {
    efx_get(c, 4, efx_array_bytes(arg(c, 3), 4));
}
void Efx_GetVector(X86 *c) {
    efx_get(c, 7, 16);
}
void Efx_GetVectorArray(X86 *c) {
    efx_get(c, 8, efx_array_bytes(arg(c, 3), 16));
}
void Efx_GetMatrix(X86 *c) {
    efx_get(c, 9, 64);
}
void Efx_GetMatrixArray(X86 *c) {
    efx_get(c, 10, efx_array_bytes(arg(c, 3), 64));
}
void Efx_GetMatrixTranspose(X86 *c) {
    efx_get(c, 11, 64);
}
void Efx_GetMatrixTransposeArray(X86 *c) {
    efx_get(c, 12, efx_array_bytes(arg(c, 3), 64));
}

void Efx_GetString(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t out = arg(c, 2);
    if (!fx || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3dxBytesResult result = recomp::d3d::d3dx_effect_get(
        *efx_host(fx)->value, efx_resolve_handle(fx, arg(c, 1), 0), 13);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    std::vector<uint8_t> bytes(result.bytes.begin(), result.bytes.end());
    uint32_t addr = bytes.empty() ? 0 : efx_guest_string(efx_host(fx), bytes);
    if (!bytes.empty() && !addr) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    wr32(out, addr);
    com_ret(c, D3D_OK9);
}

void Efx_SetTexture(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t handle = efx_resolve_handle(fx, arg(c, 1), 0);
    uint32_t texture = arg(c, 2);
    ComObj *tex = texture ? com_this(texture) : nullptr;
    if (texture && !tex) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (tex && (!efx_texture_kind(tex->kind) || tex->dev_d3d != fx->d3dx_effect->device_id)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t id = tex ? tex->id : 0;
    recomp::d3d::D3dxEffectTextureSetResult result =
        recomp::d3d::d3dx_effect_set_texture(*efx_host(fx)->value, handle, id);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    if (result.previous == id) {
        com_ret(c, D3D_OK9);
        return;
    }
    efx_update_texture_refs(fx, result.shared, result.previous, id);
    com_ret(c, D3D_OK9);
}

void Efx_GetTexture(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t out = arg(c, 2);
    if (!fx || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t handle = efx_resolve_handle(fx, arg(c, 1), 0);
    recomp::d3d::ValueResult result =
        recomp::d3d::d3dx_effect_texture(*efx_host(fx)->value, handle);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    ComObj *tex = com_get(result.value);
    if (!tex || !efx_texture_kind(tex->kind) || tex->dev_d3d != fx->d3dx_effect->device_id) {
        com_out_ptr(out, 0);
        com_ret(c, D3D_OK9);
        return;
    }
    uint32_t view = com_view(tex, IF_D3DBASETEXTURE9);
    if (!view) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_addref(tex);
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

void Efx_GetPool(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t out = arg(c, 1);
    if (!fx || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *pool = com_get(efx_host(fx)->pool_obj);
    if (!pool) {
        com_out_ptr(out, 0);
        com_ret(c, D3D_OK9);
        return;
    }
    uint32_t view = com_view(pool, IF_D3DXEFFECTPOOL33);
    if (!view) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_addref(pool);
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

void Efx_SetTechnique(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    efx_status(c, recomp::d3d::d3dx_effect_set_technique(*efx_host(fx)->value,
                                                         efx_resolve_handle(fx, arg(c, 1), 1)));
}

void Efx_GetCurrentTechnique(X86 *c) {
    ComObj *fx = efx_this(c);
    set_eax(c, fx ? efx_wrap_handle(
                        fx, recomp::d3d::d3dx_effect_current_technique(*efx_host(fx)->value))
                  : 0);
}

void Efx_ValidateTechnique(X86 *c) {
    ComObj *fx = efx_this(c);
    if (!fx) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    efx_status(c, recomp::d3d::d3dx_effect_validate_technique(
                      *efx_host(fx)->value, efx_resolve_handle(fx, arg(c, 1), 1)));
}

void Efx_FindNextValidTechnique(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t out = arg(c, 2);
    if (!fx || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t next = recomp::d3d::d3dx_effect_find_next_valid(*efx_host(fx)->value,
                                                             efx_resolve_handle(fx, arg(c, 1), 1));
    uint32_t wrapped = efx_wrap_handle(fx, next);
    if (next && !wrapped) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    wr32(out, wrapped);
    com_ret(c, next ? D3D_OK9 : 1u);
}

void Efx_IsParameterUsed(X86 *c) {
    ComObj *fx = efx_this(c);
    set_eax(c, fx ? recomp::d3d::d3dx_effect_is_parameter_used(*efx_host(fx)->value,
                                                               efx_resolve_handle(fx, arg(c, 1), 0),
                                                               efx_resolve_handle(fx, arg(c, 2), 1))
                  : 0);
}

static bool efx_hr_failed(uint32_t hr) {
    return (int32_t)hr < 0;
}

static uint32_t efx_dispatch_commands(X86 *c, ComObj *fx, ComObj *dev,
                                      const rust::Vec<recomp::d3d::D3dxEffectCommand> &commands,
                                      const rust::Vec<float> &values) {
    EFFECT_METRIC_SCOPE(Dispatch);
    D3dxEffectHost *host = efx_host(fx);
    if (!host || !dev || !dev->d3d9_device)
        return D3DERR_INVALIDCALL;
    const size_t command_count = commands.size();
    if (command_count == 0)
        return D3D_OK9;
    uint32_t manager = host->state_manager;
    if (!efx_manager_valid(manager)) {
        LOGW("d3d9: ID3DXEffect needs a valid ID3DXEffectStateManager for %u commands",
             (unsigned)command_count);
        return D3DERR_INVALIDCALL;
    }
    const recomp::d3d::D3dxEffectCommand *cmd_list = commands.data();
    uint32_t resolved_inline[128];
    std::vector<uint32_t> resolved_heap;
    uint32_t *resolved = resolved_inline;
    if (command_count > std::size(resolved_inline)) {
        resolved_heap.resize(command_count);
        resolved = resolved_heap.data();
    }
    std::fill(resolved, resolved + command_count, 0u);
    uint32_t pinned_inline[32];
    std::vector<uint32_t> pinned_heap;
    size_t pinned_count = 0;
    auto pinned_at = [&](size_t i) {
        return i < std::size(pinned_inline) ? pinned_inline[i]
                                            : pinned_heap[i - std::size(pinned_inline)];
    };
    auto pin = [&](uint32_t id) {
        for (size_t i = 0; i < pinned_count; ++i)
            if (pinned_at(i) == id)
                return false;
        if (pinned_count < std::size(pinned_inline))
            pinned_inline[pinned_count] = id;
        else
            pinned_heap.push_back(id);
        ++pinned_count;
        return true;
    };
    bool stale = false;
    bool oom = false;
    for (size_t i = 0; i < command_count && !stale && !oom; ++i) {
        const recomp::d3d::D3dxEffectCommand &cmd = cmd_list[i];
        if (cmd.kind == recomp::d3d::D3dxEffectCommandKind::SetTexture) {
            if (!cmd.value)
                continue;
            ComObj *o = com_get(cmd.value);
            if (!o || !efx_texture_kind(o->kind) || o->dev_d3d != host->device_id) {
                LOGW("d3d9: ID3DXEffectStateManager::SetTexture stale texture %u", cmd.value);
                stale = true;
                break;
            }
            resolved[i] = com_view(o, IF_D3DBASETEXTURE9);
            if (!resolved[i]) {
                oom = true;
                break;
            }
            if (pin(cmd.value))
                com_addref(o);
        } else if (cmd.kind == recomp::d3d::D3dxEffectCommandKind::SetVertexShader ||
                   cmd.kind == recomp::d3d::D3dxEffectCommandKind::SetPixelShader) {
            if (!cmd.value)
                continue;
            bool vertex = cmd.kind == recomp::d3d::D3dxEffectCommandKind::SetVertexShader;
            auto it = dev->d3d9_device->shader_views.find(cmd.value);
            ComObj *o = it == dev->d3d9_device->shader_views.end() ? nullptr : com_get(it->second);
            if (!o || o->kind != (vertex ? K_D3D9VS : K_D3D9PS) || o->dev_d3d != dev->id) {
                LOGW("d3d9: ID3DXEffectStateManager::%s stale shader handle %u",
                     vertex ? "SetVertexShader" : "SetPixelShader", cmd.value);
                stale = true;
                break;
            }
            resolved[i] = com_view(o, vertex ? IF_D3DVERTEXSHADER9 : IF_D3DPIXELSHADER9);
            if (!resolved[i]) {
                oom = true;
                break;
            }
            if (pin(it->second))
                com_addref(o);
        }
    }

    auto unpin = [&]() {
        for (size_t i = 0; i < pinned_count; ++i)
            if (ComObj *o = com_get(pinned_at(i)))
                com_release(o);
    };

    if (stale || oom) {
        unpin();
        return oom ? E_OUTOFMEMORY : D3DERR_INVALIDCALL;
    }

    auto temporary = [&](uint32_t bytes) -> uint32_t {
        if (!bytes)
            return 0;
        if (bytes > host->dispatch_scratch_size) {
            if (host->dispatch_scratch)
                heap_free(host->dispatch_scratch);
            host->dispatch_scratch = heap_alloc(bytes, false, 16);
            host->dispatch_scratch_size = host->dispatch_scratch ? bytes : 0;
        }
        return host->dispatch_scratch;
    };

    struct ManagerMethod {
        uint32_t fn = 0;
        RecompHostCall host = nullptr;
        bool resolved = false;
    };
    ManagerMethod methods[EFX_MANAGER_SET_PIXEL_SHADER_CONSTANT_F / 4 + 1];
    auto method = [&](uint32_t offset, const char *name, uint32_t nargs) -> const ManagerMethod & {
        ManagerMethod &m = methods[offset / 4];
        if (!m.resolved) {
            m.fn = efx_manager_method(manager, offset, name);
            m.host = m.fn ? recomp_host_call(m.fn, nargs) : nullptr;
            m.resolved = true;
        }
        return m;
    };
    auto invoke = [&](uint32_t offset, const char *name,
                      std::initializer_list<uint32_t> args) -> uint32_t {
        const ManagerMethod &m = method(offset, name, (uint32_t)args.size());
        if (!m.fn) {
            stale = true;
            return D3D_OK9;
        }
        if (m.host)
            return m.host(c, args.begin());
        return guest_call(c, m.fn, args.begin(), (int)args.size());
    };
    const float *value_data = values.data();
    const size_t value_total = values.size();

    uint32_t failure = D3D_OK9;
    for (size_t i = 0; i < command_count && !oom; ++i) {
        const recomp::d3d::D3dxEffectCommand &cmd = cmd_list[i];
        uint32_t result = D3D_OK9;
        switch (cmd.kind) {
        case recomp::d3d::D3dxEffectCommandKind::SetRenderState:
            result = invoke(EFX_MANAGER_SET_RENDER_STATE, "SetRenderState",
                            {manager, cmd.state, cmd.value});
            break;
        case recomp::d3d::D3dxEffectCommandKind::SetTextureStageState:
            result = invoke(EFX_MANAGER_SET_TEXTURE_STAGE_STATE, "SetTextureStageState",
                            {manager, cmd.index, cmd.state, cmd.value});
            break;
        case recomp::d3d::D3dxEffectCommandKind::SetSamplerState:
            result = invoke(EFX_MANAGER_SET_SAMPLER_STATE, "SetSamplerState",
                            {manager, cmd.index, cmd.state, cmd.value});
            break;
        case recomp::d3d::D3dxEffectCommandKind::SetTransform: {
            if (cmd.count != 16 || (size_t)cmd.offset + 16 > value_total) {
                LOGW("d3d9: ID3DXEffectStateManager::SetTransform has an invalid matrix span");
                stale = true;
                break;
            }
            uint32_t buf = temporary(64);
            if (!buf) {
                oom = true;
                break;
            }
            memcpy(gm_ptr(buf), value_data + cmd.offset, 64);
            result = invoke(EFX_MANAGER_SET_TRANSFORM, "SetTransform", {manager, cmd.state, buf});
            break;
        }
        case recomp::d3d::D3dxEffectCommandKind::SetTexture:
            result =
                invoke(EFX_MANAGER_SET_TEXTURE, "SetTexture", {manager, cmd.index, resolved[i]});
            break;
        case recomp::d3d::D3dxEffectCommandKind::SetFVF:
            result = invoke(EFX_MANAGER_SET_FVF, "SetFVF", {manager, cmd.value});
            break;
        case recomp::d3d::D3dxEffectCommandKind::SetVertexShader:
            result =
                invoke(EFX_MANAGER_SET_VERTEX_SHADER, "SetVertexShader", {manager, resolved[i]});
            break;
        case recomp::d3d::D3dxEffectCommandKind::SetPixelShader:
            result = invoke(EFX_MANAGER_SET_PIXEL_SHADER, "SetPixelShader", {manager, resolved[i]});
            break;
        case recomp::d3d::D3dxEffectCommandKind::SetVertexShaderConstantF:
        case recomp::d3d::D3dxEffectCommandKind::SetPixelShaderConstantF: {
            bool vertex = cmd.kind == recomp::d3d::D3dxEffectCommandKind::SetVertexShaderConstantF;
            const char *name = vertex ? "SetVertexShaderConstantF" : "SetPixelShaderConstantF";
            if (cmd.count % 4 != 0 || (size_t)cmd.offset + cmd.count > value_total ||
                cmd.count > UINT32_MAX / 4) {
                LOGW("d3d9: ID3DXEffectStateManager::%s has an invalid constant span", name);
                stale = true;
                break;
            }
            uint32_t bytes = cmd.count * 4;
            uint32_t buf = temporary(bytes);
            if (bytes && !buf) {
                oom = true;
                break;
            }
            if (bytes)
                memcpy(gm_ptr(buf), value_data + cmd.offset, bytes);
            result = invoke(vertex ? EFX_MANAGER_SET_VERTEX_SHADER_CONSTANT_F
                                   : EFX_MANAGER_SET_PIXEL_SHADER_CONSTANT_F,
                            name, {manager, cmd.index, buf, cmd.count / 4});
            break;
        }
        default:
            LOGW("d3d9: ID3DXEffectStateManager command %d is unsupported", (int)cmd.kind);
            stale = true;
            break;
        }
        if (stale || oom)
            break;
        if (efx_hr_failed(result))
            failure = result;
    }

    unpin();
    if (oom)
        return E_OUTOFMEMORY;
    if (stale)
        return D3DERR_INVALIDCALL;
    return failure;
}

static bool d3d9_fvf_decl_view(ComObj *dev, uint32_t handle) {
    if (dev->d3d9_device->decl_views.find(handle) != dev->d3d9_device->decl_views.end())
        return true;
    ComObj *d = com_new(K_D3D9DECL);
    if (!d)
        return false;
    d->dev_d3d = dev->id;
    d->d3d9_state_handle = handle;
    com_internalize(d);
    if (!com_view(d, IF_D3DVERTEXDECL9)) {
        com_release_internal(d);
        return false;
    }
    dev->d3d9_device->decl_views[handle] = d->id;
    dev->d3d9_device->fvf_decls.insert(d->id);
    return true;
}

static uint32_t efx_run(X86 *c, ComObj *fx, ComObj *dev, recomp::d3d::D3dxEffectRunResult &result) {
    EFFECT_METRIC_SCOPE(Run);
    D3dxEffectHost *host = efx_host(fx);
    uint32_t hr;
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        if (result.reserved)
            recomp::d3d::d3dx_effect_batch_finish(*host->value, false);
        efx_refresh_textures(fx);
        if (ComObj *pool = com_get(host->pool_obj))
            efx_refresh_pool_textures(pool);
        d3d9_refresh_bindings(dev);
        hr = bridge_result(c, result.status);
    } else {
        hr = efx_dispatch_commands(c, fx, dev, result.commands, result.values);
        if (result.reserved)
            recomp::d3d::d3dx_effect_batch_finish(*host->value, !efx_hr_failed(hr));
        else {
            dev->d3d9_device->sync_native_state_from_bridge();
            if (result.bindings_changed)
                d3d9_refresh_effect_bindings(dev, true);
        }
    }
    recomp::d3d::d3dx_effect_recycle(*host->value, std::move(result.commands),
                                     std::move(result.values));
    return hr;
}

void Efx_Begin(X86 *c) {
    FRAME_METRIC_SCOPE(Effect);
    EFFECT_METRIC_SCOPE(Begin);
    ComObj *fx = efx_this(c);
    ComObj *dev = efx_device(c);
    uint32_t passes = arg(c, 1);
    if (!fx || !dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (passes && !gm_valid(passes, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result =
        recomp::d3d::d3dx_effect_begin(*efx_host(fx)->value, *dev->d3d9_device->value, arg(c, 2));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        efx_status(c, result.status);
        return;
    }
    if (passes)
        wr32(passes, result.value);
    D3dxEffectHost *host = efx_host(fx);
    host->restores_state = !(arg(c, 2) & 1) && !host->state_manager;
    efx_refresh_saved(dev, fx);
    com_ret(c, D3D_OK9);
}

void Efx_BeginPass(X86 *c) {
    FRAME_METRIC_SCOPE(Effect);
    EFFECT_METRIC_SCOPE(BeginPass);
    ComObj *fx = efx_this(c);
    ComObj *dev = efx_device(c);
    if (!fx || !dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_addref(fx);
    com_addref(dev);
    recomp::d3d::D3dxEffectRunResult result = recomp::d3d::d3dx_effect_begin_pass(
        *efx_host(fx)->value, *dev->d3d9_device->value, arg(c, 1));
    uint32_t hr = efx_run(c, fx, dev, result);
    com_release(dev);
    com_release(fx);
    com_ret(c, hr);
}

void Efx_CommitChanges(X86 *c) {
    FRAME_METRIC_SCOPE(Effect);
    EFFECT_METRIC_SCOPE(Commit);
    ComObj *fx = efx_this(c);
    ComObj *dev = efx_device(c);
    if (!fx || !dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_addref(fx);
    com_addref(dev);
    recomp::d3d::D3dxEffectRunResult result =
        recomp::d3d::d3dx_effect_commit(*efx_host(fx)->value, *dev->d3d9_device->value);
    uint32_t hr = efx_run(c, fx, dev, result);
    com_release(dev);
    com_release(fx);
    com_ret(c, hr);
}

void Efx_EndPass(X86 *c) {
    FRAME_METRIC_SCOPE(Effect);
    EFFECT_METRIC_SCOPE(EndPass);
    ComObj *fx = efx_this(c);
    if (!fx) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    efx_status(c, recomp::d3d::d3dx_effect_end_pass(*efx_host(fx)->value));
}

void Efx_End(X86 *c) {
    FRAME_METRIC_SCOPE(Effect);
    EFFECT_METRIC_SCOPE(End);
    ComObj *fx = efx_this(c);
    ComObj *dev = efx_device(c);
    if (!fx || !dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    D3dxEffectHost *host = efx_host(fx);
    recomp::d3d::Status result =
        recomp::d3d::d3dx_effect_end(*host->value, *dev->d3d9_device->value);
    if (host->restores_state) {
        dev->d3d9_device->sync_native_state_from_bridge();
        d3d9_refresh_effect_bindings(dev, false);
    }
    host->restores_state = false;
    if (result.code == recomp::d3d::StatusCode::Ok)
        efx_drop_saved(fx);
    efx_status(c, result);
}

void Efx_GetDevice(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t out = arg(c, 1);
    ComObj *dev = fx ? com_get(fx->d3dx_effect->device_id) : nullptr;
    if (!fx || !dev || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t view = com_view(dev, IF_D3DDEVICE9);
    if (!view) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_addref(dev);
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

void Efx_OnLostDevice(X86 *c) {
    ComObj *fx = efx_this(c);
    ComObj *dev = efx_device(c);
    if (!fx || !dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status result =
        recomp::d3d::d3dx_effect_on_lost(*efx_host(fx)->value, *dev->d3d9_device->value);
    efx_drop_saved(fx);
    efx_refresh_textures(fx);
    if (ComObj *pool = com_get(efx_host(fx)->pool_obj))
        efx_refresh_pool_textures(pool);
    d3d9_refresh_bindings(dev);
    efx_status(c, result);
}

void Efx_OnResetDevice(X86 *c) {
    ComObj *fx = efx_this(c);
    ComObj *dev = efx_device(c);
    if (!fx || !dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status result =
        recomp::d3d::d3dx_effect_on_reset(*efx_host(fx)->value, *dev->d3d9_device->value);
    efx_refresh_textures(fx);
    if (ComObj *pool = com_get(efx_host(fx)->pool_obj))
        efx_refresh_pool_textures(pool);
    efx_status(c, result);
}

void Efx_SetStateManager(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t manager = arg(c, 1);
    if (!fx) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    D3dxEffectHost *host = efx_host(fx);
    if (recomp::d3d::d3dx_effect_batch_active(*host->value)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (manager && !efx_manager_valid(manager)) {
        LOGW("d3d9: ID3DXEffectStateManager manager %#x is not a valid interface", manager);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t addref = manager ? efx_manager_method(manager, EFX_MANAGER_ADDREF, "AddRef") : 0;
    uint32_t manager_release =
        manager ? efx_manager_method(manager, EFX_MANAGER_RELEASE, "Release") : 0;
    uint32_t old = host->state_manager;
    uint32_t release = old ? efx_manager_method(old, EFX_MANAGER_RELEASE, "Release") : 0;
    if ((manager && (!addref || !manager_release)) || (old && !release)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status set =
        recomp::d3d::d3dx_effect_set_state_manager(*host->value, manager != 0);
    if (set.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, set));
        return;
    }
    com_addref(fx);
    if (manager)
        guest_call(c, addref, manager);
    host->state_manager = manager;
    if (old)
        guest_call(c, release, old);
    recomp::d3d::d3dx_effect_batch_finish(*host->value, true);
    if (manager)
        efx_drop_saved(fx);
    com_release(fx);
    com_ret(c, D3D_OK9);
}

void Efx_GetStateManager(X86 *c) {
    ComObj *fx = efx_this(c);
    uint32_t out = arg(c, 1);
    if (!fx || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    D3dxEffectHost *host = efx_host(fx);
    uint32_t manager = host->state_manager;
    if (manager) {
        uint32_t addref = efx_manager_method(manager, EFX_MANAGER_ADDREF, "AddRef");
        if (!addref) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        com_addref(fx);
        guest_call(c, addref, manager);
        wr32(out, manager);
        com_release(fx);
    } else {
        wr32(out, 0);
    }
    com_ret(c, D3D_OK9);
}

static uint32_t d3dx_profile_string(const std::string &profile) {
    if (profile.empty())
        return 0;
    auto &cache = d3dx_profile_strings();
    auto it = cache.find(profile);
    if (it != cache.end())
        return it->second;
    uint32_t addr = heap_alloc((uint32_t)profile.size() + 1, true, 16);
    if (!addr)
        return 0;
    gm_put_str(addr, profile.c_str(), (uint32_t)profile.size() + 1);
    cache[profile] = addr;
    return addr;
}

static void d3dx_shader_profile(X86 *c, bool vertex) {
    ComObj *dev = com_this(arg(c, 0));
    if (!dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device) {
        set_eax(c, 0);
        return;
    }
    recomp::d3d::D3dxProfilesResult result =
        recomp::d3d::d3dx_shader_profiles(*dev->d3d9_device->value);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        set_eax(c, 0);
        return;
    }
    std::string profile = vertex ? std::string(result.vertex) : std::string(result.pixel);
    set_eax(c, d3dx_profile_string(profile));
}

void X_D3DXGetVertexShaderProfile(X86 *c) {
    d3dx_shader_profile(c, true);
}

void X_D3DXGetPixelShaderProfile(X86 *c) {
    d3dx_shader_profile(c, false);
}

static bool d3dx_matrix_read(uint32_t addr, float out[16]) {
    if (!addr || !gm_valid(addr, 64))
        return false;
    for (int i = 0; i < 16; ++i)
        out[i] = d3dx_rf(addr + (uint32_t)i * 4);
    return true;
}

static void d3dx_matrix_write(uint32_t addr, const std::array<float, 16> &values) {
    for (size_t i = 0; i < values.size(); ++i)
        d3dx_wf(addr + (uint32_t)i * 4, values[i]);
}

static void d3dx_matrix_multiply(X86 *c, bool transpose) {
    uint32_t out = arg(c, 0), a = arg(c, 1), b = arg(c, 2);
    float ma[16], mb[16];
    if (!d3dx_matrix_read(a, ma) || !d3dx_matrix_read(b, mb) || (!out || !gm_valid(out, 64))) {
        set_eax(c, 0);
        return;
    }
    recomp::d3d::D3dxMatrixResult result = recomp::d3d::d3dx_matrix_multiply(
        rust::Slice<const float>(ma, 16), rust::Slice<const float>(mb, 16));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        set_eax(c, 0);
        return;
    }
    if (transpose) {
        result =
            recomp::d3d::d3dx_matrix_transpose(rust::Slice<const float>(result.values.data(), 16));
        if (result.status.code != recomp::d3d::StatusCode::Ok) {
            set_eax(c, 0);
            return;
        }
    }
    d3dx_matrix_write(out, result.values);
    set_eax(c, out);
}

void X_D3DX33MatrixMultiply(X86 *c) {
    d3dx_matrix_multiply(c, false);
}

void X_D3DXMatrixMultiplyTranspose(X86 *c) {
    d3dx_matrix_multiply(c, true);
}

void X_D3DX33MatrixTranspose(X86 *c) {
    uint32_t out = arg(c, 0), in = arg(c, 1);
    float m[16];
    if (!d3dx_matrix_read(in, m) || (!out || !gm_valid(out, 64))) {
        set_eax(c, 0);
        return;
    }
    recomp::d3d::D3dxMatrixResult result =
        recomp::d3d::d3dx_matrix_transpose(rust::Slice<const float>(m, 16));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        set_eax(c, 0);
        return;
    }
    d3dx_matrix_write(out, result.values);
    set_eax(c, out);
}

static void d3dx_matrix_inverse(X86 *c, bool write_singular) {
    uint32_t out = arg(c, 0), pdet = arg(c, 1), in = arg(c, 2);
    float m[16];
    if (!d3dx_matrix_read(in, m) || (!out || !gm_valid(out, 64)) || (pdet && !gm_valid(pdet, 4))) {
        set_eax(c, 0);
        return;
    }
    recomp::d3d::D3dxMatrixInverseResult result =
        recomp::d3d::d3dx_matrix_inverse(rust::Slice<const float>(m, 16));
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        set_eax(c, 0);
        return;
    }
    if (pdet && (result.valid || write_singular))
        d3dx_wf(pdet, result.determinant);
    if (!result.valid) {
        set_eax(c, 0);
        return;
    }
    d3dx_matrix_write(out, result.values);
    set_eax(c, out);
}

void X_D3DX33MatrixInverse(X86 *c) {
    d3dx_matrix_inverse(c, false);
}

void X_D3DXMatrixInverse(X86 *c) {
    d3dx_matrix_inverse(c, true);
}

static bool d3d9_guest_rect_owner(const ComObj *owner) {
    return owner && !owner->d3d9_implicit &&
           (owner->kind == K_D3D9TEXTURE || owner->kind == K_D3D9SURFACE);
}

static recomp::d3d::GuestTexture &d3d9_guest_texture(D3d9HostResource &resource) {
    if (!resource.guest_texture)
        resource.guest_texture.emplace(recomp::d3d::new_guest_texture());
    return **resource.guest_texture;
}

static void level_lock_wgpu(X86 *c, ComObj *o, uint32_t face, uint32_t level, bool volume,
                            uint32_t rect_addr, uint32_t box_addr, uint32_t flags, uint32_t out,
                            bool box_output) {
    uint32_t owner_face = 0, owner_level = 0;
    bool owner_volume = false;
    ComObj *owner = level_owner(o, &owner_face, &owner_level, &owner_volume);
    if (owner && owner != o) {
        face = owner_face;
        level = owner_level;
        volume = owner_volume;
    }
    if (!owner || !owner->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    if (d3d9_guest_rect_owner(owner) && !volume && !box_output) {
        auto callbacks = guest_memory_callbacks();
        auto prepared = recomp::d3d::guest_rect_prepare(reinterpret_cast<uintptr_t>(&callbacks),
                                                        out, rect_addr, level, flags);
        if (prepared.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, prepared.status));
            return;
        }
        if (!d3d9_flush_resource_owner(c, owner))
            return;
        auto &resource = *owner->d3d9_resource;
        auto status = recomp::d3d::guest_rect_lock(d3d9_guest_texture(resource), *resource.value,
                                                   reinterpret_cast<uintptr_t>(&callbacks),
                                                   prepared.request, out);
        com_ret(c, bridge_result(c, status));
        return;
    }
    if (!out || !gm_valid(out, box_output ? 12 : 8) || (rect_addr && !gm_valid(rect_addr, 16)) ||
        (box_addr && !gm_valid(box_addr, 24))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9LevelLockRequest request{};
    request.face = face;
    request.level = level;
    request.volume = volume;
    request.full_region = volume ? box_addr == 0 : rect_addr == 0;
    request.flags = flags;
    if (box_addr) {
        request.volume_box.left = rd32(box_addr + 0);
        request.volume_box.top = rd32(box_addr + 4);
        request.volume_box.right = rd32(box_addr + 8);
        request.volume_box.bottom = rd32(box_addr + 12);
        request.volume_box.front = rd32(box_addr + 16);
        request.volume_box.back = rd32(box_addr + 20);
    }
    if (rect_addr) {
        request.rect.left = (int32_t)rd32(rect_addr + 0);
        request.rect.top = (int32_t)rd32(rect_addr + 4);
        request.rect.right = (int32_t)rd32(rect_addr + 8);
        request.rect.bottom = (int32_t)rd32(rect_addr + 12);
    }
    D3d9HostResource *h = owner->d3d9_resource.get();
    if (!d3d9_flush_resource_owner(c, owner))
        return;
    uint64_t key = ((uint64_t)face << 32) | level;
    D3d9Staging &staging = h->staging[key];
    bool fresh = staging.addr == 0;
    recomp::d3d::D3d9LevelLockResult prepared = h->level_lock_prepare(request);
    if (prepared.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, prepared.status));
        return;
    }
    if (fresh) {
        if (prepared.total == 0) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        uint32_t stage = heap_alloc(prepared.total, false, 16);
        if (!stage) {
            com_ret(c, E_OUTOFMEMORY);
            return;
        }
        rust::Slice<const uint8_t> bytes = h->level_bytes(face, level);
        if (bytes.size() != prepared.total) {
            heap_free(stage);
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        memcpy(gm_ptr(stage), bytes.data(), prepared.total);
        staging.addr = stage;
        staging.size = prepared.total;
        staging.pitch = prepared.pitch;
        staging.slice_pitch = prepared.slice_pitch;
    }
    recomp::d3d::D3d9LevelLockResult committed = h->level_lock_commit(request);
    if (committed.status.code != recomp::d3d::StatusCode::Ok) {
        if (fresh) {
            heap_free(staging.addr);
            staging.addr = 0;
            staging.size = 0;
            staging.pitch = 0;
            staging.slice_pitch = 0;
        }
        com_ret(c, bridge_result(c, committed.status));
        return;
    }
    if (box_output) {
        wr32(out + 0, prepared.pitch);
        wr32(out + 4, prepared.slice_pitch);
        wr32(out + 8, staging.addr + prepared.offset);
    } else {
        wr32(out + 0, prepared.pitch);
        wr32(out + 4, staging.addr + prepared.offset);
    }
    com_ret(c, D3D_OK9);
}

static void level_unlock_wgpu(X86 *c, ComObj *o, uint32_t face, uint32_t level) {
    uint32_t owner_face = 0, owner_level = 0;
    bool owner_volume = false;
    ComObj *owner = level_owner(o, &owner_face, &owner_level, &owner_volume);
    if (owner && owner != o) {
        face = owner_face;
        level = owner_level;
    }
    if (!owner || !owner->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    D3d9HostResource *h = owner->d3d9_resource.get();
    if (d3d9_guest_rect_owner(owner)) {
        if (!h->guest_texture) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        auto callbacks = guest_memory_callbacks();
        auto status = recomp::d3d::guest_rect_prepare_unlock(
            **h->guest_texture, reinterpret_cast<uintptr_t>(&callbacks), level);
        if (status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, status));
            return;
        }
        if (!d3d9_flush_resource_owner(c, owner))
            return;
        const uint64_t before_gen = h->cpu_texture_snapshot_face_level(0u, level).generation;
        status = recomp::d3d::guest_rect_unlock(**h->guest_texture, *h->value,
                                                reinterpret_cast<uintptr_t>(&callbacks), level);
        if (status.code == recomp::d3d::StatusCode::Ok &&
            h->cpu_texture_snapshot_face_level(0u, level).generation != before_gen)
            h->mark_native_texture_shadow_dirty();
        com_ret(c, bridge_result(c, status));
        return;
    }
    uint64_t key = ((uint64_t)face << 32) | level;
    auto it = h->staging.find(key);
    if (it == h->staging.end() || !it->second.addr) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    rust::Slice<const uint8_t> bytes(gm_ptr(it->second.addr), it->second.size);
    const uint32_t pitch = it->second.pitch;
    const uint32_t slice_pitch = it->second.slice_pitch;
    if (!d3d9_flush_resource_owner(c, owner))
        return;
    recomp::d3d::D3d9BufferUnlockResult result = h->level_unlock(face, level, bytes);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        if (result.closed) {
            heap_free(it->second.addr);
            h->staging.erase(it);
        }
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (result.closed && h->native_shadow_resources &&
        !h->write_native_texture_shadow(owner->id, face, level, pitch, slice_pitch, bytes.data(),
                                        bytes.size()))
        LOGW("d3d9: could not mirror unlocked texture level into native GL shadow id=%u face=%u "
             "level=%u",
             owner->id, face, level);
    if (result.closed) {
        heap_free(it->second.addr);
        h->staging.erase(it);
    }
    com_ret(c, D3D_OK9);
}

// (this, Length, Usage, FVF, Pool, ppVertexBuffer, pSharedHandle)
void Dev_CreateVertexBuffer(X86 *c) {
    create_buffer_wgpu(c, recomp::d3d::D3d9BufferKind::Vertex);
}

// (this, Length, Usage, Format, Pool, ppIndexBuffer, pSharedHandle)
void Dev_CreateIndexBuffer(X86 *c) {
    create_buffer_wgpu(c, recomp::d3d::D3d9BufferKind::Index);
}

// (this, Width, Height, Levels, Usage, Format, Pool, ppTexture, pSharedHandle)
void Dev_CreateTexture(X86 *c) {
    create_texture_wgpu(c, recomp::d3d::D3d9TextureKind::Texture2D);
}

// (this, EdgeLength, Levels, Usage, Format, Pool, ppCubeTexture, pSharedHandle)
void Dev_CreateCubeTexture(X86 *c) {
    create_texture_wgpu(c, recomp::d3d::D3d9TextureKind::Cube);
}

void Dev_CreateVolumeTexture(X86 *c) {
    create_texture_wgpu(c, recomp::d3d::D3d9TextureKind::Volume);
}

static void create_surface_method(X86 *c, uint32_t out_index, uint32_t fmt_index, uint32_t usage) {
    create_surface_wgpu(c, out_index, usage);
}
// (this, Width, Height, Format, MultiSample, MultisampleQuality, Discard,
//  ppSurface, pSharedHandle)
void Dev_CreateDepthStencilSurface(X86 *c) {
    create_surface_method(c, 7, 3, USAGE_DEPTHSTENCIL);
}
// (this, Width, Height, Format, MultiSample, MultisampleQuality, Lockable,
//  ppSurface, pSharedHandle)
void Dev_CreateRenderTarget(X86 *c) {
    create_surface_method(c, 7, 3, USAGE_RENDERTARGET);
}
// (this, Width, Height, Format, Pool, ppSurface, pSharedHandle)
void Dev_CreateOffscreenPlainSurface(X86 *c) {
    create_surface_method(c, 5, 3, 0);
}

static void d3d9_trace_gl_target(ComObj *dev, const char *role, uint32_t index, ComObj *surface) {
    static const bool enabled = [] {
        const char *value = os_getenv("RECOMP_D3D9_GL_TRACE_TARGETS");
        return value && strcmp(value, "1") == 0;
    }();
    static constexpr uint32_t max_records = 65536;
    static std::atomic<uint32_t> records{0};
    if (!enabled || !dev || !dev->d3d9_device)
        return;
    const uint32_t record = records.fetch_add(1, std::memory_order_relaxed);
    if (record >= max_records)
        return;
    if (!surface) {
        LOGW("d3d9: GL target trace role=%s index=%u id=0", role, index);
        return;
    }
    if (surface->d3d9_implicit) {
        const auto desc = surface->d3d9_target_depth ? dev->d3d9_device->depthbuffer_descriptor()
                                                     : dev->d3d9_device->backbuffer_descriptor();
        LOGW("d3d9: GL target trace role=%s index=%u id=%08x implicit=1 depth=%u status=%u "
             "format=%u type=%u usage=%08x pool=%u size=%ux%u msaa=%u/%u",
             role, index, surface->id, unsigned(surface->d3d9_target_depth),
             unsigned(desc.status.code), desc.descriptor.format, desc.descriptor.resource_type,
             desc.descriptor.usage, desc.descriptor.pool, desc.descriptor.width,
             desc.descriptor.height, desc.descriptor.multisample_type,
             desc.descriptor.multisample_quality);
        return;
    }
    if (surface->d3d9_parent) {
        const ComObj *parent = com_get(surface->d3d9_parent);
        if (parent && parent->d3d9_resource) {
            const auto texture = parent->d3d9_resource->texture_descriptor();
            const auto level = parent->d3d9_resource->texture_level_descriptor(surface->d3d9_face,
                                                                               surface->d3d9_level);
            LOGW("d3d9: GL target trace role=%s index=%u id=%08x parent=%08x face=%u level=%u "
                 "volume=%u texture_status=%u format=%u type=%u usage=%08x pool=%u size=%ux%u "
                 "levels=%u level_status=%u level_format=%u level_size=%ux%u",
                 role, index, surface->id, parent->id, surface->d3d9_face, surface->d3d9_level,
                 unsigned(surface->d3d9_volume), unsigned(texture.status.code),
                 texture.descriptor.format, texture.descriptor.resource_type,
                 texture.descriptor.usage, texture.descriptor.pool, texture.descriptor.width,
                 texture.descriptor.height, texture.descriptor.levels, unsigned(level.status.code),
                 level.descriptor.format, level.descriptor.width, level.descriptor.height);
            return;
        }
    }
    if (surface->d3d9_resource) {
        const auto desc = surface->d3d9_resource->surface_descriptor();
        LOGW("d3d9: GL target trace role=%s index=%u id=%08x status=%u format=%u type=%u "
             "usage=%08x pool=%u size=%ux%u msaa=%u/%u",
             role, index, surface->id, unsigned(desc.status.code), desc.descriptor.format,
             desc.descriptor.resource_type, desc.descriptor.usage, desc.descriptor.pool,
             desc.descriptor.width, desc.descriptor.height, desc.descriptor.multisample_type,
             desc.descriptor.multisample_quality);
        return;
    }
    LOGW("d3d9: GL target trace role=%s index=%u id=%08x has no host resource", role, index,
         surface->id);
}

// The device's own back buffer and depth buffer, made on first ask and kept.
// The back buffer lives in its own field. It used to share render_target,
// which SetRenderTarget overwrites, so after the game switched targets the
// "back buffer" was whatever it had last drawn into.
static ComObj *device_backbuffer(ComObj *dev) {
    if (!dev || !dev->d3d9_device)
        return nullptr;
    ComObj *s = com_get(dev->d3d9_backbuffer);
    if (!s) {
        recomp::d3d::D3d9SurfaceDescriptorResult desc = dev->d3d9_device->backbuffer_descriptor();
        if (desc.status.code != recomp::d3d::StatusCode::Ok)
            return nullptr;
        s = com_new(K_D3D9SURFACE);
        if (!s)
            return nullptr;
        s->d3d9_implicit = true;
        s->d3d9_resource = std::make_shared<D3d9HostResource>();
        s->d3d9_target_depth = false;
        s->dev_d3d = dev->id;
        com_internalize(s);
        dev->d3d9_backbuffer = s->id;
        if (dev->d3d9_device)
            dev->d3d9_device->register_implicit_targets(dev->d3d9_backbuffer,
                                                        dev->d3d9_depthbuffer);
    }
    return s;
}

// (this, pSourceSurface, pSourceRect, pDestSurface, pDestRect, Filter): a
// nearest-neighbour copy between 32-bit surfaces, rectangles honoured. This is
// how a game moves an off-screen target onto the back buffer.
void Dev_StretchRect(X86 *c) {
    ComObj *src = com_this(arg(c, 1)), *dst = com_this(arg(c, 3));
    if (!src || !dst || src->kind != K_D3D9SURFACE || dst->kind != K_D3D9SURFACE) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device || src->dev_d3d != dev->id || dst->dev_d3d != dev->id) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9Rect sr{}, dr{};
    bool have_src = arg(c, 2) != 0;
    bool have_dst = arg(c, 4) != 0;
    if ((have_src && !read_guest_rect(arg(c, 2), &sr)) ||
        (have_dst && !read_guest_rect(arg(c, 4), &dr))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (dev->d3d9_device->gl_renderer_enabled()) {
        const bool source_backbuffer = src->d3d9_implicit && !src->d3d9_target_depth;
        const bool destination_backbuffer = dst->d3d9_implicit && !dst->d3d9_target_depth;
        d3d9_gl::D3d9ColorView source_view, destination_view;
        std::string error;
        if ((!source_backbuffer && !d3d9_gl_color_view(src, source_view, error)) ||
            (!destination_backbuffer && !d3d9_gl_color_view(dst, destination_view, error))) {
            com_ret(c, bridge_result(c, recomp::d3d::Status{recomp::d3d::StatusCode::Unsupported,
                                                            rust::String(error.c_str())}));
            return;
        }
        const auto status = dev->d3d9_device->gl_stretch_rect(
            source_view, source_backbuffer, destination_view, destination_backbuffer,
            have_src ? &sr : nullptr, have_dst ? &dr : nullptr, arg(c, 5));
        struct StretchTraceWindow {
            uint32_t first;
            uint32_t count;
        };
        static const StretchTraceWindow trace_window = [] {
            const auto read_setting = [](const char *name, uint32_t fallback) {
                const char *value = os_getenv(name);
                if (!value || !*value)
                    return fallback;
                char *end = nullptr;
                const unsigned long parsed = std::strtoul(value, &end, 10);
                if (*end != '\0' || parsed > 1'000'000ul)
                    return fallback;
                return static_cast<uint32_t>(parsed);
            };
            const char *value = os_getenv("RECOMP_D3D9_GL_TRACE_TARGETS");
            if (!value || strcmp(value, "1") != 0)
                return StretchTraceWindow{0, 0};
            return StretchTraceWindow{
                read_setting("RECOMP_D3D9_GL_STRETCH_RECT_TRACE_START", 0),
                read_setting("RECOMP_D3D9_GL_STRETCH_RECT_TRACE_LIMIT", 128),
            };
        }();
        static std::atomic<uint32_t> traced{0};
        const uint32_t trace_sequence = traced.fetch_add(1, std::memory_order_relaxed);
        if (trace_sequence >= trace_window.first &&
            trace_sequence - trace_window.first < trace_window.count)
            LOGW("d3d9: GL StretchRect trace seq=%u src=%08x %ux%u dst=%08x %ux%u "
                 "src_rect=%d,%d,%d,%d dst_rect=%d,%d,%d,%d filter=%u status=%u",
                 trace_sequence, source_backbuffer ? 0u : source_view.view_id,
                 source_backbuffer ? 0u : source_view.width,
                 source_backbuffer ? 0u : source_view.height,
                 destination_backbuffer ? 0u : destination_view.view_id,
                 destination_backbuffer ? 0u : destination_view.width,
                 destination_backbuffer ? 0u : destination_view.height, have_src ? sr.left : -1,
                 have_src ? sr.top : -1, have_src ? sr.right : -1, have_src ? sr.bottom : -1,
                 have_dst ? dr.left : -1, have_dst ? dr.top : -1, have_dst ? dr.right : -1,
                 have_dst ? dr.bottom : -1, arg(c, 5), unsigned(status.code));
        com_ret(c, bridge_result(c, status));
        return;
    }
    rust::Slice<const recomp::d3d::D3d9Rect> srs(have_src ? &sr : nullptr, have_src ? 1 : 0);
    rust::Slice<const recomp::d3d::D3d9Rect> drs(have_dst ? &dr : nullptr, have_dst ? 1 : 0);
    com_ret(c,
            bridge_result(c, dev->d3d9_device->stretch_rect(d3d9_target_id(src), srs,
                                                            d3d9_target_id(dst), drs, arg(c, 5))));
}

void Dev_UpdateSurface(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *src = com_this(arg(c, 1)), *dst = com_this(arg(c, 3));
    if (!dev || !dev->d3d9_device || !src || !dst || src->kind != K_D3D9SURFACE ||
        dst->kind != K_D3D9SURFACE || src->dev_d3d != dev->id || dst->dev_d3d != dev->id ||
        !src->d3d9_resource || !dst->d3d9_resource ||
        src->d3d9_resource.get() == dst->d3d9_resource.get()) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9Rect sr{};
    bool have_src = arg(c, 2) != 0;
    if (have_src && !read_guest_rect(arg(c, 2), &sr)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    int32_t dx = 0, dy = 0;
    if (arg(c, 4)) {
        if (!gm_valid(arg(c, 4), 8)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        dx = (int32_t)rd32(arg(c, 4));
        dy = (int32_t)rd32(arg(c, 4) + 4);
    }
    rust::Slice<const recomp::d3d::D3d9Rect> sr_slice(have_src ? &sr : nullptr, have_src ? 1 : 0);
    com_ret(c, bridge_result(c, dev->d3d9_device->update_surface(
                                    *src->d3d9_resource, src->d3d9_face, src->d3d9_level, sr_slice,
                                    *dst->d3d9_resource, dst->d3d9_face, dst->d3d9_level, dx, dy)));
}

void Dev_UpdateTexture(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *src = com_this(arg(c, 1)), *dst = com_this(arg(c, 2));
    if (!dev || !dev->d3d9_device || !src || !dst || !src->d3d9_resource || !dst->d3d9_resource ||
        src->dev_d3d != dev->id || dst->dev_d3d != dev->id ||
        src->d3d9_resource.get() == dst->d3d9_resource.get()) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(
                   c, dev->d3d9_device->update_texture(*src->d3d9_resource, *dst->d3d9_resource)));
}

void Dev_GetRenderTargetData(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *src = com_this(arg(c, 1)), *dst = com_this(arg(c, 2));
    if (!dev || !dev->d3d9_device || !src || !dst || src->kind != K_D3D9SURFACE ||
        dst->kind != K_D3D9SURFACE || !dst->d3d9_resource || src->dev_d3d != dev->id ||
        dst->dev_d3d != dev->id) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
#if defined(RECOMP_D3D9_DEKO3D)
    if (dev->d3d9_device->deko_enabled()) {
        d3d9_gl::D3d9ColorView view;
        std::string error;
        const bool backbuffer = src->d3d9_implicit && !src->d3d9_target_depth;
        if (!backbuffer && !d3d9_gl_color_view(src, view, error)) {
            com_ret(c, bridge_result(c, recomp::d3d::Status{recomp::d3d::StatusCode::Unsupported,
                                                            rust::String(error.c_str())}));
            return;
        }
        com_ret(c, bridge_result(c, dev->d3d9_device->deko_get_render_target_data(
                                        backbuffer ? nullptr : &view, *dst->d3d9_resource,
                                        dst->d3d9_face, dst->d3d9_level)));
        return;
    }
#endif
    com_ret(c, bridge_result(c, dev->d3d9_device->get_render_target_data(
                                    d3d9_target_id(src), *dst->d3d9_resource, dst->d3d9_face,
                                    dst->d3d9_level)));
}

void Dev_ColorFill(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *s = com_this(arg(c, 1));
    if (!dev || !dev->d3d9_device || !s || s->kind != K_D3D9SURFACE || s->dev_d3d != dev->id) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9Rect r{};
    bool have = arg(c, 2) != 0;
    if (have && !read_guest_rect(arg(c, 2), &r)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (dev->d3d9_device->gl_renderer_enabled()) {
        const bool backbuffer = s->d3d9_implicit && !s->d3d9_target_depth;
        d3d9_gl::D3d9ColorView view;
        std::string error;
        if (!backbuffer && !d3d9_gl_color_view(s, view, error)) {
            com_ret(c, bridge_result(c, recomp::d3d::Status{recomp::d3d::StatusCode::Unsupported,
                                                            rust::String(error.c_str())}));
            return;
        }
        com_ret(c, bridge_result(c, dev->d3d9_device->gl_color_fill(
                                        view, backbuffer, have ? &r : nullptr, arg(c, 3))));
        return;
    }
    rust::Slice<const recomp::d3d::D3d9Rect> slice(have ? &r : nullptr, have ? 1 : 0);
    com_ret(c, bridge_result(c, dev->d3d9_device->color_fill(d3d9_target_id(s), slice, arg(c, 3))));
}
static ComObj *device_depthbuffer(ComObj *dev) {
    if (!dev || !dev->d3d9_device)
        return nullptr;
    ComObj *s = com_get(dev->d3d9_depthbuffer);
    if (!s) {
        recomp::d3d::D3d9SurfaceDescriptorResult desc = dev->d3d9_device->depthbuffer_descriptor();
        if (desc.status.code != recomp::d3d::StatusCode::Ok)
            return nullptr;
        s = com_new(K_D3D9SURFACE);
        if (!s)
            return nullptr;
        s->d3d9_implicit = true;
        s->d3d9_resource = std::make_shared<D3d9HostResource>();
        s->d3d9_target_depth = true;
        s->dev_d3d = dev->id;
        com_internalize(s);
        dev->d3d9_depthbuffer = s->id;
        if (dev->d3d9_device)
            dev->d3d9_device->register_implicit_targets(dev->d3d9_backbuffer,
                                                        dev->d3d9_depthbuffer);
    }
    return s;
}

static bool implicit_surface_externally_referenced(uint32_t field) {
    ComObj *s = com_get(field);
    return s && s->refs > s->internal_refs;
}

static void device_discard_implicit_surfaces(ComObj *dev) {
    for (uint32_t *field : {&dev->d3d9_backbuffer, &dev->d3d9_depthbuffer}) {
        ComObj *s = com_get(*field);
        *field = 0;
        if (s)
            com_release_internal(s);
    }
    dev->render_target = 0;
    if (dev->d3d9_device)
        dev->d3d9_device->register_implicit_targets(0, 0);
}

// (this, iSwapChain, iBackBuffer, Type, ppBackBuffer)
void Dev_GetBackBuffer(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 4), index = arg(c, 2);
    if (!dev || arg(c, 1) || index >= dev->d3d9_backbuffer_count || arg(c, 3) || !out ||
        !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    // A flip chain shows the buffer presented last, and the runtime presents a
    // single implicit one, so every index of the chain answers with it.
    if (index)
        log_once("d3d9.GetBackBuffer.alias",
                 "d3d9: GetBackBuffer(%u) answers with back buffer 0; the runtime keeps one "
                 "implicit back buffer",
                 index);
    ComObj *s = dev ? device_backbuffer(dev) : nullptr;
    if (!s || !out) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_addref(s);
    uint32_t view_ = com_view(s, IF_D3DSURFACE9);
    if (!view_) {
        com_release(s);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out, view_);
    com_ret(c, D3D_OK9);
}

void Dev_GetDepthStencilSurface(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_out_ptr(out, 0);
    recomp::d3d::ValueResult result = dev->d3d9_device->depth_stencil();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (result.value == 0) {
        com_ret(c, D3DERR_NOTFOUND);
        return;
    }
    ComObj *s = result.value == 0xffffffffu ? device_depthbuffer(dev) : com_get(result.value);
    return_surface_handle(c, s, out);
}

// (this, iRenderTargetIndex, ppRenderTarget). Target 0 resolves to the
// implicit back buffer when none was set; unset additional slots return NULL.
void Dev_GetRenderTarget(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t index = arg(c, 1);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_out_ptr(out, 0);
    recomp::d3d::ValueResult result = dev->d3d9_device->render_target(index);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    ComObj *s =
        result.value == 0 ? (index == 0 ? device_backbuffer(dev) : nullptr) : com_get(result.value);
    return_surface_handle(c, s, out);
}

void Dev_SetRenderTarget(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *s = com_this(arg(c, 2));
    uint32_t index = arg(c, 1);
    if (!dev || !dev->d3d9_device || (arg(c, 2) && (!s || s->kind != K_D3D9SURFACE)) ||
        (s && s->dev_d3d != dev->id) || (index == 0 && !s)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t face = 0, level = 0;
    bool volume = false;
    uint32_t id = 0, resource_id = 0;
    if (s) {
        id = d3d9_target_id(s);
        resource_id = s->d3d9_parent ? s->d3d9_parent : s->id;
        face = s->d3d9_face;
        level = s->d3d9_level;
        volume = s->d3d9_volume;
    }
    if (dev->d3d9_device->gl_renderer_enabled())
        d3d9_trace_gl_target(dev, "color", index, s);
    recomp::d3d::Status status =
        dev->d3d9_device->set_render_target(index, id, face, level, volume, resource_id);
    if (d3d_bridge_ok(status))
        d3d9_refresh_bindings(dev);
    com_ret(c, bridge_result(c, status));
}

void Dev_SetDepthStencilSurface(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *s = com_this(arg(c, 1));
    if (!dev || !dev->d3d9_device || (arg(c, 1) && (!s || s->kind != K_D3D9SURFACE)) ||
        (s && s->dev_d3d != dev->id)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t face = 0, level = 0;
    bool volume = false;
    uint32_t id = 0, resource_id = 0;
    if (s) {
        resource_id = s->d3d9_parent ? s->d3d9_parent : s->id;
        if (s->d3d9_implicit && s->d3d9_target_depth) {
            id = 0xffffffffu;
        } else {
            id = s->id;
            face = s->d3d9_face;
            level = s->d3d9_level;
            volume = s->d3d9_volume;
        }
    }
    if (dev->d3d9_device->gl_renderer_enabled())
        d3d9_trace_gl_target(dev, "depth", 0, s);
    recomp::d3d::Status status =
        dev->d3d9_device->set_depth_stencil(id, face, level, volume, resource_id);
    if (d3d_bridge_ok(status))
        d3d9_refresh_bindings(dev);
    com_ret(c, bridge_result(c, status));
}

// (this, pVertexElements, ppDecl): the element array is kept verbatim, since
// only the eventual renderer can interpret it.
void Dev_CreateVertexDeclaration(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t elems = arg(c, 1), out = arg(c, 2);
    if (!dev || !out) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!dev->d3d9_device || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    std::vector<recomp::d3d::D3d9VertexElement> elements;
    for (uint32_t i = 0; i < 65 && elems; ++i) {
        uint32_t e = elems + i * 8u;
        if (!gm_valid(e, 8)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        recomp::d3d::D3d9VertexElement element{};
        element.stream = rd16(e);
        element.offset = rd16(e + 2);
        element.element_type = gm_ptr(e)[4];
        element.method = gm_ptr(e)[5];
        element.usage = gm_ptr(e)[6];
        element.usage_index = gm_ptr(e)[7];
        elements.push_back(element);
        if (element.stream == 0xff)
            break;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->create_vertex_declaration(
        rust::Slice<const recomp::d3d::D3d9VertexElement>(elements.data(), elements.size()));
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    ComObj *d = d3d9_make_object(dev, K_D3D9DECL, IF_D3DVERTEXDECL9, result.value, out);
    if (!d) {
        dev->d3d9_device->destroy_declaration(result.value);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    dev->d3d9_device->decl_views[result.value] = d->id;
    com_ret(c, D3D_OK9);
}

void Dev_SetVertexDeclaration(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *d = com_this(arg(c, 1));
    if (!dev || !dev->d3d9_device || (arg(c, 1) && (!d || d->kind != K_D3D9DECL)) ||
        (d && d->dev_d3d != dev->id)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status =
        dev->d3d9_device->set_vertex_declaration(d ? d->d3d9_state_handle : 0);
    if (d3d_bridge_ok(status))
        d3d9_bind_slot(dev, 35, d ? d->id : 0);
    com_ret(c, bridge_result(c, status));
}

void Dev_CreateQuery(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t type = arg(c, 1), out = arg(c, 2);
    if (!dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    bool known = type == 4 || type == 5 || type == 6 || (type >= 8 && type <= 19);
    if (!known) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (out && !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (type != 8 && type != 9) {
        log_once("d3d9.create_query.unavailable",
                 "d3d9: CreateQuery type %u not supported by driver; returning D3DERR_NOTAVAILABLE",
                 type);
        com_ret(c, D3DERR_NOTAVAILABLE);
        return;
    }
    const bool gl_backend =
        dev->d3d9_device->gl_renderer_enabled() && !dev->d3d9_device->deko_enabled();
    recomp::d3d::ValueResult result =
        gl_backend ? dev->d3d9_device->gl_create_query(type) : dev->d3d9_device->create_query(type);
    if (!out) {
        if (result.status.code == recomp::d3d::StatusCode::Ok && result.value) {
            if (gl_backend)
                dev->d3d9_device->gl_destroy_query(result.value);
            else
                dev->d3d9_device->destroy_query(result.value);
            com_ret(c, D3D_OK9);
        } else {
            com_ret(c, D3DERR_NOTAVAILABLE);
        }
        return;
    }
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    ComObj *q = com_new(K_D3D9QUERY);
    if (!q) {
        if (gl_backend)
            dev->d3d9_device->gl_destroy_query(result.value);
        else
            dev->d3d9_device->destroy_query(result.value);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    q->dev_d3d = dev->id;
    q->d3d9_query = result.value;
    com_retain_internal(dev);
    q->d3d9_owner_retained = true;
    uint32_t view_ = com_view(q, IF_D3DQUERY9);
    if (!view_) {
        com_release(q);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out, view_);
    com_ret(c, D3D_OK9);
}

// (this, StreamNumber, pStreamData, OffsetInBytes, Stride)
void Dev_SetStreamSource(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *vb = com_this(arg(c, 2));
    uint32_t stream = arg(c, 1);
    if (!dev || !dev->d3d9_device || stream >= 16 || (arg(c, 2) && (!vb || vb->kind != K_D3D9VB)) ||
        (vb && vb->dev_d3d != dev->id)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status =
        dev->d3d9_device->set_stream_source(stream, vb ? vb->id : 0, arg(c, 3), arg(c, 4));
    if (d3d_bridge_ok(status))
        d3d9_bind_slot(dev, 16 + stream, vb ? vb->id : 0);
    com_ret(c, bridge_result(c, status));
}

void d3d9_set_geometry(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        set_eax(c, D3DERR_INVALIDCALL);
        return;
    }
    const uint32_t streams = arg(c, 1), frequencies = arg(c, 2);
    uint32_t next = 3, result = D3D_OK9;
    const auto buffer = [&](uint32_t address, ComKind kind, uint32_t &id) {
        const ComObj *object = com_this(address);
        id = object ? object->id : 0;
        return !address || (object && object->kind == kind && object->dev_d3d == dev->id);
    };
    for (uint32_t stream = 0; stream < 16; ++stream) {
        if (!(streams & 1u << stream))
            continue;
        const uint32_t address = arg(c, next), offset = arg(c, next + 1), stride = arg(c, next + 2);
        next += 3;
        uint32_t id = 0;
        if (buffer(address, K_D3D9VB, id) &&
            d3d_bridge_ok(dev->d3d9_device->set_stream_source(stream, id, offset, stride)))
            d3d9_bind_slot(dev, 16 + stream, id);
        else
            result = D3DERR_INVALIDCALL;
    }
    if (streams & 1u << 16) {
        uint32_t id = 0;
        if (buffer(arg(c, next++), K_D3D9IB, id) &&
            d3d_bridge_ok(dev->d3d9_device->set_indices(id)))
            d3d9_bind_slot(dev, 32, id);
        else
            result = D3DERR_INVALIDCALL;
    }
    for (uint32_t stream = 0; stream < 16; ++stream)
        if ((frequencies & 1u << stream) &&
            !d3d_bridge_ok(dev->d3d9_device->set_stream_freq(stream, arg(c, next++))))
            result = D3DERR_INVALIDCALL;
    set_eax(c, result);
}

void Dev_SetIndices(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *ib = com_this(arg(c, 1));
    if (!dev || !dev->d3d9_device || (arg(c, 1) && (!ib || ib->kind != K_D3D9IB)) ||
        (ib && ib->dev_d3d != dev->id)) {
        log_once(("d3d9.SetIndices:" + std::to_string(arg(c, 1))).c_str(),
                 "d3d9: SetIndices rejected device=%08x id=%08x buffer=%08x id=%08x kind=%u "
                 "owner=%08x",
                 arg(c, 0), dev ? dev->id : 0, arg(c, 1), ib ? ib->id : 0,
                 ib ? static_cast<unsigned>(ib->kind) : 0, ib ? ib->dev_d3d : 0);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->set_indices(ib ? ib->id : 0);
    if (d3d_bridge_ok(status))
        d3d9_bind_slot(dev, 32, ib ? ib->id : 0);
    com_ret(c, bridge_result(c, status));
}

// (this, Stage, pTexture): the texture behind a sampler, for the renderer.
void Dev_SetTexture(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *tex = com_this(arg(c, 2));
    uint32_t stage = arg(c, 1);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    size_t binding_slot = stage;
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    if (stage >= D3DVERTEXTEXTURESAMPLER0 && stage <= D3DVERTEXTEXTURESAMPLER3)
        binding_slot = kD3d9VertexTextureBindingSlot + (stage - D3DVERTEXTEXTURESAMPLER0);
    else
#endif
        if (stage >= 16) {
        if (stage >= D3DDMAPSAMPLER && stage <= D3DVERTEXTEXTURESAMPLER3)
            imports_unsupported(c);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (arg(c, 2)) {
        if (!tex || tex->dev_d3d != dev->id ||
            (tex->kind != K_D3D9TEXTURE && tex->kind != K_D3D9CUBETEXTURE &&
             tex->kind != K_D3D9VOLUMETEXTURE)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
    }
    recomp::d3d::Status status = dev->d3d9_device->set_texture(stage, tex ? tex->id : 0);
    if (d3d_bridge_ok(status))
        d3d9_bind_slot(dev, binding_slot, tex ? tex->id : 0);
    com_ret(c, bridge_result(c, status));
}

static const char *prim_name(uint32_t type) {
    switch (type) {
    case 1:
        return "point list";
    case 2:
        return "line list";
    case 3:
        return "line strip";
    case 4:
        return "triangle list";
    case 5:
        return "triangle strip";
    case 6:
        return "triangle fan";
    default:
        return "unknown primitive";
    }
}

// The first few draws, then (with verbose logging) every 256th: a race makes
// thousands a frame, and writing even one in 256 cost a percent of the frame.
static bool draw_worth_reporting() {
    ++g_draws;
    return g_draws <= 8 || ((g_draws % 256) == 0 && log_level() >= 2);
}

static uint64_t primitive_vertices(uint32_t prim, uint32_t count) {
    uint64_t n = count;
    switch (prim) {
    case 1:
        return n;
    case 2:
        return n * 2;
    case 3:
        return n + 1;
    case 4:
        return n * 3;
    case 5:
    case 6:
        return n + 2;
    default:
        return 0;
    }
}

static uint32_t inline_bytes(uint64_t count, uint32_t stride) {
    if (!stride || count > UINT32_MAX / stride)
        return 0;
    return static_cast<uint32_t>(count) * stride;
}

// Bounded, opt-in CPU validation on real bound draws. This is the same
// preparation path the GL device will use with its BufferGenerationCache.
// Do not change WGPU's status or perform any GL work in this diagnostic.
static void d3d9_validate_gl_geometry(ComObj *dev, const d3d9_gl::BoundDrawRequest &request) {
    static const bool enabled = [] {
        const char *value = os_getenv("RECOMP_D3D9_GL_VALIDATE_GEOMETRY");
        return value && strcmp(value, "1") == 0;
    }();
    static const bool trace_inputs = [] {
        const char *value = os_getenv("RECOMP_D3D9_GL_TRACE_VERTEX_INPUTS");
        return value && strcmp(value, "1") == 0;
    }();
    if (!enabled && !trace_inputs)
        return;
    if (!dev || !dev->d3d9_device)
        return;
    const bool trace_selected =
        trace_inputs && recomp::d3d::d3d9_gl_draw_readback_requested(*dev->d3d9_device->value);
    static d3d9_gl::GeometryDiagnosticBudget budget;
    const auto action = budget.reserve(enabled, trace_selected);
    if (action == d3d9_gl::GeometryDiagnosticAction::skip)
        return;
    if (action == d3d9_gl::GeometryDiagnosticAction::validation_cap) {
        LOGW("d3d9: GL bound geometry diagnostic capped at 64 attempted draws");
        return;
    }
    const bool emit_trace = action == d3d9_gl::GeometryDiagnosticAction::trace;

    dev->d3d9_device->flush_native_state();
    try {
        const auto &device = *dev->d3d9_device;
        d3d9_gl::DrawState raster;
        // Diagnostic only: orientation has no bearing on whether the
        // live state can be represented. Never change WGPU draw behavior.
        const auto raster_result = d3d9_gl::capture_draw_state(device.native_device.draw_view(),
                                                               request.type, true, raster);
        if (raster_result.status != d3d9_gl::RasterStatus::ok)
            LOGW("d3d9: GL raster state rejected status=%u state=%u value=%u",
                 unsigned(raster_result.status), raster_result.state, raster_result.value);
        else
            LOGW("d3d9: GL raster state planned");
        const auto &native_state = device.native_device.state();
        const uint32_t shader = native_state.get_shader(false);
        if (!device.native_shader_state_valid || !shader) {
            LOGW("d3d9: GL bound geometry skipped: no programmable vertex shader");
            return;
        }
        std::vector<uint32_t> code;
        if (!native_state.shader_bytecode(false, code)) {
            LOGW("d3d9: GL bound geometry skipped: vertex shader bytecode unavailable");
            return;
        }
        std::string translation_error;
        const auto *probe = d3d9_gl_probe_native(false, code, translation_error);
        if (!probe) {
            LOGW("d3d9: GL bound geometry skipped: vertex shader translation failed");
            return;
        }
        const auto &translated = *probe;
        const auto lookup = [dev](uint32_t id,
                                  d3d9_gl::BufferSnapshotKind kind) -> const D3d9HostResource * {
            const ComObj *resource = com_get(id);
            if (!resource || resource->dev_d3d != dev->id ||
                (kind == d3d9_gl::BufferSnapshotKind::vertex && resource->kind != K_D3D9VB) ||
                (kind == d3d9_gl::BufferSnapshotKind::index && resource->kind != K_D3D9IB))
                return nullptr;
            return resource->d3d9_resource.get();
        };
        d3d9_gl::BoundGeometry plan;
        const auto result = d3d9_gl::prepare_bound_geometry(
            device.native_device.draw_view(), lookup, request, translated.inputs.data(),
            translated.inputs.size(), nullptr, plan);
        LOGW("d3d9: GL bound geometry %s vs=%u indexed=%u status=%u attributes=%zu count=%u",
             result.status == d3d9_gl::BoundGeometryStatus::ok ? "planned" : "rejected", shader,
             unsigned(request.indexed), unsigned(result.status), plan.shader.vertices.count,
             plan.primitive.count);
        if (emit_trace && result.status == d3d9_gl::BoundGeometryStatus::ok) {
            const auto constants = device.shader_constants_f(false, 0, 14);
            if (constants.status.code == recomp::d3d::StatusCode::Ok &&
                constants.values.size() >= 56) {
                for (uint32_t reg = 0; reg < 14; ++reg) {
                    const size_t offset = size_t(reg) * 4;
                    LOGW("[d3d9-gl-vertex-trace] c%u=%.8g,%.8g,%.8g,%.8g", reg,
                         constants.values[offset], constants.values[offset + 1],
                         constants.values[offset + 2], constants.values[offset + 3]);
                }
            } else {
                LOGW("[d3d9-gl-vertex-trace] vertex constants unavailable status=%u count=%zu",
                     unsigned(constants.status.code), constants.values.size());
            }
            const uint32_t samples = request.indexed ? 0u : std::min(plan.primitive.count, 6u);
            for (size_t attribute_index = 0; attribute_index < plan.shader.vertices.count;
                 ++attribute_index) {
                const auto &attribute = plan.shader.vertices.attributes[attribute_index];
                const auto binding = device.stream_source(attribute.stream);
                const auto *resource =
                    binding.status.code == recomp::d3d::StatusCode::Ok
                        ? lookup(binding.buffer, d3d9_gl::BufferSnapshotKind::vertex)
                        : nullptr;
                LOGW("[d3d9-gl-vertex-trace] attr=%zu reg=%u semantic=%u/%u stream=%u "
                     "buffer=%u offset=%u stride=%u format_size=%u samples=%u",
                     attribute_index, plan.shader.locations[attribute_index], attribute.usage,
                     attribute.usage_index, attribute.stream, binding.buffer,
                     static_cast<uint32_t>(attribute.offset), attribute.stride,
                     attribute.format.size, samples);
                if (!resource || binding.status.code != recomp::d3d::StatusCode::Ok) {
                    LOGW("[d3d9-gl-vertex-trace] attr=%zu source unavailable", attribute_index);
                    continue;
                }
                const auto bytes = resource->buffer_bytes();
                for (uint32_t sample = 0; sample < samples; ++sample) {
                    const uint64_t offset = uint64_t(attribute.offset) +
                                            (uint64_t(request.start) + sample) * attribute.stride;
                    if (offset > bytes.size() || attribute.format.size > bytes.size() - offset ||
                        attribute.format.size > 16) {
                        LOGW("[d3d9-gl-vertex-trace] attr=%zu vertex=%u out of bounds",
                             attribute_index, request.start + sample);
                        continue;
                    }
                    const auto *source = bytes.data() + offset;
                    if (attribute.format.gl_type == 0x1406) {
                        float value[4]{};
                        std::memcpy(value, source, attribute.format.size);
                        LOGW("[d3d9-gl-vertex-trace] attr=%zu vertex=%u value=%.8g,%.8g,%.8g,%.8g",
                             attribute_index, request.start + sample, value[0], value[1], value[2],
                             value[3]);
                    } else {
                        uint32_t words[4]{};
                        std::memcpy(words, source, attribute.format.size);
                        LOGW("[d3d9-gl-vertex-trace] attr=%zu vertex=%u raw=%08x,%08x,%08x,%08x",
                             attribute_index, request.start + sample, words[0], words[1], words[2],
                             words[3]);
                    }
                }
                if (request.indexed)
                    LOGW("[d3d9-gl-vertex-trace] indexed attribute values omitted; index "
                         "range=%u-%u",
                         plan.index.first, plan.index.last);
            }
        }
    } catch (const std::exception &exception) {
        log_once("d3d9.gl-geometry.exception", "d3d9: GL geometry diagnostic exception: %s",
                 exception.what());
    }
}

// (this, PrimitiveType, StartVertex, PrimitiveCount)
void Dev_DrawPrimitive(X86 *c) {
#if defined(_WIN32)
    if (DrawBatchStudy::enabled())
        g_draw_batch_study.reset_run();
#endif
    note_frame_draw();
    FRAME_METRIC_SCOPE(Draw);
    if (draw_worth_reporting())
        LOGW("d3d9: draw %u: %s, %u primitives from vertex %u, from the bound stream", g_draws,
             prim_name(arg(c, 1)), arg(c, 3), arg(c, 2));
    ComObj *dev = this_device9(c);
    uint32_t prim_count = arg(c, 3);
    if (prim_count == 0) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!d3d9_sync_locked_buffers(c, dev))
        return;
    const d3d9_gl::BoundDrawRequest request{arg(c, 1), prim_count, false, arg(c, 2), 0, 0, 0};
    d3d9_validate_gl_geometry(dev, request);
#if defined(_WIN32)
    d3d9_validate_gl_program(dev);
#endif
    const auto lookup = [dev](uint32_t id) -> D3d9HostResource * {
        ComObj *resource = com_get(id);
        if (!resource || resource->dev_d3d != dev->id)
            return nullptr;
        return resource->d3d9_resource.get();
    };
    recomp::d3d::Status status;
    {
        SchedRenderWait release(true);
        status = dev->d3d9_device->gl_renderer_enabled()
                     ? dev->d3d9_device->draw_gl_bound(lookup, request)
                     : dev->d3d9_device->draw_primitive(arg(c, 1), arg(c, 2), prim_count);
    }
    if (status.code == recomp::d3d::StatusCode::Ok)
        d3d9_refresh_bindings(dev);
    dev->d3d9_device->note_draw_status(status.code == recomp::d3d::StatusCode::Ok);
    com_ret(c, bridge_result(c, status));
}

// (this, Type, BaseVertexIndex, MinVertexIndex, NumVertices, startIndex, primCount)
void Dev_DrawIndexedPrimitive(X86 *c) {
    note_frame_draw();
    FRAME_METRIC_SCOPE(Draw);
    if (draw_worth_reporting())
        LOGW("d3d9: draw %u: %s, %u primitives, %u vertices from index %u, indexed", g_draws,
             prim_name(arg(c, 1)), arg(c, 6), arg(c, 4), arg(c, 5));
    ComObj *dev = this_device9(c);
    uint32_t prim_count = arg(c, 6);
    if (prim_count == 0) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!d3d9_sync_locked_buffers(c, dev))
        return;
    const d3d9_gl::BoundDrawRequest request{arg(c, 1),          prim_count, true,     arg(c, 5),
                                            (int32_t)arg(c, 2), arg(c, 3),  arg(c, 4)};
#if defined(_WIN32)
    if (DrawBatchStudy::enabled()) {
        dev->d3d9_device->flush_native_state();
        g_draw_batch_study.draw(dev->d3d9_device->native_device.state().snapshot(), request);
    }
#endif
    d3d9_validate_gl_geometry(dev, request);
#if defined(_WIN32)
    d3d9_validate_gl_program(dev);
#endif
    const auto lookup = [dev](uint32_t id) -> D3d9HostResource * {
        ComObj *resource = com_get(id);
        if (!resource || resource->dev_d3d != dev->id)
            return nullptr;
        return resource->d3d9_resource.get();
    };
    recomp::d3d::Status status;
    {
        SchedRenderWait release(true);
        status =
            dev->d3d9_device->gl_renderer_enabled()
                ? dev->d3d9_device->draw_gl_bound(lookup, request)
                : dev->d3d9_device->draw_indexed_primitive(arg(c, 1), (int32_t)arg(c, 2), arg(c, 3),
                                                           arg(c, 4), arg(c, 5), prim_count);
    }
    dev->d3d9_device->note_draw_status(status.code == recomp::d3d::StatusCode::Ok);
    com_ret(c, bridge_result(c, status));
}

// (this, PrimitiveType, PrimitiveCount, pVertexStreamZeroData, Stride): the
// vertices travel with the call rather than in a buffer, which is how this
// game draws.

void Dev_DrawPrimitiveUP(X86 *c) {
#if defined(_WIN32)
    if (DrawBatchStudy::enabled())
        g_draw_batch_study.reset_run();
#endif
    note_frame_draw();
    FRAME_METRIC_SCOPE(Draw);
    if (draw_worth_reporting()) {
        LOGW("d3d9: draw %u: %s, %u primitives, %u-byte vertices inline at %08x", g_draws,
             prim_name(arg(c, 1)), arg(c, 2), arg(c, 4), arg(c, 3));
    }
    ComObj *dev = this_device9(c);
    uint32_t prim_count = arg(c, 2);
    if (prim_count == 0) {
        com_ret(c, D3D_OK9);
        return;
    }
    uint32_t bytes = inline_bytes(primitive_vertices(arg(c, 1), prim_count), arg(c, 4));
    if (!dev || !bytes || !arg(c, 3) || !gm_valid(arg(c, 3), bytes)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
#if defined(_WIN32)
    d3d9_validate_gl_program(dev);
#endif
    const rust::Slice<const uint8_t> vertex_bytes(gm_ptr(arg(c, 3)), bytes);
    recomp::d3d::Status status;
    if (dev->d3d9_device->gl_renderer_enabled()) {
        const auto lookup = [dev](uint32_t id) -> D3d9HostResource * {
            ComObj *resource = com_get(id);
            if (!resource || resource->dev_d3d != dev->id)
                return nullptr;
            return resource->d3d9_resource.get();
        };
        const d3d9_gl::InlineDrawRequest request{arg(c, 1), prim_count, 0, 0, 0, arg(c, 4), false};
        status = dev->d3d9_device->draw_gl_inline(lookup, request, vertex_bytes,
                                                  rust::Slice<const uint8_t>(nullptr, 0));
        if (dev->d3d9_device->in_scene()) {
            const auto cleared = dev->d3d9_device->set_stream_source(0, 0, 0, 0);
            if (status.code == recomp::d3d::StatusCode::Ok &&
                cleared.code != recomp::d3d::StatusCode::Ok)
                status = cleared;
        }
    } else {
        status =
            dev->d3d9_device->draw_primitive_up(arg(c, 1), prim_count, vertex_bytes, arg(c, 4));
    }
    d3d9_refresh_bindings(dev);
    dev->d3d9_device->note_draw_status(status.code == recomp::d3d::StatusCode::Ok);
    com_ret(c, bridge_result(c, status));
}

// (this, PrimitiveType, MinVertexIndex, NumVertices, PrimitiveCount,
//  pIndexData, IndexDataFormat, pVertexStreamZeroData, Stride)
void Dev_DrawIndexedPrimitiveUP(X86 *c) {
#if defined(_WIN32)
    if (DrawBatchStudy::enabled())
        g_draw_batch_study.reset_run();
#endif
    note_frame_draw();
    FRAME_METRIC_SCOPE(Draw);
    if (draw_worth_reporting())
        LOGW("d3d9: draw %u: %s, %u primitives, %u vertices of %u bytes inline at %08x, "
             "indices at %08x",
             g_draws, prim_name(arg(c, 1)), arg(c, 4), arg(c, 3), arg(c, 8), arg(c, 7), arg(c, 5));
    ComObj *dev = this_device9(c);
    uint32_t prim_count = arg(c, 4);
    if (prim_count == 0) {
        com_ret(c, D3D_OK9);
        return;
    }
    uint32_t isize = arg(c, 6) == D3DFMT_INDEX32 ? 4 : 2;
    uint32_t ibytes = inline_bytes(primitive_vertices(arg(c, 1), prim_count), isize);
    uint32_t vbytes = inline_bytes(static_cast<uint64_t>(arg(c, 2)) + arg(c, 3), arg(c, 8));
    if (!dev || (arg(c, 6) != D3DFMT_INDEX16 && arg(c, 6) != D3DFMT_INDEX32) || !ibytes ||
        !vbytes || !arg(c, 5) || !arg(c, 7) || !gm_valid(arg(c, 5), ibytes) ||
        !gm_valid(arg(c, 7), vbytes)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
#if defined(_WIN32)
    d3d9_validate_gl_program(dev);
#endif
    const rust::Slice<const uint8_t> index_bytes(gm_ptr(arg(c, 5)), ibytes);
    const rust::Slice<const uint8_t> vertex_bytes(gm_ptr(arg(c, 7)), vbytes);
    recomp::d3d::Status status;
    if (dev->d3d9_device->gl_renderer_enabled()) {
        const auto lookup = [dev](uint32_t id) -> D3d9HostResource * {
            ComObj *resource = com_get(id);
            if (!resource || resource->dev_d3d != dev->id)
                return nullptr;
            return resource->d3d9_resource.get();
        };
        const d3d9_gl::InlineDrawRequest request{arg(c, 1), arg(c, 4), arg(c, 2), arg(c, 3),
                                                 arg(c, 6), arg(c, 8), true};
        status = dev->d3d9_device->draw_gl_inline(lookup, request, vertex_bytes, index_bytes);
        if (dev->d3d9_device->in_scene()) {
            const auto stream_cleared = dev->d3d9_device->set_stream_source(0, 0, 0, 0);
            const auto index_cleared = dev->d3d9_device->set_indices(0);
            if (status.code == recomp::d3d::StatusCode::Ok) {
                if (stream_cleared.code != recomp::d3d::StatusCode::Ok)
                    status = stream_cleared;
                else if (index_cleared.code != recomp::d3d::StatusCode::Ok)
                    status = index_cleared;
            }
        }
    } else {
        status = dev->d3d9_device->draw_indexed_primitive_up(arg(c, 1), arg(c, 2), arg(c, 3),
                                                             prim_count, index_bytes, arg(c, 6),
                                                             vertex_bytes, arg(c, 8));
    }
    d3d9_refresh_bindings(dev);
    dev->d3d9_device->note_draw_status(status.code == recomp::d3d::StatusCode::Ok);
    com_ret(c, bridge_result(c, status));
}

// ---------------------------------------------------------------------------
// The resource interfaces themselves
// ---------------------------------------------------------------------------

static void resource_type_wgpu(X86 *c, ComObj *o) {
    if (!o || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result = o->d3d9_resource->resource_type();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    com_ret(c, result.value);
}

void Res_GetType(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (o && o->d3d9_implicit) {
        com_ret(c, 1);
        return;
    }
    resource_type_wgpu(c, o);
}

void Buf_GetType(X86 *c) {
    Res_GetType(c);
}

static const uint8_t kIidUnknown9[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0, 0, 0, 0, 0, 0, 0x46};

static void resource_container(X86 *c) {
    ComObj *s = com_this_arg(c);
    uint32_t riid = arg(c, 1), out = arg(c, 2);
    if (!s || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_out_ptr(out, 0);
    ComObj *target = s->d3d9_parent ? com_get(s->d3d9_parent) : com_get(s->dev_d3d);
    if (!target) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!riid || !gm_valid(riid, 16)) {
        com_ret(c, E_POINTER);
        return;
    }
    ComIface want = com_iface_for_iid(riid);
    if (want == IF_NONE) {
        if (memcmp(gm_ptr(riid), kIidUnknown9, 16) != 0) {
            com_ret(c, E_NOINTERFACE);
            return;
        }
        if (!target->identity) {
            com_ret(c, E_NOINTERFACE);
            return;
        }
        com_addref(target);
        com_out_ptr(out, target->identity);
        com_ret(c, D3D_OK9);
        return;
    }
    if (!com_iface_binds(want, target->kind)) {
        com_ret(c, E_NOINTERFACE);
        return;
    }
    uint32_t view = com_view(target, want);
    if (!view) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_addref(target);
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

// (this, riid, ppContainer): the texture a level or face belongs to, or the
// device when the surface stands alone.
void Surf_GetContainer(X86 *c) {
    resource_container(c);
}

void Res_GetDevice(X86 *c) {
    ComObj *o = com_this_arg(c);
    uint32_t out = arg(c, 1);
    if (!o || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!o->d3d9_resource && !o->d3d9_implicit && !o->dev_d3d) {
        imports_unsupported(c);
        return;
    }
    ComObj *dev = com_get(o->dev_d3d);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t view = com_view(dev, IF_D3DDEVICE9);
    if (!view) {
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_addref(dev);
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

void Buf_GetDevice(X86 *c) {
    Res_GetDevice(c);
}

static uint32_t private_view_key(ComObj *o) {
    if (!o || !o->d3d9_parent)
        return 0;
    uint32_t key = 0x80000000u | ((o->d3d9_face & 0x1fu) << 8) | (o->d3d9_level & 0xffu);
    if (o->d3d9_volume)
        key |= 0x40000000u;
    return key;
}

static void resource_set_private_data(X86 *c) {
    ComObj *o = com_this_arg(c);
    uint32_t guid = arg(c, 1), data = arg(c, 2), size = arg(c, 3), flags = arg(c, 4);
    if (!o || !o->d3d9_resource || !guid || !gm_valid(guid, 16) ||
        (size && (!data || !gm_valid(data, size))) || (flags & ~1u)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (flags) {
        LOGW("d3d9: IUnknown private data is not implemented");
        imports_unsupported(c);
        return;
    }
    rust::Slice<const uint8_t> g(gm_ptr(guid), 16);
    rust::Slice<const uint8_t> d(data ? gm_ptr(data) : nullptr, size);
    recomp::d3d::Status status =
        o->d3d9_resource->set_private_data(private_view_key(o), g, d, flags);
    com_ret(c, status.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, status));
}

static void resource_get_private_data(X86 *c) {
    ComObj *o = com_this_arg(c);
    uint32_t guid = arg(c, 1), data = arg(c, 2), size_addr = arg(c, 3);
    if (!o || !o->d3d9_resource || !guid || !gm_valid(guid, 16) || !size_addr ||
        !gm_valid(size_addr, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t have = rd32(size_addr);
    if (data && have && !gm_valid(data, have)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    rust::Slice<const uint8_t> g(gm_ptr(guid), 16);
    recomp::d3d::D3d9PrivateDataResult result =
        o->d3d9_resource->get_private_data(private_view_key(o), g);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (!result.found) {
        com_ret(c, D3DERR_NOTFOUND);
        return;
    }
    uint32_t need = (uint32_t)result.data.size();
    if (!data) {
        wr32(size_addr, need);
        com_ret(c, D3D_OK9);
        return;
    }
    if (have < need) {
        wr32(size_addr, need);
        com_ret(c, D3DERR_MOREDATA);
        return;
    }
    if (need) {
        if (!gm_valid(data, need)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        memcpy(gm_ptr(data), result.data.data(), need);
    }
    wr32(size_addr, need);
    com_ret(c, D3D_OK9);
}

static void resource_free_private_data(X86 *c) {
    ComObj *o = com_this_arg(c);
    uint32_t guid = arg(c, 1);
    if (!o || !o->d3d9_resource || !guid || !gm_valid(guid, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    rust::Slice<const uint8_t> g(gm_ptr(guid), 16);
    recomp::d3d::Status status = o->d3d9_resource->free_private_data(private_view_key(o), g);
    if (status.code == recomp::d3d::StatusCode::Ok)
        com_ret(c, D3D_OK9);
    else if (status.code == recomp::d3d::StatusCode::InvalidArgument)
        com_ret(c, D3DERR_NOTFOUND);
    else
        com_ret(c, bridge_result(c, status));
}

static void resource_set_priority(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result = o->d3d9_resource->set_priority(arg(c, 1));
    com_ret(c, result.status.code == recomp::d3d::StatusCode::Ok ? result.value
                                                                 : bridge_result(c, result.status));
}

static void resource_get_priority(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result = o->d3d9_resource->priority();
    com_ret(c, result.status.code == recomp::d3d::StatusCode::Ok ? result.value
                                                                 : bridge_result(c, result.status));
}

static void resource_set_lod(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result = o->d3d9_resource->set_lod(arg(c, 1));
    com_ret(c, result.status.code == recomp::d3d::StatusCode::Ok ? result.value
                                                                 : bridge_result(c, result.status));
}

static void resource_get_lod(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result = o->d3d9_resource->lod();
    com_ret(c, result.status.code == recomp::d3d::StatusCode::Ok ? result.value
                                                                 : bridge_result(c, result.status));
}

static void resource_preload(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    if (!d3d9_flush_resource_owner(c, o))
        return;
    recomp::d3d::Status status = o->d3d9_resource->preload();
    if (status.code != recomp::d3d::StatusCode::Ok) {
        std::string message(status.message.data(), status.message.size());
        LOGW("d3d9: PreLoad: %s", message.c_str());
        com_ret(c, bridge_result(c, status));
        return;
    }
    com_ret(c, D3D_OK9);
}

static void buffer_lock_wgpu(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || (o->kind != K_D3D9VB && o->kind != K_D3D9IB) || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    auto &resource = *o->d3d9_resource;
    if (auto *device = d3d9_gl_device_for_resource(o)) {
        if (!resource.native_shadow_resources || !resource.native_buffer_view(o->id)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        auto callbacks = guest_memory_callbacks();
        const bool was_writable = resource.native_guest_buffer.sync_pending();
        auto result = resource.native_guest_buffer.lock(
            *resource.native_shadow_resources, o->id, device->native_buffer_budget,
            d3d9_native_guest_memory(callbacks), arg(c, 1), arg(c, 2), arg(c, 4), arg(c, 3));
        d3d9_note_native_buffer_lock(was_writable, resource.native_guest_buffer.sync_pending());
        com_ret(c, d3d9_native_guest_buffer_hresult(result.status));
        return;
    }
    if (!resource.guest_buffer) {
        imports_unsupported(c);
        return;
    }
    auto callbacks = guest_memory_callbacks();
    auto status = recomp::d3d::guest_buffer_lock(
        **resource.guest_buffer, d3d9_buffer_budget(), *resource.value,
        reinterpret_cast<uintptr_t>(&callbacks), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4));
    if (status.code == recomp::d3d::StatusCode::Ok && resource.native_shadow_resources) {
        d3d9_gl::NativeResourceDescriptor descriptor;
        const uint32_t lock_pointer = arg(c, 3) && gm_valid(arg(c, 3), 4) ? rd32(arg(c, 3)) : 0;
        const bool has_descriptor =
            resource.native_shadow_resources->descriptor(o->id, descriptor) &&
            (descriptor.kind == d3d9_gl::NativeResourceKind::vertex_buffer ||
             descriptor.kind == d3d9_gl::NativeResourceKind::index_buffer) &&
            descriptor.byte_size > 0 && descriptor.byte_size <= UINT32_MAX;
        const uint32_t size = has_descriptor ? static_cast<uint32_t>(descriptor.byte_size) : 0;
        const uint32_t offset = arg(c, 1);
        const bool valid_base =
            has_descriptor && lock_pointer >= offset && gm_valid(lock_pointer - offset, size);
        resource.native_buffer_guest_base = valid_base ? lock_pointer - offset : 0;
        resource.native_buffer_guest_size = valid_base ? size : 0;
        resource.native_buffer_guest_base_valid = valid_base;
        resource.native_buffer_lock_writable |= (arg(c, 4) & D3D9_LOCK_READONLY) == 0;
    }
    com_ret(c, bridge_result(c, status));
}

static void buffer_unlock_wgpu(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (!o || (o->kind != K_D3D9VB && o->kind != K_D3D9IB) || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    auto &resource = *o->d3d9_resource;
    if (auto *device = d3d9_gl_device_for_resource(o)) {
        if (!resource.native_shadow_resources) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        auto callbacks = guest_memory_callbacks();
        const bool was_writable = resource.native_guest_buffer.sync_pending();
        const auto status = resource.native_guest_buffer.unlock(
            *resource.native_shadow_resources, o->id, device->native_buffer_budget,
            d3d9_native_guest_memory(callbacks));
        d3d9_note_native_buffer_lock(was_writable, resource.native_guest_buffer.sync_pending());
        if (status == d3d9_gl::NativeGuestBufferStatus::ok)
            resource.mark_native_buffer_shadow_clean(o->id);
        else
            resource.mark_native_buffer_shadow_dirty();
        com_ret(c, d3d9_native_guest_buffer_hresult(status));
        return;
    }
    if (!resource.guest_buffer) {
        imports_unsupported(c);
        return;
    }
    auto callbacks = guest_memory_callbacks();
    std::vector<uint8_t> native_buffer_bytes;
    const bool native_buffer_write = resource.native_buffer_lock_writable;
    bool native_buffer_copy_valid = false;
    if (native_buffer_write && resource.native_buffer_guest_base_valid &&
        resource.native_buffer_guest_size &&
        gm_valid(resource.native_buffer_guest_base, resource.native_buffer_guest_size)) {
        try {
            const uint8_t *begin = gm_ptr(resource.native_buffer_guest_base);
            native_buffer_bytes.assign(begin, begin + resource.native_buffer_guest_size);
            native_buffer_copy_valid = true;
        } catch (const std::bad_alloc &) {
            LOGW("d3d9: native GL buffer shadow staging allocation failed for resource %u", o->id);
        }
    }
    auto status =
        recomp::d3d::guest_buffer_unlock(**resource.guest_buffer, d3d9_buffer_budget(),
                                         *resource.value, reinterpret_cast<uintptr_t>(&callbacks));
    if (status.code == recomp::d3d::StatusCode::Ok) {
        if (native_buffer_write &&
            (!native_buffer_copy_valid ||
             !resource.write_native_buffer_shadow(o->id, native_buffer_bytes.data(),
                                                  native_buffer_bytes.size())))
            resource.mark_native_buffer_shadow_dirty();
        resource.native_buffer_guest_base = 0;
        resource.native_buffer_guest_size = 0;
        resource.native_buffer_guest_base_valid = false;
        resource.native_buffer_lock_writable = false;
    } else {
        resource.mark_native_buffer_shadow_dirty();
        resource.native_buffer_guest_base = 0;
        resource.native_buffer_guest_size = 0;
        resource.native_buffer_guest_base_valid = false;
        resource.native_buffer_lock_writable = false;
    }
    com_ret(c, bridge_result(c, status));
}

static ComObj *d3d9_buffer(uint32_t address) {
    ComObj *o = com_this(address);
    return o && (o->kind == K_D3D9VB || o->kind == K_D3D9IB) && o->d3d9_resource ? o : nullptr;
}

uint32_t d3d9_buffer_id(uint32_t address) {
    const ComObj *o = d3d9_buffer(address);
    return o ? o->id : 0;
}

bool d3d9_buffer_last_reference(uint32_t address) {
    const ComObj *o = d3d9_buffer(address);
    return o && o->guest_refs == 1;
}

uint32_t d3d9_shadow_buffer_size(uint32_t address) {
    ComObj *o = d3d9_buffer(address);
    d3d9_gl::NativeResourceDescriptor descriptor;
    if (!o || !d3d9_gl_device_for_resource(o) || !o->d3d9_resource->native_shadow_resources ||
        !o->d3d9_resource->native_shadow_resources->descriptor(o->id, descriptor) ||
        descriptor.byte_size > UINT32_MAX)
        return 0;
    return uint32_t(descriptor.byte_size);
}

void d3d9_replace_buffer(X86 *c) {
    ComObj *o = d3d9_buffer(arg(c, 0));
    const uint32_t id = arg(c, 1), offset = arg(c, 3), size = arg(c, 4);
    const uint32_t from = arg(c, 2) + offset;
    set_eax(c, D3DERR_INVALIDCALL);
    if (!o || o->id != id || !gm_fits(from, size))
        return;
    auto &resource = *o->d3d9_resource;
    auto *shadow = resource.native_shadow_resources;
    auto current = shadow ? shadow->buffer_snapshot(id) : d3d9_gl::NativeResourceSnapshot{};
    if (!current || !current.bytes || offset > current.bytes->size() ||
        size > current.bytes->size() - offset)
        return;
    const uint8_t *bytes = gm_ptr(from);
    const bool same = std::memcmp(current.bytes->data() + offset, bytes, size) == 0;
    current = {};
    if (!same && !shadow->update_buffer(id, offset, bytes, size)) {
        resource.mark_native_buffer_shadow_dirty();
        return;
    }
    resource.mark_native_buffer_shadow_clean(id);
    set_eax(c, D3D_OK9);
}

void VB_Lock(X86 *c) {
    buffer_lock_wgpu(c);
}
void IB_Lock(X86 *c) {
    buffer_lock_wgpu(c);
}
void Buf_Unlock(X86 *c) {
    buffer_unlock_wgpu(c);
}
// D3DVERTEXBUFFER_DESC / D3DINDEXBUFFER_DESC: Format, Type, Usage, Pool, Size.
void Buf_GetDesc(X86 *c) {
    ComObj *o = com_this_arg(c);
    uint32_t d = arg(c, 1);
    if (!o || (o->kind != K_D3D9VB && o->kind != K_D3D9IB) || !o->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    auto callbacks = guest_memory_callbacks();
    auto status = recomp::d3d::guest_buffer_descriptor(
        *o->d3d9_resource->value, reinterpret_cast<uintptr_t>(&callbacks), d, o->kind == K_D3D9VB);
    com_ret(c, bridge_result(c, status));
}

// D3DLOCKED_RECT is { INT Pitch; void *pBits; }.
void Surf_LockRect(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (o && o->d3d9_implicit) {
        imports_unsupported(c);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    level_lock_wgpu(c, o, 0, 0, false, arg(c, 2), 0, arg(c, 3), arg(c, 1), false);
}
void Surf_UnlockRect(X86 *c) {
    ComObj *o = com_this_arg(c);
    if (o && o->d3d9_implicit) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    level_unlock_wgpu(c, o, 0, 0);
}
// D3DSURFACE_DESC: Format, Type, Usage, Pool, MultiSampleType, Quality,
// Width, Height.
void Surf_GetDesc(X86 *c) {
    ComObj *s = com_this_arg(c);
    uint32_t d = arg(c, 1);
    if (s && s->d3d9_implicit) {
        ComObj *dev = com_get(s->dev_d3d);
        if (!dev || !dev->d3d9_device || !d || !gm_valid(d, 32)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        recomp::d3d::D3d9SurfaceDescriptorResult result =
            s->d3d9_target_depth ? dev->d3d9_device->depthbuffer_descriptor()
                                 : dev->d3d9_device->backbuffer_descriptor();
        if (result.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, result.status));
            return;
        }
        memset(gm_ptr(d), 0, 32);
        wr32(d + 0, result.descriptor.format);
        wr32(d + 4, result.descriptor.resource_type);
        wr32(d + 8, result.descriptor.usage);
        wr32(d + 12, result.descriptor.pool);
        wr32(d + 24, result.descriptor.width);
        wr32(d + 28, result.descriptor.height);
        com_ret(c, D3D_OK9);
        return;
    }
    ComObj *owner = s && s->d3d9_parent ? com_get(s->d3d9_parent) : s;
    if (s && s->d3d9_resource && d3d9_guest_rect_owner(owner) && owner->d3d9_resource) {
        auto callbacks = guest_memory_callbacks();
        auto status = recomp::d3d::guest_surface_desc(
            *owner->d3d9_resource->value, reinterpret_cast<uintptr_t>(&callbacks), d,
            s->d3d9_parent ? s->d3d9_level : 0, owner->kind == K_D3D9TEXTURE);
        com_ret(c, bridge_result(c, status));
        return;
    }
    if (!s || !s->d3d9_resource || !d || !gm_valid(d, 32)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (s->d3d9_parent) {
        ComObj *parent = com_get(s->d3d9_parent);
        if (!parent || !parent->d3d9_resource) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
        recomp::d3d::D3d9TextureDescriptorResult td = parent->d3d9_resource->texture_descriptor();
        recomp::d3d::D3d9LevelDescriptorResult ld =
            parent->d3d9_resource->texture_level_descriptor(s->d3d9_face, s->d3d9_level);
        if (td.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, td.status));
            return;
        }
        if (ld.status.code != recomp::d3d::StatusCode::Ok) {
            com_ret(c, bridge_result(c, ld.status));
            return;
        }
        memset(gm_ptr(d), 0, 32);
        wr32(d + 0, ld.descriptor.format);
        wr32(d + 4, td.descriptor.resource_type);
        wr32(d + 8, td.descriptor.usage);
        wr32(d + 12, td.descriptor.pool);
        wr32(d + 24, ld.descriptor.width);
        wr32(d + 28, ld.descriptor.height);
        com_ret(c, D3D_OK9);
        return;
    }
    recomp::d3d::D3d9SurfaceDescriptorResult result = s->d3d9_resource->surface_descriptor();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    memset(gm_ptr(d), 0, 32);
    wr32(d + 0, result.descriptor.format);
    wr32(d + 4, result.descriptor.resource_type);
    wr32(d + 8, result.descriptor.usage);
    wr32(d + 12, result.descriptor.pool);
    wr32(d + 16, result.descriptor.multisample_type);
    wr32(d + 20, result.descriptor.multisample_quality);
    wr32(d + 24, result.descriptor.width);
    wr32(d + 28, result.descriptor.height);
    com_ret(c, D3D_OK9);
}

// (this, FaceType, Level, ppCubeMapSurface). A face is a view into the
// texture, so handing one out references the texture too: the game takes
// face zero, releases the cube, and goes on using it for the other five.
void Tex_GetCubeMapSurface(X86 *c) {
    ComObj *tex = com_this_arg(c);
    uint32_t out = arg(c, 3);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *s = com_level_view(tex, arg(c, 1), arg(c, 2), false);
    if (!s) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t view = com_view(s, IF_D3DSURFACE9);
    if (!view) {
        com_release(s);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

// Returns a count, not an HRESULT. The stub returned zero, which told the
// game its textures had no levels at all.
// (this, FaceType, Level, pLockedRect, pRect, Flags)
void Tex_LockRectCube(X86 *c) {
    level_lock_wgpu(c, com_this_arg(c), arg(c, 1), arg(c, 2), false, arg(c, 4), 0, arg(c, 5),
                    arg(c, 3), false);
}
// (this, FaceType, Level)
void Tex_UnlockRectCube(X86 *c) {
    level_unlock_wgpu(c, com_this_arg(c), arg(c, 1), arg(c, 2));
}

void Tex_GetLevelCount(X86 *c) {
    ComObj *tex = com_this_arg(c);
    if (!tex || !tex->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::D3d9TextureDescriptorResult result = tex->d3d9_resource->texture_descriptor();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    com_ret(c, result.descriptor.levels);
}

// (this, Level, pDesc): the same D3DSURFACE_DESC a surface describes itself
// with, for the level the texture was created at.
void Tex_GetLevelDesc(X86 *c) {
    ComObj *tex = com_this_arg(c);
    uint32_t d = arg(c, 2);
    if (tex && tex->kind == K_D3D9TEXTURE && tex->d3d9_resource) {
        auto callbacks = guest_memory_callbacks();
        auto status = recomp::d3d::guest_surface_desc(*tex->d3d9_resource->value,
                                                      reinterpret_cast<uintptr_t>(&callbacks), d,
                                                      arg(c, 1), true);
        com_ret(c, bridge_result(c, status));
        return;
    }
    if (!tex || !tex->d3d9_resource || !d || !gm_valid(d, 32)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9TextureDescriptorResult td = tex->d3d9_resource->texture_descriptor();
    recomp::d3d::D3d9LevelDescriptorResult ld =
        tex->d3d9_resource->texture_level_descriptor(0, arg(c, 1));
    if (td.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, td.status));
        return;
    }
    if (ld.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, ld.status));
        return;
    }
    memset(gm_ptr(d), 0, 32);
    wr32(d + 0, ld.descriptor.format);
    wr32(d + 4, td.descriptor.resource_type);
    wr32(d + 8, td.descriptor.usage);
    wr32(d + 12, td.descriptor.pool);
    wr32(d + 24, ld.descriptor.width);
    wr32(d + 28, ld.descriptor.height);
    com_ret(c, D3D_OK9);
}

void Tex_GetSurfaceLevel(X86 *c) {
    ComObj *tex = com_this_arg(c);
    uint32_t out = arg(c, 2);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *s = com_level_view(tex, 0, arg(c, 1), false);
    if (!s) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t view = com_view(s, IF_D3DSURFACE9);
    if (!view) {
        com_release(s);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}
void Tex_LockRect(X86 *c) {
    level_lock_wgpu(c, com_this_arg(c), 0, arg(c, 1), false, arg(c, 3), 0, arg(c, 4), arg(c, 2),
                    false);
}
void Tex_UnlockRect(X86 *c) {
    level_unlock_wgpu(c, com_this_arg(c), 0, arg(c, 1));
}

static ComObj *d3d9_texture_2d(uint32_t address) {
    ComObj *o = com_this(address);
    return o && o->kind == K_D3D9TEXTURE && o->d3d9_resource ? o : nullptr;
}

uint32_t d3d9_texture_id(uint32_t address) {
    const ComObj *o = d3d9_texture_2d(address);
    return o ? o->id : 0;
}

bool d3d9_texture_level(uint32_t address, D3d9Level *level) {
    SchedBaton baton;
    ComObj *o = d3d9_texture_2d(address);
    if (!o || !d3d9_guest_rect_owner(o))
        return false;
    const auto texture = o->d3d9_resource->texture_descriptor();
    if (texture.status.code != recomp::d3d::StatusCode::Ok)
        return false;
    uint32_t texel = 0;
    switch (texture.descriptor.format) {
    case 28: // A8
    case 50: // L8
        texel = 1;
        break;
    case 23: // R5G6B5
    case 25: // A1R5G5B5
    case 26: // A4R4G4B4
    case 51: // A8L8
        texel = 2;
        break;
    case 21:  // A8R8G8B8
    case 22:  // X8R8G8B8
    case 114: // R32F
        texel = 4;
        break;
    case 113: // A16B16G16R16F
        texel = 8;
        break;
    case 116: // A32B32G32R32F
        texel = 16;
        break;
    default:
        return false;
    }
    *level = {o->id, texture.descriptor.width, texture.descriptor.height, texel};
    return true;
}

uint32_t d3d9_surface_id(uint32_t address) {
    if (!address || !gm_valid(address, COM_VIEW_SIZE) || rd32(address + COM_OFF_magic) != COM_MAGIC)
        return 0;
    const ComObj *s = com_get(rd32(address + COM_OFF_obj));
    return s && s->kind == K_D3D9SURFACE ? s->id : 0;
}

bool d3d9_surface_size(uint32_t address, uint32_t *width, uint32_t *height) {
    SchedBaton baton;
    ComObj *s = com_this(address);
    if (!s || s->kind != K_D3D9SURFACE)
        return false;
    if (s->d3d9_implicit) {
        ComObj *dev = com_get(s->dev_d3d);
        if (!dev || !dev->d3d9_device || s->d3d9_target_depth)
            return false;
        const auto result = dev->d3d9_device->backbuffer_descriptor();
        *width = result.descriptor.width;
        *height = result.descriptor.height;
        return result.status.code == recomp::d3d::StatusCode::Ok && *width && *height;
    }
    ComObj *owner = s->d3d9_parent ? com_get(s->d3d9_parent) : nullptr;
    if (!owner || !owner->d3d9_resource || s->d3d9_volume)
        return false;
    const auto level = owner->d3d9_resource->texture_level_descriptor(s->d3d9_face, s->d3d9_level);
    *width = level.descriptor.width;
    *height = level.descriptor.height;
    return level.status.code == recomp::d3d::StatusCode::Ok && *width && *height;
}

void d3d9_replace_rect(X86 *c) {
    SchedBaton baton;
    const uint32_t texture = arg(c, 0), id = arg(c, 1), block = arg(c, 2), row = arg(c, 7);
    const uint32_t rect[] = {arg(c, 3), arg(c, 4), arg(c, 5), arg(c, 6)};
    const uint32_t rows = rect[3] - rect[1], out = block + 32, box = block + 40;
    set_eax(c, D3DERR_INVALIDCALL);
    if (d3d9_texture_id(texture) != id || !gm_fits(block, kRectBlockHeader + rows * row))
        return;
    const auto call = [&](void (*method)(X86 *), std::initializer_list<uint32_t> args) {
        const uint32_t esp = c->r[R_ESP];
        uint32_t to = block;
        for (uint32_t value : args)
            wr32(to += 4, value);
        c->r[R_ESP] = block;
        method(c);
        c->r[R_ESP] = esp;
        return c->r[R_EAX] == D3D_OK9;
    };
    for (uint32_t n = 0; n < 4; ++n)
        wr32(box + n * 4, rect[n]);
    if (!call(Tex_LockRect, {texture, 0, out, box, 0}))
        return;
    const uint32_t pitch = rd32(out), bits = rd32(out + 4);
    for (uint32_t n = 0; n < rows; ++n)
        std::memcpy(gm_ptr(bits + n * pitch), gm_ptr(block + kRectBlockHeader + n * row), row);
    call(Tex_UnlockRect, {texture, 0});
}

static void autogen_set_filter(X86 *c) {
    ComObj *tex = com_this_arg(c);
    if (!tex || !tex->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::Status status = tex->d3d9_resource->set_autogen_filter(arg(c, 1));
    com_ret(c, status.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, status));
}

static void autogen_get_filter(X86 *c) {
    ComObj *tex = com_this_arg(c);
    if (!tex || !tex->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result = tex->d3d9_resource->autogen_filter();
    com_ret(c, result.status.code == recomp::d3d::StatusCode::Ok ? result.value
                                                                 : bridge_result(c, result.status));
}

static void autogen_generate(X86 *c) {
    ComObj *tex = com_this_arg(c);
    if (!tex || !tex->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    if (!d3d9_flush_resource_owner(c, tex))
        return;
    recomp::d3d::Status status = tex->d3d9_resource->generate_mips();
    if (status.code != recomp::d3d::StatusCode::Ok) {
        std::string message(status.message.data(), status.message.size());
        LOGW("d3d9: GenerateMipSubLevels: %s", message.c_str());
    }
}

static bool read_dirty_rect(uint32_t rect, recomp::d3d::D3d9LockRect *out) {
    if (!rect)
        return true;
    if (!gm_valid(rect, 16))
        return false;
    out->left = (int32_t)rd32(rect + 0);
    out->top = (int32_t)rd32(rect + 4);
    out->right = (int32_t)rd32(rect + 8);
    out->bottom = (int32_t)rd32(rect + 12);
    return true;
}

static bool read_dirty_box(uint32_t box, recomp::d3d::D3d9LockBox *out) {
    if (!box)
        return true;
    if (!gm_valid(box, 24))
        return false;
    out->left = rd32(box + 0);
    out->top = rd32(box + 4);
    out->right = rd32(box + 8);
    out->bottom = rd32(box + 12);
    out->front = rd32(box + 16);
    out->back = rd32(box + 20);
    return true;
}

void Tex_AddDirtyRect(X86 *c) {
    ComObj *tex = com_this_arg(c);
    recomp::d3d::D3d9LockRect rect{};
    if (!tex || !tex->d3d9_resource || !read_dirty_rect(arg(c, 1), &rect)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = tex->d3d9_resource->add_dirty_rect(0, 0, arg(c, 1) == 0, rect);
    com_ret(c, status.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, status));
}

void Tex_AddDirtyRectCube(X86 *c) {
    ComObj *tex = com_this_arg(c);
    recomp::d3d::D3d9LockRect rect{};
    if (!tex || !tex->d3d9_resource || !read_dirty_rect(arg(c, 2), &rect)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status =
        tex->d3d9_resource->add_dirty_rect(arg(c, 1), 0, arg(c, 2) == 0, rect);
    com_ret(c, status.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, status));
}

void VolTex_GetLevelCount(X86 *c) {
    ComObj *tex = com_this_arg(c);
    if (!tex || !tex->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::D3d9TextureDescriptorResult result = tex->d3d9_resource->texture_descriptor();
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    com_ret(c, result.descriptor.levels);
}

void VolTex_GetLevelDesc(X86 *c) {
    ComObj *tex = com_this_arg(c);
    uint32_t d = arg(c, 2);
    if (!tex || !tex->d3d9_resource || !d || !gm_valid(d, 28)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9TextureDescriptorResult td = tex->d3d9_resource->texture_descriptor();
    recomp::d3d::D3d9LevelDescriptorResult ld =
        tex->d3d9_resource->texture_volume_descriptor(arg(c, 1));
    if (td.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, td.status));
        return;
    }
    if (ld.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, ld.status));
        return;
    }
    memset(gm_ptr(d), 0, 28);
    wr32(d + 0, ld.descriptor.format);
    wr32(d + 4, td.descriptor.resource_type);
    wr32(d + 8, td.descriptor.usage);
    wr32(d + 12, td.descriptor.pool);
    wr32(d + 16, ld.descriptor.width);
    wr32(d + 20, ld.descriptor.height);
    wr32(d + 24, ld.descriptor.depth);
    com_ret(c, D3D_OK9);
}

void VolTex_GetVolumeLevel(X86 *c) {
    ComObj *tex = com_this_arg(c);
    uint32_t out = arg(c, 2);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *v = com_level_view(tex, 0, arg(c, 1), true);
    if (!v) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t view = com_view(v, IF_D3DVOLUME9);
    if (!view) {
        com_release(v);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    com_out_ptr(out, view);
    com_ret(c, D3D_OK9);
}

void VolTex_LockBox(X86 *c) {
    level_lock_wgpu(c, com_this_arg(c), 0, arg(c, 1), true, 0, arg(c, 3), arg(c, 4), arg(c, 2),
                    true);
}

void VolTex_UnlockBox(X86 *c) {
    level_unlock_wgpu(c, com_this_arg(c), 0, arg(c, 1));
}

void VolTex_AddDirtyBox(X86 *c) {
    ComObj *tex = com_this_arg(c);
    recomp::d3d::D3d9LockBox box{};
    if (!tex || !tex->d3d9_resource || !read_dirty_box(arg(c, 1), &box)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = tex->d3d9_resource->add_dirty_box(0, arg(c, 1) == 0, box);
    com_ret(c, status.code == recomp::d3d::StatusCode::Ok ? D3D_OK9 : bridge_result(c, status));
}

void Vol_GetContainer(X86 *c) {
    resource_container(c);
}

void Vol_GetDesc(X86 *c) {
    ComObj *v = com_this_arg(c);
    uint32_t d = arg(c, 1);
    if (!v || !v->d3d9_resource || !d || !gm_valid(d, 28)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t face = 0, level = 0;
    bool volume = false;
    ComObj *owner = level_owner(v, &face, &level, &volume);
    if (!owner || !owner->d3d9_resource) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::D3d9TextureDescriptorResult td = owner->d3d9_resource->texture_descriptor();
    recomp::d3d::D3d9LevelDescriptorResult ld =
        owner->d3d9_resource->texture_volume_descriptor(level);
    if (td.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, td.status));
        return;
    }
    if (ld.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, ld.status));
        return;
    }
    memset(gm_ptr(d), 0, 28);
    wr32(d + 0, ld.descriptor.format);
    wr32(d + 4, td.descriptor.resource_type);
    wr32(d + 8, td.descriptor.usage);
    wr32(d + 12, td.descriptor.pool);
    wr32(d + 16, ld.descriptor.width);
    wr32(d + 20, ld.descriptor.height);
    wr32(d + 24, ld.descriptor.depth);
    com_ret(c, D3D_OK9);
}

void Vol_LockBox(X86 *c) {
    level_lock_wgpu(c, com_this_arg(c), 0, 0, true, 0, arg(c, 2), arg(c, 3), arg(c, 1), true);
}

void Vol_UnlockBox(X86 *c) {
    level_unlock_wgpu(c, com_this_arg(c), 0, 0);
}

static const uint32_t S_FALSE9 = 1;
static void query_destroy(ComObj *o) {
    if (o->d3d9_query) {
        if (ComObj *dev = com_get(o->dev_d3d)) {
            if (dev->d3d9_device) {
                if (dev->d3d9_device->gl_renderer_enabled() && !dev->d3d9_device->deko_enabled())
                    dev->d3d9_device->gl_destroy_query(o->d3d9_query);
                else
                    dev->d3d9_device->destroy_query(o->d3d9_query);
            }
        }
        o->d3d9_query = 0;
    }
    if (o->d3d9_owner_retained) {
        o->d3d9_owner_retained = false;
        if (ComObj *dev = com_get(o->dev_d3d))
            com_release_internal(dev);
    }
    o->dev_d3d = 0;
}
void Query_GetType9(X86 *c) {
    ComObj *q = com_this_arg(c);
    ComObj *dev = q ? com_get(q->dev_d3d) : nullptr;
    if (!q || !q->d3d9_query || !dev || !dev->d3d9_device) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult result =
        (dev->d3d9_device->gl_renderer_enabled() && !dev->d3d9_device->deko_enabled())
            ? dev->d3d9_device->gl_query_type(q->d3d9_query)
            : dev->d3d9_device->query_type(q->d3d9_query);
    if (!d3d_bridge_ok(result.status)) {
        bridge_result(c, result.status);
        return;
    }
    set_eax(c, result.value);
}
void Query_GetDataSize(X86 *c) {
    ComObj *q = com_this_arg(c);
    ComObj *dev = q ? com_get(q->dev_d3d) : nullptr;
    if (!q || !q->d3d9_query || !dev || !dev->d3d9_device) {
        imports_unsupported(c);
        return;
    }
    recomp::d3d::ValueResult kind =
        (dev->d3d9_device->gl_renderer_enabled() && !dev->d3d9_device->deko_enabled())
            ? dev->d3d9_device->gl_query_type(q->d3d9_query)
            : dev->d3d9_device->query_type(q->d3d9_query);
    if (!d3d_bridge_ok(kind.status)) {
        bridge_result(c, kind.status);
        return;
    }
    recomp::d3d::ValueResult result = recomp::d3d::d3d9_query_data_size(kind.value);
    if (!d3d_bridge_ok(result.status)) {
        bridge_result(c, result.status);
        return;
    }
    set_eax(c, result.value);
}
// (this, dwIssueFlags): D3DISSUE_END 1, D3DISSUE_BEGIN 2.
void Query_Issue(X86 *c) {
    ComObj *q = com_this_arg(c);
    uint32_t flags = arg(c, 1);
    if (!q || (flags != D3DISSUE_BEGIN && flags != D3DISSUE_END)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!q->d3d9_query) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = com_get(q->dev_d3d);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status result =
        (dev->d3d9_device->gl_renderer_enabled() && !dev->d3d9_device->deko_enabled())
            ? dev->d3d9_device->gl_query_issue(q->d3d9_query, flags)
            : dev->d3d9_device->query_issue(q->d3d9_query, flags);
    com_ret(c, bridge_result(c, result));
}
// (this, pData, dwSize, dwGetDataFlags)
void Query_GetData(X86 *c) {
    ComObj *q = com_this_arg(c);
    uint32_t data = arg(c, 1), size = arg(c, 2), flags = arg(c, 3);
    if (!q || (size != 0 && (size != 4 || !data || !gm_valid(data, size))) ||
        (flags & ~D3DGETDATA_FLUSH)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!q->d3d9_query) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (size) {
        if (!data || !gm_valid(data, size)) {
            com_ret(c, D3DERR_INVALIDCALL);
            return;
        }
    } else if (size != 0) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = com_get(q->dev_d3d);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint8_t staged[4]{};
    rust::Slice<uint8_t> out(size ? staged : nullptr, size);
    recomp::d3d::ValueResult result =
        (dev->d3d9_device->gl_renderer_enabled() && !dev->d3d9_device->deko_enabled())
            ? dev->d3d9_device->gl_query_get_data(q->d3d9_query, out, size, flags)
            : dev->d3d9_device->query_get_data(q->d3d9_query, out, size, flags);
    if (result.status.code != recomp::d3d::StatusCode::Ok) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (!result.value) {
        com_ret(c, S_FALSE9);
        return;
    }
    if (size)
        memcpy(gm_ptr(data), staged, size);
    com_ret(c, D3D_OK9);
}

// (this, State, Value)
// (this, pViewport): D3DVIEWPORT9 is X, Y, Width, Height, MinZ, MaxZ.
void Dev_SetViewport(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t v = arg(c, 1);
    if (!dev || !dev->d3d9_device || !v || !gm_valid(v, 24)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Viewport viewport{};
    viewport.x = rd32(v);
    viewport.y = rd32(v + 4);
    viewport.width = rd32(v + 8);
    viewport.height = rd32(v + 12);
    memcpy(&viewport.min_z, gm_ptr(v + 16), 4);
    memcpy(&viewport.max_z, gm_ptr(v + 20), 4);
    com_ret(c, bridge_result(c, dev->d3d9_device->set_viewport(viewport)));
}
void Dev_GetViewport(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t v = arg(c, 1);
    if (!dev || !dev->d3d9_device || !v || !gm_valid(v, 24)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ViewportResult result = dev->d3d9_device->viewport();
    if (d3d_bridge_ok(result.status)) {
        wr32(v, result.viewport.x);
        wr32(v + 4, result.viewport.y);
        wr32(v + 8, result.viewport.width);
        wr32(v + 12, result.viewport.height);
        memcpy(gm_ptr(v + 16), &result.viewport.min_z, 4);
        memcpy(gm_ptr(v + 20), &result.viewport.max_z, 4);
    }
    com_ret(c, bridge_result(c, result.status));
}

// (this, State, pMatrix): world, view, projection and texture transforms,
// kept for the fixed-function path.
void Dev_SetTransform(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t state = arg(c, 1), m = arg(c, 2);
    if (!dev || !dev->d3d9_device || !m || !gm_valid(m, 64)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    float matrix[16];
    memcpy(matrix, gm_ptr(m), 64);
    com_ret(c, bridge_result(c, dev->d3d9_device->set_transform(
                                    state, rust::Slice<const float>(matrix, 16))));
}

// (this, State, pMatrix): multiply the current transform by the supplied
// matrix, current = current * supplied, in D3D9's row-major layout.
void Dev_MultiplyTransform(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t state = arg(c, 1), m = arg(c, 2);
    if (!dev || !dev->d3d9_device || !m || !gm_valid(m, 64)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    float matrix[16];
    memcpy(matrix, gm_ptr(m), 64);
    com_ret(c, bridge_result(c, dev->d3d9_device->multiply_transform(
                                    state, rust::Slice<const float>(matrix, 16))));
}

// (this, Stage, Type, Value)
void Dev_SetTextureStageState(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t stage = arg(c, 1), type = arg(c, 2);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(c, dev->d3d9_device->set_texture_stage_state(stage, type, arg(c, 3))));
}

void Dev_SetRenderState(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t state = arg(c, 1);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(c, dev->d3d9_device->set_render_state(state, arg(c, 2))));
}

// (this, Sampler, Type, Value)
void Dev_SetSamplerState(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t sampler = arg(c, 1), type = arg(c, 2);
    if (!dev) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    bool vertex_sampler = false;
#if defined(RECOMP_D3D9_GL_NATIVE_ONLY)
    vertex_sampler = sampler >= D3DVERTEXTEXTURESAMPLER0 && sampler <= D3DVERTEXTEXTURESAMPLER3;
#endif
    if (!dev->d3d9_device || (sampler >= 16 && !vertex_sampler)) {
        if (sampler >= D3DDMAPSAMPLER && sampler <= D3DVERTEXTEXTURESAMPLER3)
            imports_unsupported(c);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(c, dev->d3d9_device->set_sampler_state(sampler, type, arg(c, 3))));
}

template <typename T> class D3d9ConstantUpload {
    std::array<T, 64> local;
    std::vector<T> overflow;
    size_t count;

  public:
    D3d9ConstantUpload(size_t count, const void *source) : count(count) {
        if (count > local.size())
            overflow.resize(count);
        memcpy(data(), source, count * sizeof(T));
    }
    T *data() {
        return overflow.empty() ? local.data() : overflow.data();
    }
    size_t size() const {
        return count;
    }
};

// (this, StartRegister, pConstantData, Vector4fCount)
void Dev_SetVertexShaderConstantF(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t start = arg(c, 1), data = arg(c, 2), count = arg(c, 3);
    if (!dev || !dev->d3d9_device || count > 256 || start > 256 - count) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!count) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (!data || !gm_valid(data, count * 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    D3d9ConstantUpload<float> values(count * 4, gm_ptr(data));
    com_ret(c, bridge_result(
                   c, dev->d3d9_device->set_shader_constants_f(
                          false, start, rust::Slice<const float>(values.data(), values.size()))));
}
void Dev_SetPixelShaderConstantF(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t start = arg(c, 1), data = arg(c, 2), count = arg(c, 3);
    bool range_valid = count <= D3D9_PIXEL_SHADER_FLOAT_CONSTANTS &&
                       start <= D3D9_PIXEL_SHADER_FLOAT_CONSTANTS - count;
    bool data_valid = !count || (count <= UINT32_MAX / 16 && data && gm_valid(data, count * 16));
    if (!dev || !dev->d3d9_device || !range_valid || !data_valid) {
        static uint32_t failures = 0;
        if (++failures == 1 || (failures & (failures - 1)) == 0)
            LOGW("d3d9: SetPixelShaderConstantF invalid upload: start=%u count=%u data=%08x "
                 "limit=%u range_valid=%d data_valid=%d failures=%u",
                 start, count, data, D3D9_PIXEL_SHADER_FLOAT_CONSTANTS, range_valid, data_valid,
                 failures);
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!count) {
        com_ret(c, D3D_OK9);
        return;
    }
    D3d9ConstantUpload<float> values(count * 4, gm_ptr(data));
    com_ret(c, bridge_result(
                   c, dev->d3d9_device->set_shader_constants_f(
                          true, start, rust::Slice<const float>(values.data(), values.size()))));
}

// The DLL's one export. Not a COM method: the guest calls it directly.
void d3d9_Direct3DCreate9(X86 *c) {
    ComObj *o = com_new(K_D3D9);
    uint32_t view = o ? com_view(o, IF_D3D9) : 0;
    if (!view) {
        if (o)
            com_release(o);
        set_eax(c, 0);
        return;
    }
    LOGW("d3d9: Direct3DCreate9(SDK %u) -> %08x", arg(c, 0), view);
    set_eax(c, view);
}

static const ImportShim g_d3d9_exports[] = {
    {"d3d9.dll", "Direct3DCreate9", 1, d3d9_Direct3DCreate9},
};

void d3d9_reset() {
    g_scratch = 0;
    g_scratch_size = 0;
}

static bool d3d9_write_view(uint32_t out, uint32_t id, ComIface iface) {
    ComObj *o = com_get(id);
    if (!o)
        return false;
    com_addref(o);
    uint32_t view = com_view(o, iface);
    if (!view) {
        com_release(o);
        return false;
    }
    com_out_ptr(out, view);
    return true;
}

static void d3d9_stage_shader(uint32_t addr, std::vector<uint32_t> &out) {
    if (!addr)
        return;
    for (uint32_t i = 0; i < 4096; ++i) {
        if (addr > UINT32_MAX - i * 4u)
            break;
        uint32_t a = addr + i * 4u;
        if (!gm_valid(a, 4))
            break;
        out.push_back(rd32(a));
    }
}

static uint32_t d3d9_shader_id(ComObj *dev, uint32_t handle, bool pixel) {
    if (!dev || !dev->d3d9_device || !handle)
        return 0;
    auto &map = dev->d3d9_device->shader_views;
    auto it = map.find(handle);
    return it == map.end() ? 0 : it->second;
}

void Dev_GetRenderState(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->render_state(arg(c, 1));
    if (d3d_bridge_ok(result.status))
        wr32(out, result.value);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetTextureStageState(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 3);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->texture_stage_state(arg(c, 1), arg(c, 2));
    if (d3d_bridge_ok(result.status))
        wr32(out, result.value);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetSamplerState(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 3);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->sampler_state(arg(c, 1), arg(c, 2));
    if (d3d_bridge_ok(result.status))
        wr32(out, result.value);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetTransform(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || (!out || !gm_valid(out, 64))) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::FloatValuesResult result = dev->d3d9_device->transform(arg(c, 1));
    if (d3d_bridge_ok(result.status) && result.values.size() == 16)
        for (size_t i = 0; i < 16; ++i)
            memcpy(gm_ptr(out + (uint32_t)i * 4), &result.values[i], 4);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetScissorRect(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9ScissorResult result = dev->d3d9_device->scissor();
    if (d3d_bridge_ok(result.status)) {
        wr32(out, (uint32_t)result.left);
        wr32(out + 4, (uint32_t)result.top);
        wr32(out + 8, (uint32_t)result.right);
        wr32(out + 12, (uint32_t)result.bottom);
    }
    com_ret(c, bridge_result(c, result.status));
}
void Dev_SetMaterial(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t p = arg(c, 1);
    if (!dev || !dev->d3d9_device || !p || !gm_valid(p, 68)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    float values[17];
    memcpy(values, gm_ptr(p), 68);
    com_ret(c,
            bridge_result(c, dev->d3d9_device->set_material(rust::Slice<const float>(values, 17))));
}
void Dev_GetMaterial(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t p = arg(c, 1);
    if (!dev || !dev->d3d9_device || !p || !gm_valid(p, 68)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::FloatValuesResult result = dev->d3d9_device->material();
    if (d3d_bridge_ok(result.status) && result.values.size() == 17)
        memcpy(gm_ptr(p), result.values.data(), 68);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_SetLight(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t p = arg(c, 2);
    if (!dev || !dev->d3d9_device || !p || !gm_valid(p, 104)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t type = rd32(p);
    float values[25];
    memcpy(values, gm_ptr(p + 4), 100);
    com_ret(c, bridge_result(c, dev->d3d9_device->set_light(arg(c, 1), type,
                                                            rust::Slice<const float>(values, 25))));
}
void Dev_GetLight(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t p = arg(c, 2);
    if (!dev || !dev->d3d9_device || !p || !gm_valid(p, 104)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9LightResult result = dev->d3d9_device->light(arg(c, 1));
    if (d3d_bridge_ok(result.status) && result.values.size() == 25) {
        wr32(p, result.light_type);
        memcpy(gm_ptr(p + 4), result.values.data(), 100);
    }
    com_ret(c, bridge_result(c, result.status));
}
void Dev_LightEnable(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(c, dev->d3d9_device->set_light_enable(arg(c, 1), arg(c, 2) != 0)));
}
void Dev_GetLightEnable(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->light_enable(arg(c, 1));
    if (d3d_bridge_ok(result.status))
        wr32(out, result.value);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_SetClipPlane(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t p = arg(c, 2);
    if (!dev || !dev->d3d9_device || !p || !gm_valid(p, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    float values[4];
    memcpy(values, gm_ptr(p), 16);
    com_ret(c, bridge_result(c, dev->d3d9_device->set_clip_plane(
                                    arg(c, 1), rust::Slice<const float>(values, 4))));
}
void Dev_GetClipPlane(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t p = arg(c, 2);
    if (!dev || !dev->d3d9_device || !p || !gm_valid(p, 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::FloatValuesResult result = dev->d3d9_device->clip_plane(arg(c, 1));
    if (d3d_bridge_ok(result.status) && result.values.size() == 4)
        memcpy(gm_ptr(p), result.values.data(), 16);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetTexture(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->texture(arg(c, 1));
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (!result.value || !d3d9_write_view(out, result.value, IF_D3DBASETEXTURE9))
        wr32(out, 0);
    com_ret(c, D3D_OK9);
}
void Dev_GetStreamSource(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2), offset = arg(c, 3), stride = arg(c, 4);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4) || !offset || !gm_valid(offset, 4) ||
        !stride || !gm_valid(stride, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9StreamResult result = dev->d3d9_device->stream_source(arg(c, 1));
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (!result.buffer || !d3d9_write_view(out, result.buffer, IF_D3DVERTEXBUFFER9))
        wr32(out, 0);
    wr32(offset, result.offset);
    wr32(stride, result.stride);
    com_ret(c, D3D_OK9);
}
void Dev_SetStreamSourceFreq(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    com_ret(c, bridge_result(c, dev->d3d9_device->set_stream_freq(arg(c, 1), arg(c, 2))));
}
void Dev_GetStreamSourceFreq(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->stream_freq(arg(c, 1));
    if (d3d_bridge_ok(result.status))
        wr32(out, result.value);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetIndices(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->indices();
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (!result.value || !d3d9_write_view(out, result.value, IF_D3DINDEXBUFFER9))
        wr32(out, 0);
    com_ret(c, D3D_OK9);
}
void Dev_GetFVF(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->fvf();
    if (d3d_bridge_ok(result.status))
        wr32(out, result.value);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_SetFVF(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t fvf = arg(c, 1);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!fvf) {
        com_ret(c, D3D_OK9);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->create_fvf_declaration(fvf);
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    if (!d3d9_fvf_decl_view(dev, result.value)) {
        dev->d3d9_device->destroy_declaration(result.value);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->set_fvf_binding(result.value, fvf);
    if (d3d_bridge_ok(status))
        d3d9_bind_slot(dev, 35, dev->d3d9_device->decl_views.at(result.value));
    com_ret(c, bridge_result(c, status));
}
void Dev_GetVertexDeclaration(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->vertex_declaration();
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    uint32_t id = 0;
    if (result.value) {
        auto it = dev->d3d9_device->decl_views.find(result.value);
        if (it != dev->d3d9_device->decl_views.end())
            id = it->second;
    }
    if (!id || !d3d9_write_view(out, id, IF_D3DVERTEXDECL9))
        wr32(out, 0);
    com_ret(c, D3D_OK9);
}
void Dev_CreateVertexShader(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out, 0);
    std::vector<uint32_t> code;
    d3d9_stage_shader(arg(c, 1), code);
    recomp::d3d::ValueResult result = dev->d3d9_device->create_shader(
        false, rust::Slice<const uint32_t>(code.data(), code.size()));
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
#if defined(_WIN32)
    d3d9_validate_gl_shader(dev, false, code);
#endif
    ComObj *o = d3d9_make_object(dev, K_D3D9VS, IF_D3DVERTEXSHADER9, result.value, out);
    if (!o) {
        dev->d3d9_device->destroy_shader(false, result.value);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    dev->d3d9_device->shader_views[result.value] = o->id;
    com_ret(c, D3D_OK9);
}
void Dev_SetVertexShader(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *s = com_this(arg(c, 1));
    if (!dev || !dev->d3d9_device || (arg(c, 1) && (!s || s->kind != K_D3D9VS)) ||
        (s && s->dev_d3d != dev->id)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->set_shader(false, s ? s->d3d9_state_handle : 0);
    if (d3d_bridge_ok(status)) {
        d3d9_bind_slot(dev, 33, s ? s->id : 0);
    }
    com_ret(c, bridge_result(c, status));
}
void Dev_GetVertexShader(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->shader(false);
    uint32_t id = d3d9_shader_id(dev, d3d_bridge_ok(result.status) ? result.value : 0, false);
    if (!id || !d3d9_write_view(out, id, IF_D3DVERTEXSHADER9))
        wr32(out, 0);
    com_ret(c, D3D_OK9);
}
void Dev_CreatePixelShader(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out, 0);
    std::vector<uint32_t> code;
    d3d9_stage_shader(arg(c, 1), code);
    recomp::d3d::ValueResult result = dev->d3d9_device->create_shader(
        true, rust::Slice<const uint32_t>(code.data(), code.size()));
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
#if defined(_WIN32)
    d3d9_validate_gl_shader(dev, true, code);
#endif
    ComObj *o = d3d9_make_object(dev, K_D3D9PS, IF_D3DPIXELSHADER9, result.value, out);
    if (!o) {
        dev->d3d9_device->destroy_shader(true, result.value);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    dev->d3d9_device->shader_views[result.value] = o->id;
    com_ret(c, D3D_OK9);
}
void Dev_SetPixelShader(X86 *c) {
    ComObj *dev = this_device9(c);
    ComObj *s = com_this(arg(c, 1));
    if (!dev || !dev->d3d9_device || (arg(c, 1) && (!s || s->kind != K_D3D9PS)) ||
        (s && s->dev_d3d != dev->id)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->set_shader(true, s ? s->d3d9_state_handle : 0);
    if (d3d_bridge_ok(status)) {
        d3d9_bind_slot(dev, 34, s ? s->id : 0);
    }
    com_ret(c, bridge_result(c, status));
}
void Dev_GetPixelShader(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValueResult result = dev->d3d9_device->shader(true);
    uint32_t id = d3d9_shader_id(dev, d3d_bridge_ok(result.status) ? result.value : 0, true);
    if (!id || !d3d9_write_view(out, id, IF_D3DPIXELSHADER9))
        wr32(out, 0);
    com_ret(c, D3D_OK9);
}
static void d3d9_get_function(X86 *c, bool pixel) {
    ComObj *o = com_this_arg(c);
    uint32_t data = arg(c, 1), size = arg(c, 2);
    if (!o || o->kind != (pixel ? K_D3D9PS : K_D3D9VS) || !size || !gm_valid(size, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = com_get(o->dev_d3d);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::ValuesResult result =
        dev->d3d9_device->shader_function(pixel, o->d3d9_state_handle);
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    uint32_t required = (uint32_t)result.values.size() * 4;
    uint32_t available = rd32(size);
    wr32(size, required);
    if (!data) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (available < required || !gm_valid(data, required)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    for (size_t i = 0; i < result.values.size(); ++i)
        wr32(data + (uint32_t)i * 4, result.values[i]);
    com_ret(c, D3D_OK9);
}
void VS_GetFunction(X86 *c) {
    d3d9_get_function(c, false);
}
void PS_GetFunction(X86 *c) {
    d3d9_get_function(c, true);
}
void Decl_GetDeclaration(X86 *c) {
    ComObj *o = com_this_arg(c);
    uint32_t data = arg(c, 1), count = arg(c, 2);
    if (!o || o->kind != K_D3D9DECL || !count || !gm_valid(count, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = com_get(o->dev_d3d);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::D3d9DeclarationResult result =
        dev->d3d9_device->declaration_elements(o->d3d9_state_handle);
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    uint32_t required = (uint32_t)result.elements.size();
    uint32_t available = rd32(count);
    wr32(count, required);
    if (!data) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (available < required || !gm_valid(data, required * 8)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    for (uint32_t i = 0; i < required; ++i) {
        const recomp::d3d::D3d9VertexElement &e = result.elements[i];
        uint32_t at = data + i * 8;
        wr16(at, e.stream);
        wr16(at + 2, e.offset);
        gm_ptr(at)[4] = e.element_type;
        gm_ptr(at)[5] = e.method;
        gm_ptr(at)[6] = e.usage;
        gm_ptr(at)[7] = e.usage_index;
    }
    com_ret(c, D3D_OK9);
}
static void d3d9_constant_i(X86 *c, bool pixel, bool set) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t start = arg(c, 1), data = arg(c, 2), count = arg(c, 3);
    if (count > 16 || start > 16 - count) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!count) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (!data || !gm_valid(data, count * 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (set) {
        D3d9ConstantUpload<int32_t> values(count * 4, gm_ptr(data));
        com_ret(c, bridge_result(c, dev->d3d9_device->set_shader_constants_i(
                                        pixel, start,
                                        rust::Slice<const int32_t>(values.data(), values.size()))));
        return;
    }
    recomp::d3d::ValuesResult result = dev->d3d9_device->shader_constants_i(pixel, start, count);
    if (d3d_bridge_ok(result.status) && result.values.size() == (size_t)count * 4)
        for (uint32_t i = 0; i < count * 4; ++i)
            wr32(data + i * 4, result.values[i]);
    com_ret(c, bridge_result(c, result.status));
}
static void d3d9_constant_b(X86 *c, bool pixel, bool set) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    uint32_t start = arg(c, 1), data = arg(c, 2), count = arg(c, 3);
    if (count > 16 || start > 16 - count) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!count) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (!data || !gm_valid(data, count * 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (set) {
        std::array<uint32_t, 16> values;
        for (uint32_t i = 0; i < count; ++i)
            values[i] = rd32(data + i * 4);
        com_ret(c, bridge_result(
                       c, dev->d3d9_device->set_shader_constants_b(
                              pixel, start, rust::Slice<const uint32_t>(values.data(), count))));
        return;
    }
    recomp::d3d::ValuesResult result = dev->d3d9_device->shader_constants_b(pixel, start, count);
    if (d3d_bridge_ok(result.status) && result.values.size() == count)
        for (uint32_t i = 0; i < count; ++i)
            wr32(data + i * 4, result.values[i]);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetVertexShaderConstantF(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t data = arg(c, 2), count = arg(c, 3);
    if (!dev || !dev->d3d9_device || count > 256 || arg(c, 1) > 256 - count) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!count) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (!data || !gm_valid(data, count * 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::FloatValuesResult result =
        dev->d3d9_device->shader_constants_f(false, arg(c, 1), count);
    if (d3d_bridge_ok(result.status) && result.values.size() == (size_t)count * 4)
        memcpy(gm_ptr(data), result.values.data(), count * 16);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_GetPixelShaderConstantF(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t data = arg(c, 2), count = arg(c, 3);
    if (!dev || !dev->d3d9_device || count > D3D9_PIXEL_SHADER_FLOAT_CONSTANTS ||
        arg(c, 1) > D3D9_PIXEL_SHADER_FLOAT_CONSTANTS - count) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    if (!count) {
        com_ret(c, D3D_OK9);
        return;
    }
    if (!data || !gm_valid(data, count * 16)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::FloatValuesResult result =
        dev->d3d9_device->shader_constants_f(true, arg(c, 1), count);
    if (d3d_bridge_ok(result.status) && result.values.size() == (size_t)count * 4)
        memcpy(gm_ptr(data), result.values.data(), count * 16);
    com_ret(c, bridge_result(c, result.status));
}
void Dev_SetVertexShaderConstantI(X86 *c) {
    d3d9_constant_i(c, false, true);
}
void Dev_GetVertexShaderConstantI(X86 *c) {
    d3d9_constant_i(c, false, false);
}
void Dev_SetPixelShaderConstantI(X86 *c) {
    d3d9_constant_i(c, true, true);
}
void Dev_GetPixelShaderConstantI(X86 *c) {
    d3d9_constant_i(c, true, false);
}
void Dev_SetVertexShaderConstantB(X86 *c) {
    d3d9_constant_b(c, false, true);
}
void Dev_GetVertexShaderConstantB(X86 *c) {
    d3d9_constant_b(c, false, false);
}
void Dev_SetPixelShaderConstantB(X86 *c) {
    d3d9_constant_b(c, true, true);
}
void Dev_GetPixelShaderConstantB(X86 *c) {
    d3d9_constant_b(c, true, false);
}
void Dev_CreateStateBlock(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 2);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out, 0);
    recomp::d3d::ValueResult result = dev->d3d9_device->create_state_block(arg(c, 1));
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    ComObj *b = d3d9_make_object(dev, K_D3D9STATEBLOCK, IF_D3DSTATEBLOCK9, result.value, out);
    if (!b) {
        dev->d3d9_device->destroy_state_block(result.value);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    dev->d3d9_device->block_views[result.value] = b->id;
    d3d9_refresh_block_bindings(dev, result.value);
    com_ret(c, D3D_OK9);
}
void Dev_BeginStateBlock(X86 *c) {
    ComObj *dev = this_device9(c);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->begin_state_block();
    if (d3d_bridge_ok(status))
        dev->d3d9_device->recording_block = true;
    com_ret(c, bridge_result(c, status));
}
void Dev_EndStateBlock(X86 *c) {
    ComObj *dev = this_device9(c);
    uint32_t out = arg(c, 1);
    if (!dev || !dev->d3d9_device || !out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    wr32(out, 0);
    recomp::d3d::ValueResult result = dev->d3d9_device->end_state_block();
    if (d3d_bridge_ok(result.status))
        dev->d3d9_device->recording_block = false;
    if (!d3d_bridge_ok(result.status)) {
        com_ret(c, bridge_result(c, result.status));
        return;
    }
    ComObj *b = d3d9_make_object(dev, K_D3D9STATEBLOCK, IF_D3DSTATEBLOCK9, result.value, out);
    if (!b) {
        d3d9_refresh_bindings(dev);
        dev->d3d9_device->destroy_state_block(result.value);
        com_ret(c, E_OUTOFMEMORY);
        return;
    }
    dev->d3d9_device->block_views[result.value] = b->id;
    d3d9_refresh_block_bindings(dev, result.value);
    d3d9_refresh_bindings(dev);
    com_ret(c, D3D_OK9);
}
void SB_Capture(X86 *c) {
    ComObj *b = com_this_arg(c);
    if (!b || b->kind != K_D3D9STATEBLOCK) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = com_get(b->dev_d3d);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->capture_state_block(b->d3d9_state_handle);
    if (d3d_bridge_ok(status))
        d3d9_refresh_block_bindings(dev, b->d3d9_state_handle);
    com_ret(c, bridge_result(c, status));
}
void SB_Apply(X86 *c) {
    ComObj *b = com_this_arg(c);
    if (!b || b->kind != K_D3D9STATEBLOCK) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    ComObj *dev = com_get(b->dev_d3d);
    if (!dev || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALL);
        return;
    }
    recomp::d3d::Status status = dev->d3d9_device->apply_state_block(b->d3d9_state_handle);
    if (d3d_bridge_ok(status))
        d3d9_refresh_bindings(dev);
    com_ret(c, bridge_result(c, status));
}

#include "d3d9_interfaces.inc"

static void d3d9_drop_fvf_cache(ComObj *dev) {
    if (!dev || !dev->d3d9_device)
        return;
    for (uint32_t id : dev->d3d9_device->fvf_decls) {
        if (ComObj *o = com_get(id))
            com_release_internal(o);
    }
    dev->d3d9_device->fvf_decls.clear();
}

static void d3d9_device_destroy(ComObj *o) {
    gdi_forget_surface(o->id);
    device_discard_implicit_surfaces(o);
    d3d9_clear_virtual_display(o);
    if (o->d3d9_device) {
        if (X86 *c = guest_current_context())
            win32_uncover_display(c, o->hwnd);
        d3d9_drop_all_refs(o);
        d3d9_drop_fvf_cache(o);
        o->d3d9_device.reset();
        if (ComObj *factory = com_get(o->dev_d3d))
            com_release(factory);
    }
    o->dev_d3d = 0;
    o->d3d9_focus_window = 0;
    o->d3d9_software_vp = false;
}

static void d3d9_child_refs_changed(ComObj *o) {
    if (!o || !o->dev_d3d)
        return;
    ComObj *dev = com_get(o->dev_d3d);
    if (!dev || !dev->d3d9_device)
        return;
    const bool external = o->refs > o->internal_refs;
    if (external == o->d3d9_owner_retained)
        return;
    o->d3d9_owner_retained = external;
    if (external)
        com_retain_internal(dev);
    else
        com_release_internal(dev);
}

static void d3d9_pipeline_object_destroy(ComObj *o) {
    if (!o)
        return;
    ComObj *dev = com_get(o->dev_d3d);
    if (dev && dev->d3d9_device) {
        D3d9HostDevice *host = dev->d3d9_device.get();
        switch (o->kind) {
        case K_D3D9VS:
            host->shader_views.erase(o->d3d9_state_handle);
            host->destroy_shader(false, o->d3d9_state_handle);
            break;
        case K_D3D9PS:
            host->shader_views.erase(o->d3d9_state_handle);
            host->destroy_shader(true, o->d3d9_state_handle);
            break;
        case K_D3D9DECL:
            host->decl_views.erase(o->d3d9_state_handle);
            host->fvf_decls.erase(o->id);
            host->destroy_declaration(o->d3d9_state_handle);
            break;
        case K_D3D9STATEBLOCK:
            d3d9_drop_block_refs(dev, o->d3d9_state_handle);
            host->block_views.erase(o->d3d9_state_handle);
            host->destroy_state_block(o->d3d9_state_handle);
            break;
        default:
            break;
        }
    }
    if (o->d3d9_owner_retained) {
        o->d3d9_owner_retained = false;
        if (dev)
            com_release_internal(dev);
    }
    o->dev_d3d = 0;
    o->d3d9_state_handle = 0;
}

#include "com_host_slots.inc"

COM_HOST_SLOTS(d3d9_IDirect3D9, IF_D3D9, g_d3d9, true)
COM_HOST_SLOTS(d3d9_IDirect3DDevice9, IF_D3DDEVICE9, g_device9, true)
COM_HOST_SLOTS(d3d9_IDirect3DResource9, IF_D3DRESOURCE9, g_resource9, true)
COM_HOST_SLOTS(d3d9_IDirect3DTexture9, IF_D3DTEXTURE9, g_texture9, true)
COM_HOST_SLOTS(d3d9_IDirect3DCubeTexture9, IF_D3DCUBETEXTURE9, g_cubetexture9, true)
COM_HOST_SLOTS(d3d9_IDirect3DSurface9, IF_D3DSURFACE9, g_surface9, true)
COM_HOST_SLOTS(d3d9_IDirect3DVertexBuffer9, IF_D3DVERTEXBUFFER9, g_vb9, true)
COM_HOST_SLOTS(d3d9_IDirect3DIndexBuffer9, IF_D3DINDEXBUFFER9, g_ib9, true)
COM_HOST_SLOTS(d3d9_IDirect3DVertexDeclaration9, IF_D3DVERTEXDECL9, g_decl9, true)
COM_HOST_SLOTS(d3d9_IDirect3DQuery9, IF_D3DQUERY9, g_query9, true)
COM_HOST_SLOTS(d3d9_IDirect3DBaseTexture9, IF_D3DBASETEXTURE9, g_basetexture9, true)
COM_HOST_SLOTS(d3d9_IDirect3DVolume9, IF_D3DVOLUME9, g_volume9, true)
COM_HOST_SLOTS(d3d9_IDirect3DVolumeTexture9, IF_D3DVOLUMETEXTURE9, g_volumetexture9, true)
COM_HOST_SLOTS(d3d9_IDirect3DVertexShader9, IF_D3DVERTEXSHADER9, g_vertexshader9, true)
COM_HOST_SLOTS(d3d9_IDirect3DPixelShader9, IF_D3DPIXELSHADER9, g_pixelshader9, true)
COM_HOST_SLOTS(d3d9_IDirect3DStateBlock9, IF_D3DSTATEBLOCK9, g_stateblock9, true)

void d3d9_register() {
    static bool done = false;
    if (done)
        return;
    configure_d3d9_shader_model();
    done = true;

    d3d9_IDirect3D9_host::define("d3d9.dll", "IDirect3D9");
    d3d9_IDirect3DDevice9_host::define("d3d9.dll", "IDirect3DDevice9");
    d3d9_IDirect3DResource9_host::define("d3d9.dll", "IDirect3DResource9");
    com_bind(IF_D3D9, K_D3D9);
    com_bind(IF_D3DDEVICE9, K_D3D9DEVICE);
    com_bind(IF_D3DRESOURCE9, K_D3D9VB);
    com_bind(IF_D3DRESOURCE9, K_D3D9IB);
    com_register_iid(IF_D3D9, IID_IDirect3D9_);
    com_register_iid(IF_D3DDEVICE9, IID_IDirect3DDevice9_);
    com_register_iid(IF_D3DRESOURCE9, IID_IDirect3DResource9_);
    d3d9_IDirect3DTexture9_host::define("d3d9.dll", "IDirect3DTexture9");
    d3d9_IDirect3DCubeTexture9_host::define("d3d9.dll", "IDirect3DCubeTexture9");
    d3d9_IDirect3DSurface9_host::define("d3d9.dll", "IDirect3DSurface9");
    d3d9_IDirect3DVertexBuffer9_host::define("d3d9.dll", "IDirect3DVertexBuffer9");
    d3d9_IDirect3DIndexBuffer9_host::define("d3d9.dll", "IDirect3DIndexBuffer9");
    d3d9_IDirect3DVertexDeclaration9_host::define("d3d9.dll", "IDirect3DVertexDeclaration9");
    d3d9_IDirect3DQuery9_host::define("d3d9.dll", "IDirect3DQuery9");
    d3d9_IDirect3DBaseTexture9_host::define("d3d9.dll", "IDirect3DBaseTexture9");
    d3d9_IDirect3DVolume9_host::define("d3d9.dll", "IDirect3DVolume9");
    d3d9_IDirect3DVolumeTexture9_host::define("d3d9.dll", "IDirect3DVolumeTexture9");
    d3d9_IDirect3DVertexShader9_host::define("d3d9.dll", "IDirect3DVertexShader9");
    d3d9_IDirect3DPixelShader9_host::define("d3d9.dll", "IDirect3DPixelShader9");
    d3d9_IDirect3DStateBlock9_host::define("d3d9.dll", "IDirect3DStateBlock9");
    com_register_iid(IF_D3DTEXTURE9, IID_IDirect3DTexture9_);
    com_register_iid(IF_D3DCUBETEXTURE9, IID_IDirect3DCubeTexture9_);
    com_register_iid(IF_D3DSURFACE9, IID_IDirect3DSurface9_);
    com_register_iid(IF_D3DVERTEXBUFFER9, IID_IDirect3DVertexBuffer9_);
    com_register_iid(IF_D3DINDEXBUFFER9, IID_IDirect3DIndexBuffer9_);
    com_register_iid(IF_D3DVERTEXDECL9, IID_IDirect3DVertexDeclaration9_);
    com_register_iid(IF_D3DQUERY9, IID_IDirect3DQuery9_);
    com_register_iid(IF_D3DBASETEXTURE9, IID_IDirect3DBaseTexture9_);
    com_register_iid(IF_D3DVOLUME9, IID_IDirect3DVolume9_);
    com_register_iid(IF_D3DVOLUMETEXTURE9, IID_IDirect3DVolumeTexture9_);
    com_register_iid(IF_D3DVERTEXSHADER9, IID_IDirect3DVertexShader9_);
    com_register_iid(IF_D3DPIXELSHADER9, IID_IDirect3DPixelShader9_);
    com_register_iid(IF_D3DSTATEBLOCK9, IID_IDirect3DStateBlock9_);
    com_bind(IF_D3DTEXTURE9, K_D3D9TEXTURE);
    com_bind(IF_D3DCUBETEXTURE9, K_D3D9CUBETEXTURE);
    com_bind(IF_D3DVOLUMETEXTURE9, K_D3D9VOLUMETEXTURE);
    com_bind(IF_D3DVOLUME9, K_D3D9VOLUME);
    com_bind(IF_D3DBASETEXTURE9, K_D3D9TEXTURE);
    com_bind(IF_D3DBASETEXTURE9, K_D3D9CUBETEXTURE);
    com_bind(IF_D3DBASETEXTURE9, K_D3D9VOLUMETEXTURE);
    com_bind(IF_D3DSURFACE9, K_D3D9SURFACE);
    com_bind(IF_D3DRESOURCE9, K_D3D9TEXTURE);
    com_bind(IF_D3DRESOURCE9, K_D3D9CUBETEXTURE);
    com_bind(IF_D3DRESOURCE9, K_D3D9VOLUMETEXTURE);
    com_bind(IF_D3DRESOURCE9, K_D3D9SURFACE);
    com_bind(IF_D3DVERTEXBUFFER9, K_D3D9VB);
    com_bind(IF_D3DINDEXBUFFER9, K_D3D9IB);
    com_bind(IF_D3DVERTEXDECL9, K_D3D9DECL);
    com_bind(IF_D3DQUERY9, K_D3D9QUERY);
    com_bind(IF_D3DVERTEXSHADER9, K_D3D9VS);
    com_bind(IF_D3DPIXELSHADER9, K_D3D9PS);
    com_bind(IF_D3DSTATEBLOCK9, K_D3D9STATEBLOCK);
    for (ComKind k : {K_D3D9TEXTURE, K_D3D9CUBETEXTURE, K_D3D9VOLUMETEXTURE, K_D3D9VOLUME,
                      K_D3D9SURFACE, K_D3D9VB, K_D3D9IB})
        com_set_destructor(k, d3d9_resource_destroy);
    for (ComKind k : {K_D3D9DECL, K_D3D9VS, K_D3D9PS, K_D3D9STATEBLOCK})
        com_set_destructor(k, d3d9_pipeline_object_destroy);
    for (ComKind k : {K_D3D9SURFACE, K_D3D9TEXTURE, K_D3D9CUBETEXTURE, K_D3D9VOLUMETEXTURE,
                      K_D3D9VB, K_D3D9IB, K_D3D9DECL, K_D3D9VS, K_D3D9PS, K_D3D9STATEBLOCK})
        com_set_ref_hook(k, d3d9_child_refs_changed);
    com_set_destructor(K_D3D9QUERY, query_destroy);
    com_set_destructor(K_D3D9DEVICE, d3d9_device_destroy);
    imports_register(g_d3d9_exports, std::size(g_d3d9_exports));
    d3d9_queue_register();
}
