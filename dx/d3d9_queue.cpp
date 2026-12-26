// Which Direct3D 9 and D3DX effect calls may run on the render thread, and what
// the caller has to know to answer the rest without waiting for it.
#include "d3d9_queue.h"

#include "com.h"
#include "runtime/import_queue.h"
#include "runtime/memory.h"
#include "runtime/win32.h"
#include "platform/os.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <deque>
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

// Facts about a surface end with it, the next one at its address has another number.
struct Surface {
    uint32_t id = 0;
    bool described = false;
    bool returned = false; // GetRenderTarget answered with this very address
    SurfaceDesc desc{};
    uint32_t references = 0;        // what its last Release answered
    uint32_t borrowed = 0;          // queued GetRenderTarget calls not released yet
    uint32_t width = 0, height = 0; // of a render target
};

// Sixteen streams and the index buffer.
using Buffers = std::array<uint32_t, 17>;

struct Known {
    bool viewport_valid = false;
    Viewport viewport{};
    uint32_t target = 0;       // whose size the next GetViewport reports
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

// A lock that discards the contents gets memory of its own, so it does not wait
// for the draws that still read the old ones.
constexpr uint32_t kLockReadOnly = 0x10, kLockDiscard = 0x2000, kLockKnown = 0xf810;
constexpr uint32_t kRectLockKnown = 0x2810; // and no system lock
constexpr uint64_t kMaxBlockBytes = 32u << 20;
constexpr uint32_t kInvalidCall = 0x8876086c;

struct Block {
    uint32_t address;
    uint64_t after; // free once the queue has passed this place
};
struct Discarded {
    uint32_t id, size, block, start, end, count, foreign;
};
std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> g_buffers; // id and size
std::unordered_map<uint32_t, Discarded> g_discarded;                   // locks still open
std::unordered_map<uint32_t, Discarded>::node_type g_spare_discarded;  // saves an allocation
std::array<std::deque<Block>, 33> g_blocks;                            // by power of two
uint64_t g_block_bytes = 0;

// Level 0 of a small texture the game keeps rewriting. The game writes to a copy
// of its own, and only the rectangle it had locked goes into the queue.
struct Level {
    D3d9Level info;
    uint32_t pitch = 0, copy = 0;
    uint32_t learn_from = 0; // the real lock whose contents start the copy
    uint32_t block = 0;      // the open lock's
    uint32_t rect[4] = {};
    bool open = false, read_only = false, stale = false;

