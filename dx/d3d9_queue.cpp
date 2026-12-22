// Which Direct3D 9 and D3DX effect calls may run on the render thread, and what
// the caller has to know to answer the rest without waiting for it.
#include "d3d9_queue.h"

#include "com.h"
#include "runtime/import_queue.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

constexpr uint32_t kMaxCopy = 256u * 1024u;
constexpr uint32_t kLightFrame = 64;

struct Viewport {
    uint32_t x, y, width, height;
    float min_z, max_z;
};
static_assert(sizeof(Viewport) == 24);

struct Effect {
    uint32_t technique = 0;
    std::unordered_map<uint32_t, uint32_t> passes; // by technique
};

using SurfaceDesc = std::array<uint8_t, 32>;

struct Surface {
    bool described = false;
    bool returned = false; // GetRenderTarget answered with this very address
    SurfaceDesc desc{};
    uint32_t references = 0; // what its last Release answered
    uint32_t borrowed = 0;   // queued GetRenderTarget calls not released yet
};

// Sixteen streams and the index buffer.
using Buffers = std::array<uint32_t, 17>;

struct Known {
    bool viewport_valid = false;
    Viewport viewport{};
    uint32_t target = 0; // whose size the next GetViewport reports
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> target_sizes;
    uint32_t bound_target = 0; // render target 0
    std::unordered_map<uint32_t, Surface> surfaces;
    std::unordered_map<uint32_t, Effect> effects;
    std::unordered_set<uint64_t> handles;
    bool device_ready = false;
} g_known;

uint64_t g_recent[1024];
uint32_t g_draws = 0, g_foreign = 0;
std::vector<uint32_t> g_locked;
std::unordered_map<uint32_t, uint64_t> g_unlocks; // where each buffer was last unlocked
Buffers g_bound{};

void forget_targets() {
    g_known.viewport_valid = false;
    g_known.target = 0;
    g_known.target_sizes.clear();
    g_known.bound_target = 0;
    g_known.surfaces.clear();
}

void forget_all() {
    forget_targets();
    g_known.effects.clear();
    g_known.handles.clear();
    g_known.device_ready = false;
    std::memset(g_recent, 0, sizeof g_recent);
}

void check_foreign() {
    const uint32_t calls = import_queue_foreign_calls();
    if (calls != g_foreign) {
        g_foreign = calls;
        forget_all();
    }
}

bool copy(X86 *c, ImportPlan &plan, uint32_t index, uint64_t bytes) {
    const uint32_t from = arg(c, index);
    if (!from || !bytes || bytes > kMaxCopy || !gm_fits(from, bytes))
        return false;
    plan.take(index, uint32_t(bytes));
    return true;
}

ImportRun later(X86 *, ImportPlan &) {
    return ImportRun::later;
}

// The draw reads a buffer that is still locked from the guest's memory.
ImportRun draw(X86 *, ImportPlan &) {
    ++g_draws;
    for (uint32_t buffer : g_locked)
        if (std::find(g_bound.begin(), g_bound.end(), buffer) != g_bound.end())
            return ImportRun::now;
    return ImportRun::later;
}

ImportRun set_stream(X86 *c, ImportPlan &) {
    if (arg(c, 1) < 16)
        g_bound[arg(c, 1)] = arg(c, 2);
    return ImportRun::later;
}

ImportRun set_indices(X86 *c, ImportPlan &) {
    g_bound[16] = arg(c, 1);
    return ImportRun::later;
}

template <uint32_t Index, uint32_t Bytes> ImportRun with_block(X86 *c, ImportPlan &plan) {
    return copy(c, plan, Index, Bytes) ? ImportRun::later : ImportRun::now;
}

template <uint32_t Pointer, uint32_t Count, uint32_t Bytes>
ImportRun with_array(X86 *c, ImportPlan &plan) {
    return copy(c, plan, Pointer, uint64_t(arg(c, Count)) * Bytes) ? ImportRun::later
                                                                   : ImportRun::now;
}

ImportRun clear(X86 *c, ImportPlan &plan) {
    if (!arg(c, 1) && !arg(c, 2))
        return ImportRun::later;
    return with_array<2, 1, 16>(c, plan);
}

ImportRun stretch(X86 *c, ImportPlan &plan) {
    if ((arg(c, 2) && !copy(c, plan, 2, 16)) || (arg(c, 4) && !copy(c, plan, 4, 16)))
        return ImportRun::now;
    return ImportRun::later;
}

ImportRun set_viewport(X86 *c, ImportPlan &plan) {
    check_foreign();
    g_known.viewport_valid = false;
    if (!copy(c, plan, 1, sizeof(Viewport)))
        return ImportRun::now;
    Viewport v;
    std::memcpy(&v, gm_ptr(arg(c, 1)), sizeof v);
    if (int32_t(v.x) < 0 || int32_t(v.y) < 0 || !v.width || !v.height || !std::isfinite(v.min_z) ||
        !std::isfinite(v.max_z))
        return ImportRun::now;
    g_known.viewport = v;
    g_known.viewport_valid = true;
    g_known.target = 0;
    return ImportRun::later;
}

ImportRun set_target(X86 *c, ImportPlan &) {
    check_foreign();
    if (arg(c, 1))
        return ImportRun::later;
    const uint32_t target = arg(c, 2);
    g_known.bound_target = target;
    const auto size = g_known.target_sizes.find(target);
    g_known.viewport_valid = size != g_known.target_sizes.end();
    g_known.target = target;
    if (g_known.viewport_valid)
        g_known.viewport = {0, 0, size->second.first, size->second.second, 0.0f, 1.0f};
    return ImportRun::later;
}

// The queued call takes the reference and writes to the copied pointer.
ImportRun get_target(X86 *c, ImportPlan &plan) {
    check_foreign();
    const auto known = g_known.surfaces.find(g_known.bound_target);
    if (arg(c, 1) || !g_known.bound_target || known == g_known.surfaces.end() ||
        !known->second.returned || !known->second.references || !copy(c, plan, 2, sizeof(uint32_t)))
        return ImportRun::now;
    ++known->second.borrowed;
    wr32(arg(c, 2), g_known.bound_target);
    return ImportRun::later;
}

void got_target(const uint32_t *args, uint32_t eax) {
    if (eax || args[1] || !args[2])
        return;
    const uint32_t surface = rd32(args[2]);
    if (!g_known.bound_target)
        g_known.bound_target = surface;
    if (surface && g_known.bound_target == surface)
        g_known.surfaces[surface].returned = true;
}

ImportRun release_surface(X86 *c, ImportPlan &plan) {
    check_foreign();
    const auto known = g_known.surfaces.find(arg(c, 0));
    if (known == g_known.surfaces.end() || !known->second.borrowed)
        return ImportRun::now;
    --known->second.borrowed;
    plan.eax = known->second.references;
    return ImportRun::later;
}

void surface_released(const uint32_t *args, uint32_t eax) {
    if (eax)
        g_known.surfaces[args[0]].references = eax;
    else
        forget_targets();
}

ImportRun get_desc(X86 *c, ImportPlan &) {
    check_foreign();
    const uint32_t to = arg(c, 1);
    const auto known = g_known.surfaces.find(arg(c, 0));
    if (known == g_known.surfaces.end() || !known->second.described || !to ||
        !gm_fits(to, sizeof(SurfaceDesc)))
        return ImportRun::now;
    std::memcpy(gm_ptr(to), known->second.desc.data(), sizeof(SurfaceDesc));
    return ImportRun::done;
}

void got_desc(const uint32_t *args, uint32_t eax) {
    if (eax || !args[1])
        return;
    Surface &surface = g_known.surfaces[args[0]];
    std::memcpy(surface.desc.data(), gm_ptr(args[1]), sizeof(SurfaceDesc));
    surface.described = true;
}

ImportRun get_viewport(X86 *c, ImportPlan &) {
    check_foreign();
    const uint32_t to = arg(c, 1);
    if (!g_known.viewport_valid || !to || !gm_fits(to, sizeof(Viewport)))
        return ImportRun::now;
    std::memcpy(gm_ptr(to), &g_known.viewport, sizeof(Viewport));
    return ImportRun::done;
}

void got_viewport(const uint32_t *args, uint32_t eax) {
    if (eax || !args[1])
        return;
    std::memcpy(&g_known.viewport, gm_ptr(args[1]), sizeof(Viewport));
    g_known.viewport_valid = true;
    const Viewport &v = g_known.viewport;
    if (g_known.target && !v.x && !v.y && v.min_z == 0.0f && v.max_z == 1.0f)
        g_known.target_sizes[g_known.target] = {v.width, v.height};
}

ImportRun present(X86 *c, ImportPlan &plan) {
    const uint32_t draws = g_draws;
    g_draws = 0;
    // A light frame lets loading threads run in between, on the caller.
    if (arg(c, 1) || arg(c, 2) || arg(c, 3) || arg(c, 4) || draws <= kLightFrame)
        return ImportRun::now;
    plan.frame_end = true;
    d3d9_note_guest_frame();
    return ImportRun::later;
}

// Queued draws read the unlocked contents, which a new lock leaves alone.
ImportRun lock(X86 *c, ImportPlan &plan) {
    const auto unlock = g_unlocks.find(arg(c, 0));
    plan.after = unlock != g_unlocks.end() ? unlock->second : 0;
    return ImportRun::beside;
}