    uint32_t bytes() const {
        return pitch * info.height;
    }
    uint32_t row() const {
        return (rect[2] - rect[0]) * info.texel;
    }
    uint32_t block_bytes() const {
        return kRectBlockHeader + (rect[3] - rect[1]) * row();
    }
    uint32_t offset() const {
        return rect[1] * pitch + rect[0] * info.texel;
    }
};
constexpr uint32_t kMaxLevelBytes = 1u << 20;
std::unordered_map<uint32_t, Level> g_levels;
std::unordered_map<uint32_t, uint32_t> g_once_locked; // the id of each texture locked before

bool discards_renamed() {
    static const bool on = [] {
        const char *value = recomp_env("RENDER_RENAME_BUFFERS");
        return !value || std::strcmp(value, "0") != 0;
    }();
    return on;
}

uint32_t block_class(uint32_t size) {
    return std::max(8u, uint32_t(std::bit_width(size - 1)));
}

uint32_t take_block(uint32_t size) {
    const uint32_t bits = block_class(size);
    auto &blocks = g_blocks[bits];
    if (!blocks.empty() && import_queue_passed(blocks.front().after)) {
        const uint32_t address = blocks.front().address;
        blocks.pop_front();
        return address;
    }
    if (bits > 24 || g_block_bytes + (1ull << bits) > kMaxBlockBytes)
        return 0;
    SchedBaton baton;
    const uint32_t address = heap_alloc(1u << bits, false, 16);
    if (address)
        g_block_bytes += 1ull << bits;
    return address;
}

void release_block(uint32_t address, uint32_t size) {
    if (address)
        g_blocks[block_class(size)].push_back({address, import_queue_end()});
}

void forget_level(std::unordered_map<uint32_t, Level>::iterator level) {
    release_block(level->second.copy, level->second.bytes());
    g_levels.erase(level);
}

void forget_levels() {
    for (auto level = g_levels.begin(); level != g_levels.end();) {
        const auto next = std::next(level);
        if (level->second.open)
            level->second.stale = true;
        else
            forget_level(level);
        level = next;
    }
}

void queue_contents(uint32_t buffer, const Discarded &lock) {
    if (lock.start >= lock.end)
        return;
    const uint32_t args[] = {buffer, lock.id, lock.block, lock.start, lock.end - lock.start};
    static constexpr ImportQueueTarget target{d3d9_replace_buffer, "buffer contents"};
    import_queue_push_own(&target, args, 5);
}

void finish_discard(uint32_t buffer) {
    const auto open = g_discarded.find(buffer);
    queue_contents(buffer, open->second);
    const uint64_t end = import_queue_end();
    g_unlocks[buffer] = end;
    g_blocks[block_class(open->second.size)].push_back({open->second.block, end});
    g_spare_discarded = g_discarded.extract(open);
}

// Geometry bindings wait for the next draw, where only the changed ones are queued.
struct Geometry {
    std::array<std::array<uint32_t, 3>, 16> streams{}; // buffer, offset, stride
    std::array<uint32_t, 16> frequencies{};
    uint32_t indices = 0;
};
struct {
    uint32_t device = 0;
    Geometry sent, wanted;
    // Bit 16 stands for the indices.
    uint32_t known_streams = 0, known_frequencies = 0;
    uint32_t dirty_streams = 0, dirty_frequencies = 0;
} g_geometry;

void flush_geometry() {
    auto &g = g_geometry;
    if (!(g.dirty_streams | g.dirty_frequencies))
        return;
    uint32_t args[3 + 16 * 3 + 1 + 16], count = 3, streams = 0, frequencies = 0;
    for (uint32_t n = 0; n < 16; ++n) {
        const uint32_t bit = 1u << n;
        if (!(g.dirty_streams & bit) ||
            ((g.known_streams & bit) && g.sent.streams[n] == g.wanted.streams[n]))
            continue;
        streams |= bit;
        for (uint32_t value : g.wanted.streams[n])
            args[count++] = value;
        g.sent.streams[n] = g.wanted.streams[n];
    }
    if ((g.dirty_streams & 1u << 16) &&
        !((g.known_streams & 1u << 16) && g.sent.indices == g.wanted.indices)) {
        streams |= 1u << 16;
        args[count++] = g.wanted.indices;
        g.sent.indices = g.wanted.indices;
    }
    for (uint32_t n = 0; n < 16; ++n) {
        const uint32_t bit = 1u << n;
        if (!(g.dirty_frequencies & bit) ||
            ((g.known_frequencies & bit) && g.sent.frequencies[n] == g.wanted.frequencies[n]))
            continue;
        frequencies |= bit;
        args[count++] = g.wanted.frequencies[n];
        g.sent.frequencies[n] = g.wanted.frequencies[n];
    }
    g.known_streams |= g.dirty_streams;
    g.known_frequencies |= g.dirty_frequencies;
    g.dirty_streams = g.dirty_frequencies = 0;
    if (!(streams | frequencies))
        return;
    args[0] = g.device;
    args[1] = streams;
    args[2] = frequencies;
    static constexpr ImportQueueTarget target{d3d9_set_geometry, "geometry"};
    import_queue_push_own(&target, args, count);
}

void forget_geometry() {
    g_geometry.known_streams = g_geometry.known_frequencies = 0;
}

void geometry_device(uint32_t device) {
    if (g_geometry.device == device)
        return;
    flush_geometry();
    forget_geometry();
    g_geometry.device = device;
}

void forget_targets() {
    g_known.viewport_valid = false;
    g_known.target = 0;
    g_known.bound_target = 0;
    g_known.surfaces.clear();
    forget_geometry();
}

Surface *known_surface(uint32_t address) {
    const auto known = g_known.surfaces.find(address);
    if (known == g_known.surfaces.end())
        return nullptr;
    if (known->second.id == d3d9_surface_id(address))
        return &known->second;
    g_known.surfaces.erase(known);
    return nullptr;
}

Surface *surface_at(uint32_t address) {
    if (Surface *known = known_surface(address))
        return known;
    const uint32_t id = d3d9_surface_id(address);
    if (!id)
        return nullptr;
    Surface &surface = g_known.surfaces[address];
    surface.id = id;
    return &surface;
}

void forget_all() {
    forget_levels();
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

// Reads what never changes, so queued calls do not matter.
ImportRun beside(X86 *, ImportPlan &) {
    return ImportRun::beside;
}

// The draw reads a buffer that is still locked from the guest's memory.
ImportRun draw(X86 *, ImportPlan &) {
    ++g_draws;
    check_foreign();
    flush_geometry();
    for (const auto &[buffer, lock] : g_discarded)
        if (std::find(g_bound.begin(), g_bound.end(), buffer) != g_bound.end()) {
            queue_contents(buffer, lock);
            return ImportRun::now;
        }
    for (uint32_t buffer : g_locked)
        if (std::find(g_bound.begin(), g_bound.end(), buffer) != g_bound.end())
            return ImportRun::now;
    return ImportRun::later;
}

ImportRun set_stream(X86 *c, ImportPlan &) {
    const uint32_t stream = arg(c, 1);
    if (stream >= 16)
        return ImportRun::later;
    g_bound[stream] = arg(c, 2);
    geometry_device(arg(c, 0));
    g_geometry.wanted.streams[stream] = {arg(c, 2), arg(c, 3), arg(c, 4)};
    g_geometry.dirty_streams |= 1u << stream;
    return ImportRun::done;
}

ImportRun set_frequency(X86 *c, ImportPlan &) {
    const uint32_t stream = arg(c, 1);
    if (stream >= 16)
        return ImportRun::later;
    geometry_device(arg(c, 0));
    g_geometry.wanted.frequencies[stream] = arg(c, 2);
    g_geometry.dirty_frequencies |= 1u << stream;
    return ImportRun::done;
}

ImportRun set_indices(X86 *c, ImportPlan &) {
    g_bound[16] = arg(c, 1);
    geometry_device(arg(c, 0));
    g_geometry.wanted.indices = arg(c, 1);
    g_geometry.dirty_streams |= 1u << 16;
    return ImportRun::done;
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
    Surface *surface = surface_at(target);
    if (surface && !surface->width && !d3d9_surface_size(target, &surface->width, &surface->height))
        surface->width = 0;
    g_known.viewport_valid = surface && surface->width;
    g_known.target = target;
    if (g_known.viewport_valid)
        g_known.viewport = {0, 0, surface->width, surface->height, 0.0f, 1.0f};
    return ImportRun::later;
}

// The queued call takes the reference and writes to the copied pointer.
ImportRun get_target(X86 *c, ImportPlan &plan) {
    check_foreign();
    Surface *known = arg(c, 1) ? nullptr : known_surface(g_known.bound_target);
    if (!known || !known->returned || !known->references || !copy(c, plan, 2, sizeof(uint32_t)))
        return ImportRun::now;
    ++known->borrowed;
    wr32(arg(c, 2), g_known.bound_target);
    return ImportRun::later;
}

void got_target(const uint32_t *args, uint32_t eax) {
    if (eax || args[1] || !args[2])
        return;
    const uint32_t surface = rd32(args[2]);
    if (!g_known.bound_target)
        g_known.bound_target = surface;
    if (Surface *known = g_known.bound_target == surface ? surface_at(surface) : nullptr)
        known->returned = true;
}

ImportRun release_surface(X86 *c, ImportPlan &plan) {
    check_foreign();
    Surface *known = known_surface(arg(c, 0));
    if (!known || !known->borrowed)
        return ImportRun::now;
    --known->borrowed;
    plan.eax = known->references;
    return ImportRun::later;
}

void surface_released(const uint32_t *args, uint32_t eax) {
    if (args[0] == g_known.bound_target && !eax)
        forget_targets();
    else if (Surface *surface = eax ? surface_at(args[0]) : nullptr)
        surface->references = eax;
    else
        g_known.surfaces.erase(args[0]);
}

// The new reference makes the next Release answer something else.
void got_level(const uint32_t *args, uint32_t eax) {
    forget_geometry();
    forget_levels();
    if (Surface *known = eax || !args[2] ? nullptr : known_surface(rd32(args[2])))
        known->references = 0;
}

ImportRun get_desc(X86 *c, ImportPlan &) {
    check_foreign();
    const uint32_t to = arg(c, 1);
    const Surface *known = known_surface(arg(c, 0));
    if (!known || !known->described || !to || !gm_fits(to, sizeof(SurfaceDesc)))
        return ImportRun::beside;
    std::memcpy(gm_ptr(to), known->desc.data(), sizeof(SurfaceDesc));
    return ImportRun::done;
}

void got_desc(const uint32_t *args, uint32_t eax) {
    if (eax || !args[1])
        return;
    if (Surface *surface = surface_at(args[0])) {
        std::memcpy(surface->desc.data(), gm_ptr(args[1]), sizeof(SurfaceDesc));
        surface->described = true;
    }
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
    if (v.x || v.y || v.min_z != 0.0f || v.max_z != 1.0f)
        return;
    if (Surface *target = surface_at(g_known.target)) {
        target->width = v.width;
        target->height = v.height;
    }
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

// True when the lock is answered here.
bool discard(X86 *c, ImportPlan &plan) {
    const uint32_t buffer = arg(c, 0), offset = arg(c, 1), to = arg(c, 3), flags = arg(c, 4);
    auto open = g_discarded.find(buffer);
    if (open != g_discarded.end() && open->second.foreign != import_queue_foreign_calls()) {
        finish_discard(buffer); // another thread may have unlocked it
        open = g_discarded.end();
    }
    const bool nested = open != g_discarded.end();
    if (!nested) {
        const auto known = g_buffers.find(buffer);
        if (!(flags & kLockDiscard) || known == g_buffers.end() || !discards_renamed() ||
            std::find(g_locked.begin(), g_locked.end(), buffer) != g_locked.end())
            return false;
        if (d3d9_buffer_id(buffer) != known->second.first) {
            g_buffers.erase(known);
            return false;
        }
    }
    const uint32_t total = nested ? open->second.size : g_buffers[buffer].second;
    const uint32_t size = arg(c, 2) || offset > total ? arg(c, 2) : total - offset;
    if (offset > total || size > total - offset || !to || !gm_fits(to, 4) ||
        (flags & ~kLockKnown) || ((flags & kLockReadOnly) && (flags & kLockDiscard))) {
        plan.eax = kInvalidCall;
        return nested;
    }
    if (!nested) {
        const uint32_t block = take_block(total);
        if (!block)
            return false;
        const Discarded fresh{g_buffers[buffer].first,     total, block, total, 0, 0,
                              import_queue_foreign_calls()};
        if (g_spare_discarded) {
            g_spare_discarded.key() = buffer;
            g_spare_discarded.mapped() = fresh;
            open = g_discarded.insert(std::move(g_spare_discarded)).position;
        } else {
            open = g_discarded.insert({buffer, fresh}).first;
        }
    }
    Discarded &lock = open->second;
    ++lock.count;
    if (!(flags & kLockReadOnly)) {
        lock.start = std::min(lock.start, offset);
        lock.end = std::max(lock.end, offset + size);
    }
    wr32(to, lock.block + offset);
    return true;
}

// Queued draws read the unlocked contents, which a new lock leaves alone.
ImportRun lock(X86 *c, ImportPlan &plan) {
    if (discard(c, plan))
        return ImportRun::done;
    const auto unlock = g_unlocks.find(arg(c, 0));
    plan.after = unlock != g_unlocks.end() ? unlock->second : 0;
    return ImportRun::beside;
}

void locked(const uint32_t *args, uint32_t eax) {
    if (eax)
        return;
    g_locked.push_back(args[0]);
    if (args[4] & kLockDiscard)
        if (const uint32_t size = d3d9_shadow_buffer_size(args[0]))
            g_buffers[args[0]] = {d3d9_buffer_id(args[0]), size};
}

ImportRun unlock(X86 *c, ImportPlan &plan) {
    if (const auto open = g_discarded.find(arg(c, 0)); open != g_discarded.end()) {
        if (--open->second.count == 0)
            finish_discard(arg(c, 0));
        return ImportRun::done;
    }
    plan.position = &g_unlocks[arg(c, 0)];
    const auto lock = std::find(g_locked.begin(), g_locked.end(), arg(c, 0));
    if (lock != g_locked.end())
        g_locked.erase(lock);
    return ImportRun::later;
}

ImportRun release_buffer(X86 *c, ImportPlan &) {
    const uint32_t buffer = arg(c, 0);
    if (g_discarded.count(buffer) ||
        std::find(g_locked.begin(), g_locked.end(), buffer) != g_locked.end() ||
        !d3d9_buffer_last_reference(buffer))
        return ImportRun::now;
    flush_geometry(); // the device keeps a buffer alive that is bound
    g_buffers.erase(buffer);
    return ImportRun::later;
}

ImportRun lock_rect(X86 *c, ImportPlan &plan) {
    check_foreign();
    const uint32_t out = arg(c, 2), rect = arg(c, 3), flags = arg(c, 4);
    const auto known = g_levels.find(arg(c, 0));
    if (known == g_levels.end() || !known->second.copy)
        return ImportRun::now;
    Level &level = known->second;
    if (level.open) {
        plan.eax = kInvalidCall;
        return ImportRun::done;
    }
    uint32_t region[] = {0, 0, level.info.width, level.info.height};
    if (rect && gm_fits(rect, sizeof region))
        std::memcpy(region, gm_ptr(rect), sizeof region);
    std::memcpy(level.rect, region, sizeof region);
    const bool usable = !arg(c, 1) && !(flags & ~kRectLockKnown) && out && gm_fits(out, 8) &&
                        region[0] < region[2] && region[2] <= level.info.width &&
                        region[1] < region[3] && region[3] <= level.info.height &&
                        d3d9_texture_id(arg(c, 0)) == level.info.id;
    level.block = usable ? take_block(level.block_bytes()) : 0;
    if (!level.block) {
        forget_level(known);
        return ImportRun::now;
    }
    level.open = true;
    level.read_only = (flags & kLockReadOnly) != 0;
    wr32(out, level.pitch);
    wr32(out + 4, level.copy + level.offset());
    return ImportRun::done;
}

void rect_locked(const uint32_t *args, uint32_t eax) {
    if (eax || args[1] || (args[4] & ~kRectLockKnown) || !discards_renamed() ||
        g_levels.size() >= 16)
        return;
    D3d9Level info;
    if (!d3d9_texture_level(args[0], &info))
        return;
    if (g_once_locked.size() > 4096)
        g_once_locked.clear();
    uint32_t &seen = g_once_locked[args[0]];
    if (seen != info.id) {
        seen = info.id;
        return;
    }
    Level level;
    level.info = info;
    level.pitch = rd32(args[2]);
    if (args[3])
        for (uint32_t n = 0; n < 2; ++n)
            level.rect[n] = rd32(args[3] + n * 4);
    if (level.pitch < info.width * info.texel ||
        uint64_t(level.pitch) * info.height > kMaxLevelBytes)
        return;
    level.learn_from = rd32(args[2] + 4) - level.offset();
    if (gm_fits(level.learn_from, level.bytes()))
        g_levels[args[0]] = level;
}

ImportRun unlock_rect(X86 *c, ImportPlan &) {
    const auto known = g_levels.find(arg(c, 0));
    if (known == g_levels.end())
        return ImportRun::now;
    Level &level = known->second;
    if (!level.copy) {
        level.copy = arg(c, 1) ? 0 : take_block(level.bytes());
        if (level.copy)
            std::memcpy(gm_ptr(level.copy), gm_ptr(level.learn_from), level.bytes());
        else
            g_levels.erase(known);
        return ImportRun::now;
    }
    if (!level.open)
        return ImportRun::now;
    if (!level.read_only) {
        const uint32_t row = level.row(), from = level.copy + level.offset();
        for (uint32_t n = 0; n < level.rect[3] - level.rect[1]; ++n)
            std::memcpy(gm_ptr(level.block + kRectBlockHeader + n * row),
                        gm_ptr(from + n * level.pitch), row);
        const uint32_t args[] = {arg(c, 0),     level.info.id, level.block,   level.rect[0],
                                 level.rect[1], level.rect[2], level.rect[3], row};
        static constexpr ImportQueueTarget target{d3d9_replace_rect, "texture contents"};
        import_queue_push_own(&target, args, 8);
    }
    release_block(level.block, level.block_bytes());
    level.open = false;
    if (level.stale)
        forget_level(known);
    return ImportRun::done;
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

void changed_geometry(const uint32_t *, uint32_t) {
    forget_geometry();
}

void changed_levels(const uint32_t *, uint32_t) {
    forget_levels();
}

void changed_contents(const uint32_t *, uint32_t) {
    forget_geometry();
    forget_levels();
}

void changed_textures(const uint32_t *, uint32_t) {
    forget_targets();
    forget_levels();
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

// Calls that touch nothing but the graphics layer's own state.
constexpr ImportPlanner graphics(ImportRun (*plan)(X86 *, ImportPlan &),
                                 void (*ran)(const uint32_t *, uint32_t) = nullptr) {
    return {plan, ran, false, true};
}

const Rule kRules[] = {
    {"IDirect3DDevice9::SetStreamSource", {set_stream}},
    {"IDirect3DDevice9::SetStreamSourceFreq", {set_frequency}},
    {"IDirect3DDevice9::SetIndices", {set_indices}},
    {"IDirect3DDevice9::SetVertexDeclaration", graphics(ImportPlanner::later)},
    {"IDirect3DDevice9::SetFVF", {ImportPlanner::later}},
    {"IDirect3DDevice9::SetVertexShader", graphics(ImportPlanner::later)},
    {"IDirect3DDevice9::SetPixelShader", graphics(ImportPlanner::later)},
    {"IDirect3DDevice9::SetTexture", graphics(ImportPlanner::later)},
    {"IDirect3DDevice9::SetRenderState", graphics(ImportPlanner::later)},
    {"IDirect3DDevice9::SetSamplerState", graphics(ImportPlanner::later)},
    {"IDirect3DDevice9::SetTextureStageState", graphics(ImportPlanner::later)},
    {"IDirect3DDevice9::SetDepthStencilSurface", {ImportPlanner::later}},
    {"IDirect3DDevice9::SetScissorRect", graphics(with_block<1, 16>)},
    {"IDirect3DDevice9::SetTransform", graphics(with_block<2, 64>)},
    {"IDirect3DDevice9::SetVertexShaderConstantF", graphics(with_array<2, 3, 16>)},
    {"IDirect3DDevice9::SetPixelShaderConstantF", graphics(with_array<2, 3, 16>)},
    {"IDirect3DDevice9::SetViewport", graphics(set_viewport)},
    {"IDirect3DDevice9::GetViewport", {get_viewport, got_viewport}},
    {"IDirect3DDevice9::SetRenderTarget", {set_target}},
    {"IDirect3DDevice9::GetRenderTarget", {get_target, got_target}},
    {"IDirect3DSurface9::GetDesc", {get_desc, got_desc}},
    {"IDirect3DSurface9::Release", {release_surface, surface_released}},
    {"IDirect3DVertexBuffer9::Release", {release_buffer, changed_geometry}},
    {"IDirect3DIndexBuffer9::Release", {release_buffer, changed_geometry}},
    {"IDirect3DTexture9::GetSurfaceLevel", {nullptr, got_level}},
    {"IDirect3DTexture9::GetLevelDesc", {beside}},
    {"IDirect3DTexture9::GetLevelCount", {beside}},
    {"IDirect3DTexture9::LockRect", {lock_rect, rect_locked}},
    {"IDirect3DTexture9::UnlockRect", {unlock_rect}},
    {"IDirect3DSurface9::UnlockRect", {nullptr, changed_levels}},
    {"IDirect3DDevice9::CreateVertexBuffer", {nullptr, changed_geometry}},
    {"IDirect3DDevice9::CreateIndexBuffer", {nullptr, changed_geometry}},
    {"IDirect3DDevice9::TestCooperativeLevel", {test_device, device_tested}},
    {"IDirect3DDevice9::BeginScene", {ImportPlanner::later}},
    {"IDirect3DDevice9::EndScene", {ImportPlanner::later}},
    {"IDirect3DDevice9::Clear", {clear}},
    {"IDirect3DDevice9::StretchRect", {stretch}},
    {"IDirect3DDevice9::DrawPrimitive", graphics(draw)},
    {"IDirect3DDevice9::DrawIndexedPrimitive", graphics(draw)},
    {"IDirect3DDevice9::Present", {present, nullptr, true}},
    {"IDirect3DVertexBuffer9::Lock", {lock, locked}},
    {"IDirect3DIndexBuffer9::Lock", {lock, locked}},
    {"IDirect3DVertexBuffer9::Unlock", {unlock}},
    {"IDirect3DIndexBuffer9::Unlock", {unlock}},
    {"ID3DXEffect::SetTechnique", graphics(set_technique, technique_set)},
    {"ID3DXEffect::SetTexture", graphics(set_value, learn_handle)},
    {"ID3DXEffect::SetFloat", graphics(set_value, learn_handle)},
    {"ID3DXEffect::SetInt", graphics(set_value, learn_handle)},
    {"ID3DXEffect::SetBool", graphics(set_value, learn_handle)},
    {"ID3DXEffect::SetValue", graphics(set_blocks<1>, learn_handle)},
    {"ID3DXEffect::SetFloatArray", graphics(set_blocks<4>, learn_handle)},
    {"ID3DXEffect::SetIntArray", graphics(set_blocks<4>, learn_handle)},
    {"ID3DXEffect::SetBoolArray", graphics(set_blocks<4>, learn_handle)},
    {"ID3DXEffect::SetVector", graphics(set_block<16>, learn_handle)},
    {"ID3DXEffect::SetVectorArray", graphics(set_blocks<16>, learn_handle)},
    {"ID3DXEffect::SetMatrix", graphics(set_block<64>, learn_handle)},
    {"ID3DXEffect::SetMatrixArray", graphics(set_blocks<64>, learn_handle)},
    {"ID3DXEffect::SetMatrixTranspose", graphics(set_block<64>, learn_handle)},
    {"ID3DXEffect::SetMatrixTransposeArray", graphics(set_blocks<64>, learn_handle)},
    {"ID3DXEffect::Begin", graphics(begin, began)},
    {"ID3DXEffect::BeginPass", graphics(ImportPlanner::later)},
    {"ID3DXEffect::CommitChanges", graphics(ImportPlanner::later)},
    {"ID3DXEffect::EndPass", graphics(ImportPlanner::later)},
    {"ID3DXEffect::End", graphics(ImportPlanner::later)},
    {"ID3DXEffect::SetStateManager", {nullptr, manager_set}},
};

const ImportPlanner *find(const char *, const char *name) {
    static const ImportPlanner plain, geometry{nullptr, changed_geometry},
        contents{nullptr, changed_contents}, textures{nullptr, changed_textures},
        all{nullptr, changed_all};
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
    for (const char *kept :
         {"Release", "CreateTexture", "CreateRenderTarget", "CreateDepthStencilSurface",
          "CreateVertexDeclaration", "CreateVertexShader", "CreatePixelShader", "CreateQuery",
          "GetData", "Issue"})
        if (method == kept)
            return &geometry;
    // Neither the render target nor the viewport is theirs to change.
    for (const char *kept :
         {"CheckDeviceFormat", "D3DXLoadSurfaceFromSurface", "D3DXGetImageInfoFromFileInMemory",
          "D3DXCreateTextureFromFileInMemoryEx"})
        if (method == kept)
            return &contents;
    return &textures;
}

} // namespace

void d3d9_queue_register() {
    import_queue_set_planners(find);
    import_queue_set_flush([] {
        check_foreign();
        flush_geometry();
    });
}