void locked(const uint32_t *args, uint32_t eax) {
    if (!eax)
        g_locked.push_back(args[0]);
}

ImportRun unlock(X86 *c, ImportPlan &plan) {
    plan.position = &g_unlocks[arg(c, 0)];
    const auto lock = std::find(g_locked.begin(), g_locked.end(), arg(c, 0));
    if (lock != g_locked.end())
        g_locked.erase(lock);
    return ImportRun::later;
}

uint64_t handle_key(uint32_t effect, uint32_t handle) {
    return uint64_t(effect) << 32 | handle;
}

bool knows_handle(X86 *c) {
    check_foreign();
    const uint64_t key = handle_key(arg(c, 0), arg(c, 1));
    uint64_t &recent = g_recent[(key >> 4 ^ key >> 14 ^ key >> 36) & 1023];
    if (recent == key)
        return true;
    if (!g_known.handles.count(key))
        return false;
    recent = key;
    return true;
}

// A name instead of a handle may sit in memory the caller reuses.
void learn_handle(const uint32_t *args, uint32_t) {
    if (args[1] && d3d9_effect_knows_handle(args[0], args[1]))
        g_known.handles.insert(handle_key(args[0], args[1]));
}

ImportRun set_value(X86 *c, ImportPlan &) {
    return knows_handle(c) ? ImportRun::later : ImportRun::now;
}

template <uint32_t Bytes> ImportRun set_block(X86 *c, ImportPlan &plan) {
    return knows_handle(c) && copy(c, plan, 2, Bytes) ? ImportRun::later : ImportRun::now;
}

template <uint32_t Bytes> ImportRun set_blocks(X86 *c, ImportPlan &plan) {
    return knows_handle(c) && copy(c, plan, 2, uint64_t(arg(c, 3)) * Bytes) ? ImportRun::later
                                                                            : ImportRun::now;
}

ImportRun set_technique(X86 *c, ImportPlan &) {
    if (!knows_handle(c))
        return ImportRun::now;
    g_known.effects[arg(c, 0)].technique = arg(c, 1);
    return ImportRun::later;
}

void technique_set(const uint32_t *args, uint32_t eax) {
    learn_handle(args, eax);
    const bool known = !eax && g_known.handles.count(handle_key(args[0], args[1]));
    g_known.effects[args[0]].technique = known ? args[1] : 0;
}

ImportRun begin(X86 *c, ImportPlan &plan) {
    check_foreign();
    const uint32_t effect = arg(c, 0), to = arg(c, 1);
    if (to) {
        const auto known = g_known.effects.find(effect);
        if (known == g_known.effects.end() || !known->second.technique ||
            !copy(c, plan, 1, sizeof(uint32_t)))
            return ImportRun::now;
        const auto passes = known->second.passes.find(known->second.technique);
        if (passes == known->second.passes.end())
            return ImportRun::now;
        wr32(to, passes->second);
    }
    return ImportRun::later;
}

void began(const uint32_t *args, uint32_t eax) {
    if (eax)
        return;
    Effect &effect = g_known.effects[args[0]];
    if (args[1] && effect.technique)
        effect.passes[effect.technique] = rd32(args[1]);
}

ImportRun test_device(X86 *, ImportPlan &) {
    check_foreign();
    return g_known.device_ready ? ImportRun::done : ImportRun::now;
}

void device_tested(const uint32_t *, uint32_t eax) {
    g_known.device_ready = !eax;
}

void changed_targets(const uint32_t *, uint32_t) {
    forget_targets();
}

void changed_all(const uint32_t *, uint32_t) {
    forget_all();
}

// Its methods are guest code, which has to run on the thread that set it.
void manager_set(const uint32_t *args, uint32_t) {
    if (args[1])
        import_queue_stop();
}

struct Rule {
    const char *name;
    ImportPlanner planner;
};

const Rule kRules[] = {
    {"IDirect3DDevice9::SetStreamSource", {set_stream}},
    {"IDirect3DDevice9::SetStreamSourceFreq", {later}},
    {"IDirect3DDevice9::SetIndices", {set_indices}},
    {"IDirect3DDevice9::SetVertexDeclaration", {later}},
    {"IDirect3DDevice9::SetFVF", {later}},
    {"IDirect3DDevice9::SetVertexShader", {later}},
    {"IDirect3DDevice9::SetPixelShader", {later}},
    {"IDirect3DDevice9::SetTexture", {later}},
    {"IDirect3DDevice9::SetRenderState", {later}},
    {"IDirect3DDevice9::SetSamplerState", {later}},
    {"IDirect3DDevice9::SetTextureStageState", {later}},
    {"IDirect3DDevice9::SetDepthStencilSurface", {later}},
    {"IDirect3DDevice9::SetScissorRect", {with_block<1, 16>}},
    {"IDirect3DDevice9::SetTransform", {with_block<2, 64>}},
    {"IDirect3DDevice9::SetVertexShaderConstantF", {with_array<2, 3, 16>}},
    {"IDirect3DDevice9::SetPixelShaderConstantF", {with_array<2, 3, 16>}},
    {"IDirect3DDevice9::SetViewport", {set_viewport}},
    {"IDirect3DDevice9::GetViewport", {get_viewport, got_viewport}},
    {"IDirect3DDevice9::SetRenderTarget", {set_target}},
    {"IDirect3DDevice9::GetRenderTarget", {get_target, got_target}},
    {"IDirect3DSurface9::GetDesc", {get_desc, got_desc}},
    {"IDirect3DSurface9::Release", {release_surface, surface_released}},
    {"IDirect3DDevice9::TestCooperativeLevel", {test_device, device_tested}},
    {"IDirect3DDevice9::BeginScene", {later}},
    {"IDirect3DDevice9::EndScene", {later}},
    {"IDirect3DDevice9::Clear", {clear}},
    {"IDirect3DDevice9::StretchRect", {stretch}},
    {"IDirect3DDevice9::DrawPrimitive", {draw}},
    {"IDirect3DDevice9::DrawIndexedPrimitive", {draw}},
    {"IDirect3DDevice9::Present", {present, nullptr, true}},
    {"IDirect3DVertexBuffer9::Lock", {lock, locked}},
    {"IDirect3DIndexBuffer9::Lock", {lock, locked}},
    {"IDirect3DVertexBuffer9::Unlock", {unlock}},
    {"IDirect3DIndexBuffer9::Unlock", {unlock}},
    {"ID3DXEffect::SetTechnique", {set_technique, technique_set}},
    {"ID3DXEffect::SetTexture", {set_value, learn_handle}},
    {"ID3DXEffect::SetFloat", {set_value, learn_handle}},
    {"ID3DXEffect::SetInt", {set_value, learn_handle}},
    {"ID3DXEffect::SetBool", {set_value, learn_handle}},
    {"ID3DXEffect::SetValue", {set_blocks<1>, learn_handle}},
    {"ID3DXEffect::SetFloatArray", {set_blocks<4>, learn_handle}},
    {"ID3DXEffect::SetIntArray", {set_blocks<4>, learn_handle}},
    {"ID3DXEffect::SetBoolArray", {set_blocks<4>, learn_handle}},
    {"ID3DXEffect::SetVector", {set_block<16>, learn_handle}},
    {"ID3DXEffect::SetVectorArray", {set_blocks<16>, learn_handle}},
    {"ID3DXEffect::SetMatrix", {set_block<64>, learn_handle}},
    {"ID3DXEffect::SetMatrixArray", {set_blocks<64>, learn_handle}},
    {"ID3DXEffect::SetMatrixTranspose", {set_block<64>, learn_handle}},
    {"ID3DXEffect::SetMatrixTransposeArray", {set_blocks<64>, learn_handle}},
    {"ID3DXEffect::Begin", {begin, began}},
    {"ID3DXEffect::BeginPass", {later}},
    {"ID3DXEffect::CommitChanges", {later}},
    {"ID3DXEffect::EndPass", {later}},
    {"ID3DXEffect::End", {later}},
    {"ID3DXEffect::SetStateManager", {nullptr, manager_set}},
};

const ImportPlanner *find(const char *, const char *name) {
    static const ImportPlanner plain, targets{nullptr, changed_targets}, all{nullptr, changed_all};
    for (const Rule &rule : kRules)
        if (std::strcmp(rule.name, name) == 0)
            return &rule.planner;
    const char *split = std::strstr(name, "::");
    const std::string method = split ? split + 2 : name;
    for (const char *kept :
         {"AddRef", "GetDesc", "GetLevelDesc", "GetLevelCount", "GetType", "LockRect", "UnlockRect",
          "LockBox", "UnlockBox", "GetDeviceCaps", "GetRenderState", "GetTransform",
          "GetScissorRect", "GetVertexDeclaration"})
        if (method == kept)
            return &plain;
    if (std::strncmp(name, "ID3DXEffect::", 13) == 0 && method.compare(0, 3, "Get") == 0)
        return &plain;
    if (std::strstr(name, "Effect") || method == "Reset")
        return &all;
    return &targets;
}

} // namespace

void d3d9_queue_register() {
    import_queue_set_planners(find);
}
