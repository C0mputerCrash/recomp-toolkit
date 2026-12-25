#include "render_pipe.h"
#include "shader_merged.h"

#include "platform/os.h"
#include "runtime/win32.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <new>
#include <type_traits>

namespace d3d9_deko {

enum class RenderPipe::Kind : std::uint32_t {
    skip,
    draw,
    draw_inline,
    clear,
    present,
    color_fill,
    stretch_rect,
    release,
    issue_query,
    release_query,
    create,
    erase,
    lod,
    update_buffer,
    replace_buffer,
    write_subresource,
};

struct RenderPipe::Record {
    std::uint32_t bytes = 0; // with this header
    Kind kind = Kind::skip;
};

namespace {

constexpr std::size_t kRingBytes = 8u << 20;
constexpr std::size_t kAlign = 16;
// While the renderer keeps up, only this much of the ring is used and stays in the cache.
constexpr std::size_t kNearBytes = 256u << 10;
constexpr std::size_t kLookBytes = 32u << 10; // how often the caller looks where it is
// A sleeping renderer is woken for this much work, not for every call.
constexpr std::size_t kWakeBytes = 32u << 10;
// Longer contents travel in memory of their own.
constexpr std::size_t kInlineBytes = 256u << 10;
// Whole buffers from here on are shared instead of copied.
constexpr std::size_t kSharedBytes = 16u << 10;
constexpr std::size_t kStackBytes = 8u << 20; // a draw may compile a shader

using Bytes = std::vector<std::uint8_t>;

struct OptionalView {
    bool present = false;
    d3d9_gl::D3d9ColorView view{};
    const d3d9_gl::D3d9ColorView *get() const {
        return present ? &view : nullptr;
    }
};
struct OptionalRect {
    bool present = false;
    Rect rect{};
    const Rect *get() const {
        return present ? &rect : nullptr;
    }
};
OptionalView optional(const d3d9_gl::D3d9ColorView *view) {
    return view ? OptionalView{true, *view} : OptionalView{};
}
OptionalRect optional(const Rect *rect) {
    return rect ? OptionalRect{true, *rect} : OptionalRect{};
}

template <typename T> void put(std::uint8_t *&at, const T &value) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(at, &value, sizeof value);
    at += sizeof value;
}
template <typename T> T take(const std::uint8_t *&at) {
    static_assert(std::is_trivially_copyable_v<T>);
    T value;
    std::memcpy(&value, at, sizeof value);
    at += sizeof value;
    return value;
}

inline void relax() {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

template <class Done> bool spin(Done done) {
    for (unsigned round = 0; round < 64; ++round) {
        if (done())
            return true;
        for (unsigned n = 0; n < 16; ++n)
            relax();
    }
    return done();
}

} // namespace

std::unique_ptr<RenderPipe> RenderPipe::create(d3d9_gl::NativeD3d9Device &device,
                                               std::uint32_t width, std::uint32_t height,
                                               std::uint32_t color, std::uint32_t depth,
                                               std::string &error) {
    std::unique_ptr<RenderPipe> pipe(new RenderPipe(device));
    pipe->renderer_ = Renderer::create(width, height, color, depth, error);
    if (!pipe->renderer_)
        return {};
    const char *split = os_getenv("RECOMP_RENDER_SPLIT");
    if (split && split[0] == '1' && !pipe->start())
        LOGW("d3d9: the renderer stays on the caller's thread");
    return pipe;
}

RenderPipe::~RenderPipe() {
    stop();
}

bool RenderPipe::start() {
    const char *metrics = os_getenv("RECOMP_DEKO3D_METRICS");
    metrics_ = metrics && metrics[0] == '1';
    ring_.reset(new (std::nothrow) std::uint8_t[kRingBytes]);
    if (!ring_)
        return false;
    thread_ = os_thread_create(run, this, kStackBytes);
    if (!thread_)
        return false;
    device_.resources().follow(this);
    LOGW("d3d9: the renderer runs on its own thread");
    return true;
}

void RenderPipe::stop() {
    if (!thread_)
        return;
    device_.resources().follow(nullptr);
    drain();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_.store(true);
        work_.notify_one();
    }
    os_thread_join(thread_);
    thread_ = nullptr;
}

bool RenderPipe::restart(std::uint32_t width, std::uint32_t height, std::uint32_t color,
                         std::uint32_t depth, std::string &error) {
    if (thread_) {
        drain();
        mirror_.state() = d3d9_gl::NativeDeviceState{};
        writer_ = {};
        held_ = {};
        failed_.store(false);
    }
    renderer_.reset();
    renderer_ = Renderer::create(width, height, color, depth, error);
    return bool(renderer_);
}

// Contiguous room for the contents of one record.
std::uint8_t *RenderPipe::begin(Kind kind, std::size_t bytes) {
    const std::size_t total = sizeof(Record) + bytes + kAlign;
    std::size_t offset = std::size_t(written_ % kRingBytes);
    const std::size_t rest = kRingBytes - offset;
    bool again = false;
    if (written_ >= look_at_) {
        look_at_ = written_ + kLookBytes;
        tail_seen_ = tail_.load(std::memory_order_acquire);
        again = offset >= kNearBytes && written_ - tail_seen_ <= kNearBytes / 2;
    }
    const std::size_t skip = again || total > rest ? rest : 0;
    if (written_ + skip + total - tail_seen_ > kRingBytes) {
        tail_seen_ = tail_.load(std::memory_order_acquire);
        if (written_ + skip + total - tail_seen_ > kRingBytes) {
            wait_until(std::min<std::uint64_t>(written_, written_ + skip + total - kRingBytes +
                                                             kRingBytes / 4),
                       full_ns_);
            tail_seen_ = tail_.load(std::memory_order_acquire);
        }
    }
    if (skip) {
        const Record filler{std::uint32_t(rest), Kind::skip};
        std::memcpy(ring_.get() + offset, &filler, sizeof filler);
        written_ += rest;
        offset = 0;
    }
    begun_ = written_;
    std::uint8_t *at = ring_.get() + offset;
    put(at, Record{0, kind});
    return at;
}

void RenderPipe::end(const std::uint8_t *at, bool urgent) {
    std::uint8_t *record = ring_.get() + std::size_t(begun_ % kRingBytes);
    const std::uint32_t bytes = std::uint32_t((at - record + kAlign - 1) & ~(kAlign - 1));
    std::memcpy(record, &bytes, sizeof bytes);
    written_ = begun_ + bytes;
    head_.store(written_);
    if (sleeps_.load() &&
        (urgent || written_ - tail_.load(std::memory_order_relaxed) >= kWakeBytes)) {
        std::lock_guard<std::mutex> lock(mutex_);
        work_.notify_one();
    }
}

void RenderPipe::wait_until(std::uint64_t position, std::atomic<std::uint64_t> &waited) {
    const auto done = [&] { return tail_.load(std::memory_order_acquire) >= position; };
    if (done())
        return;
    const std::uint64_t start = os_monotonic_ns();
    SchedRenderWait release;
    if (sleeps_.load()) {
        std::lock_guard<std::mutex> lock(mutex_);
        work_.notify_one();
    }
    if (!spin(done)) {
        std::unique_lock<std::mutex> lock(mutex_);
        wanted_.store(position);
        while (tail_.load() < position && !ended_.load())
            progress_.wait_for(lock, std::chrono::milliseconds(4));
        wanted_.store(0);
    }
    waited.fetch_add(os_monotonic_ns() - start, std::memory_order_relaxed);
}

void RenderPipe::drain() {
    wait_until(written_, drain_ns_);
}

bool RenderPipe::draw(const d3d9_gl::NativeDeviceState &state,
                      const d3d9_gl::BoundDrawRequest &request, std::string &error) {
    if (!thread_)
        return renderer_->draw(device_, request, error);
    std::uint8_t *at = begin(Kind::draw, sizeof request + writer_.max_bytes);
    put(at, request);
    end(writer_.write(state, device_.state(), at));
    return true;
}

bool RenderPipe::draw_inline(const d3d9_gl::NativeDeviceState &state,
                             const d3d9_gl::InlineDrawRequest &request,
                             const std::uint8_t *vertices, std::size_t vertex_bytes,
                             const std::uint8_t *indices, std::size_t index_bytes,
                             std::string &error) {
    if (!thread_)
        return renderer_->draw_inline(device_, request, vertices, vertex_bytes, indices,
                                      index_bytes, error);
    const std::size_t bytes = vertex_bytes + index_bytes;
    const bool own = bytes > kInlineBytes;
    std::uint8_t *at = begin(Kind::draw_inline,
                             sizeof request + 64 + writer_.max_bytes + kAlign + (own ? 0 : bytes));
    put(at, request);
    put(at, vertex_bytes);
    put(at, index_bytes);
    if (own) {
        auto storage = std::make_unique<Bytes>();
        storage->reserve(bytes);
        storage->insert(storage->end(), vertices, vertices + vertex_bytes);
        storage->insert(storage->end(), indices, indices + index_bytes);
        put(at, storage.release());
    }
    at = writer_.write(state, device_.state(), at);
    if (!own) {
        at += (kAlign - (at - ring_.get()) % kAlign) % kAlign;
        if (vertex_bytes)
            std::memcpy(at, vertices, vertex_bytes);
        at += vertex_bytes;
        if (index_bytes)
            std::memcpy(at, indices, index_bytes);
        at += index_bytes;
    }
    end(at);
    return true;
}

bool RenderPipe::clear(const d3d9_gl::NativeDeviceState &state, std::uint32_t flags,
                       std::uint32_t color, float depth, std::uint32_t stencil, const Rect *rects,
                       std::size_t count, std::string &error) {
    if (!thread_)
        return renderer_->clear(device_, flags, color, depth, stencil, rects, count, error);
    std::uint8_t *at = begin(Kind::clear, 64 + count * sizeof(Rect) + writer_.max_bytes);
    put(at, flags);
    put(at, color);
    put(at, depth);
    put(at, stencil);
    put(at, count);
    for (std::size_t n = 0; n < count; ++n)
        put(at, rects[n]);
    end(writer_.write(state, device_.state(), at));
    return true;
}

bool RenderPipe::present(std::string &error) {
    if (!thread_)
        return renderer_->present(error);
    // The renderer may be one frame behind, not more.
    wait_until(last_present_, frame_ns_);
    if (failed_.load()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error = failure_;
        return false;
    }
    end(begin(Kind::present, 0), true);
    last_present_ = written_;
    return true;
}

bool RenderPipe::color_fill(const d3d9_gl::D3d9ColorView *target, const Rect *rect,
                            std::uint32_t color, std::string &error) {
    if (!thread_)
        return renderer_->color_fill(device_.resources(), target, rect, color, error);
    std::uint8_t *at = begin(Kind::color_fill, 256);
    put(at, optional(target));
    put(at, optional(rect));
    put(at, color);
    end(at);
    return true;
}

bool RenderPipe::stretch_rect(const d3d9_gl::D3d9ColorView *source, const Rect *source_rect,
                              const d3d9_gl::D3d9ColorView *target, const Rect *target_rect,
                              std::uint32_t filter, std::string &error) {
    if (!thread_)
        return renderer_->stretch_rect(device_.resources(), source, source_rect, target,
                                       target_rect, filter, error);
    std::uint8_t *at = begin(Kind::stretch_rect, 512);
    put(at, optional(source));
    put(at, optional(source_rect));
    put(at, optional(target));
    put(at, optional(target_rect));
    put(at, filter);
    end(at);
    return true;
}

bool RenderPipe::read_color(const d3d9_gl::D3d9ColorView *source, std::uint32_t &width,
                            std::uint32_t &height, std::uint32_t &format,
                            std::vector<std::uint8_t> &pixels, std::string &error) {
    if (thread_)
        drain();
    return renderer_->read_color((thread_ ? mirror_ : device_).resources(), source, width, height,
                                 format, pixels, error);
}

bool RenderPipe::issue_query(std::uint32_t handle, std::uint32_t kind, std::uint32_t flags,
                             std::string &error) {
    if (!thread_)
        return renderer_->issue_query(handle, kind, flags, error);
    std::uint8_t *at = begin(Kind::issue_query, 16);
    put(at, handle);
    put(at, kind);
    put(at, flags);
    end(at);
    return true;
}

bool RenderPipe::query_data(std::uint32_t handle, std::uint32_t kind, bool flush, bool &ready,
                            std::uint32_t &value, std::string &error) {
    if (thread_)
        drain();
    return renderer_->query_data(handle, kind, flush, ready, value, error);
}

void RenderPipe::release_query(std::uint32_t handle) {
    if (!thread_)
        return renderer_->release_query(handle);
    std::uint8_t *at = begin(Kind::release_query, 16);
    put(at, handle);
    end(at);
}

void RenderPipe::release(std::uint32_t resource) {
    if (!thread_)
        return renderer_->release(resource);
    std::uint8_t *at = begin(Kind::release, 16);
    put(at, resource);
    end(at);
}

void RenderPipe::created(std::uint32_t id, const d3d9_gl::NativeResourceDescriptor &descriptor) {
    std::uint8_t *at = begin(Kind::create, 128);
    put(at, id);
    put(at, descriptor);
    end(at);
}

void RenderPipe::erased(std::uint32_t id) {
    std::uint8_t *at = begin(Kind::erase, 16);
    put(at, id);
    end(at);
}

void RenderPipe::lod_changed(std::uint32_t id, std::uint32_t value) {
    std::uint8_t *at = begin(Kind::lod, 16);
    put(at, id);
    put(at, value);
    end(at);
}

void RenderPipe::buffer_updated(std::uint32_t id, std::size_t offset, const std::uint8_t *bytes,
                                std::size_t size,
                                const std::shared_ptr<std::vector<std::uint8_t>> &storage) {
    // Sharing the storage makes the next partial update copy all of it once, so
    // only whole buffers are shared and parts are sent piece by piece.
    if (size == storage->size() && size >= kSharedBytes) {
        std::uint8_t *at = begin(Kind::replace_buffer, 32);
        put(at, id);
        put(at, new std::shared_ptr<std::vector<std::uint8_t>>(storage));
        end(at);
        shared_bytes_.fetch_add(storage->size(), std::memory_order_relaxed);
        return;
    }
    while (size) {
        const std::size_t piece = std::min(size, kInlineBytes);
        std::uint8_t *at = begin(Kind::update_buffer, 32 + piece);
        put(at, id);
        put(at, offset);
        put(at, piece);
        std::memcpy(at, bytes, piece);
        end(at + piece);
        offset += piece;
        bytes += piece;
        size -= piece;
    }
}

void RenderPipe::subresource_written(
    std::uint32_t id, const d3d9_gl::NativeSubresourceDescriptor &subresource,
    const std::shared_ptr<const std::vector<std::uint8_t>> &bytes) {
    std::uint8_t *at = begin(Kind::write_subresource, 128);
    put(at, id);
    put(at, subresource);
    put(at, new std::shared_ptr<const std::vector<std::uint8_t>>(bytes));
    end(at);
    shared_bytes_.fetch_add(bytes->size(), std::memory_order_relaxed);
}

void *RenderPipe::run(void *pipe) {
    static_cast<RenderPipe *>(pipe)->loop();
    return nullptr;
}

void RenderPipe::loop() {
    os_thread_spread(1);
    const char *lead = os_getenv("RECOMP_RENDER_THREAD_PRIORITY");
    if (!lead || lead[0] != '0')
        os_thread_lead();
    token_ = os_thread_cpu_token();
    std::uint64_t tail = 0;
    while (true) {
        if (head_.load(std::memory_order_acquire) == tail) {
            if (held_.count) {
                const std::uint64_t start = os_monotonic_ns();
                const bool more = !wanted_.load() && spin([&] {
                    return head_.load(std::memory_order_acquire) != tail;
                });
                idle_ns_.fetch_add(os_monotonic_ns() - start, std::memory_order_relaxed);
                if (more)
                    continue;
                flush();
                played(tail);
                continue;
            }
            // Without a caller left, nobody may join this thread either.
            if (stopping_.load() || sched_exit_begun())
                break;
            wait_for_records(tail);
            continue;
        }
        const std::uint8_t *from = ring_.get() + std::size_t(tail % kRingBytes);
        const auto record = take<Record>(from);
        if (record.kind != Kind::skip) {
            play(record, from);
            records_.fetch_add(1, std::memory_order_relaxed);
        } else {
            skipped_.fetch_add(record.bytes, std::memory_order_relaxed);
        }
        tail += record.bytes;
        // Who waits for the end of the ring wants the held draws done as well.
        if (!held_.count)
            played(tail);
    }
    ended_.store(true);
}

void RenderPipe::played(std::uint64_t tail) {
    tail_.store(tail);
    const std::uint64_t wanted = wanted_.load();
    if (wanted && tail >= wanted) {
        std::lock_guard<std::mutex> lock(mutex_);
        wanted_.store(0);
        progress_.notify_all();
    }
}

void RenderPipe::wait_for_records(std::uint64_t tail) {
    const std::uint64_t start = os_monotonic_ns();
    if (!spin([&] { return head_.load(std::memory_order_acquire) != tail; })) {
        naps_.fetch_add(1, std::memory_order_relaxed);
        std::unique_lock<std::mutex> lock(mutex_);
        sleeps_.store(true);
        while (head_.load() == tail && !stopping_.load() && !sched_exit_begun())
            work_.wait_for(lock, std::chrono::milliseconds(2));
        sleeps_.store(false);
    }
    idle_ns_.fetch_add(os_monotonic_ns() - start, std::memory_order_relaxed);
}

void RenderPipe::check(bool ok, const char *what, const std::string &error) {
    if (ok || complaints_ >= 32)
        return;
    ++complaints_;
    LOGW("d3d9: deko3d %s failed: %s", what, error.c_str());
}

// Adds the bound state's values to those of the held draws.
void RenderPipe::hold() {
    const auto &constants = mirror_.state().snapshot().vertex_float_constants;
    for (const auto n : *held_.registers)
        held_.values.insert(held_.values.end(), constants.data() + n * 4,
                            constants.data() + n * 4 + 4);
    ++held_.count;
}

bool RenderPipe::merge(const d3d9_gl::BoundDrawRequest &request, const std::uint8_t *from) {
    const auto &held = held_.request;
    if (!held_.count || held_.count == merged_draws_limit || request.type != held.type ||
        request.primitive_count != held.primitive_count || request.indexed != held.indexed ||
        request.start != held.start || request.base_vertex != held.base_vertex ||
        request.min_vertex != held.min_vertex || request.num_vertices != held.num_vertices ||
        !mirror_.state().changes_only(from, held_.mask))
        return false;
    mirror_.state().read_changes(from);
    hold();
    return true;
}

void RenderPipe::flush() {
    const auto count = held_.count;
    if (!count)
        return;
    held_.count = 0;
    std::string error;
    if (count > 1) {
        if (renderer_->draw_merged(mirror_, held_.request, {held_.values.data(), count}, error)) {
            merged_.fetch_add(count - 1, std::memory_order_relaxed);
            return;
        }
        error.clear();
    }
    const float *values = held_.values.data();
    for (std::uint32_t n = 0; n < count; ++n) {
        if (count > 1)
            for (const auto index : *held_.registers) {
                mirror_.state().set_float_constants(false, index, values, 1);
                values += 4;
            }
        check(renderer_->draw(mirror_, held_.request, error), "draw", error);
    }
}

void RenderPipe::play(const Record &record, const std::uint8_t *from) {
    std::string error;
    auto &resources = mirror_.resources();
    if (record.kind != Kind::draw)
        flush();
    switch (record.kind) {
    case Kind::skip:
        break;
    case Kind::draw: {
        const auto request = take<d3d9_gl::BoundDrawRequest>(from);
        if (merge(request, from))
            break;
        flush();
        mirror_.state().read_changes(from);
        if (const auto *registers = renderer_->merged_registers(mirror_)) {
            if (held_.registers != registers) {
                held_.registers = registers;
                held_.mask = {};
                for (const auto n : *registers)
                    held_.mask[n / 64] |= std::uint64_t{1} << (n % 64);
            }
            held_.request = request;
            held_.values.clear();
            hold();
            break;
        }
        check(renderer_->draw(mirror_, request, error), "draw", error);
        break;
    }
    case Kind::draw_inline: {
        const auto request = take<d3d9_gl::InlineDrawRequest>(from);
        const auto vertex_bytes = take<std::size_t>(from), index_bytes = take<std::size_t>(from);
        std::unique_ptr<Bytes> own;
        if (vertex_bytes + index_bytes > kInlineBytes)
            own.reset(take<Bytes *>(from));
        from = mirror_.state().read_changes(from);
        if (!own)
            from += (kAlign - (from - ring_.get()) % kAlign) % kAlign;
        const std::uint8_t *data = own ? own->data() : from;
        check(renderer_->draw_inline(mirror_, request, data, vertex_bytes, data + vertex_bytes,
                                     index_bytes, error),
              "inline draw", error);
        break;
    }
    case Kind::clear: {
        const auto flags = take<std::uint32_t>(from), color = take<std::uint32_t>(from);
        const auto depth = take<float>(from);
        const auto stencil = take<std::uint32_t>(from);
        std::vector<Rect> rects(take<std::size_t>(from));
        for (auto &rect : rects)
            rect = take<Rect>(from);
        mirror_.state().read_changes(from);
        check(renderer_->clear(mirror_, flags, color, depth, stencil, rects.data(), rects.size(),
                               error),
              "clear", error);
        break;
    }
    case Kind::present:
        if (!renderer_->present(error)) {
            check(false, "present", error);
            std::lock_guard<std::mutex> lock(mutex_);
            failure_ = error;
            failed_.store(true);
        }
        if (metrics_)
            report();
        break;
    case Kind::color_fill: {
        const auto target = take<OptionalView>(from);
        const auto rect = take<OptionalRect>(from);
        check(renderer_->color_fill(resources, target.get(), rect.get(), take<std::uint32_t>(from),
                                    error),
              "color fill", error);
        break;
    }
    case Kind::stretch_rect: {
        const auto source = take<OptionalView>(from);
        const auto source_rect = take<OptionalRect>(from);
        const auto target = take<OptionalView>(from);
        const auto target_rect = take<OptionalRect>(from);
        check(renderer_->stretch_rect(resources, source.get(), source_rect.get(), target.get(),
                                      target_rect.get(), take<std::uint32_t>(from), error),
              "stretch", error);
        break;
    }
    case Kind::release:
        renderer_->release(take<std::uint32_t>(from));
        break;
    case Kind::issue_query: {
        const auto handle = take<std::uint32_t>(from), kind = take<std::uint32_t>(from);
        check(renderer_->issue_query(handle, kind, take<std::uint32_t>(from), error), "query",
              error);
        break;
    }
    case Kind::release_query:
        renderer_->release_query(take<std::uint32_t>(from));
        break;
    case Kind::create: {
        const auto id = take<std::uint32_t>(from);
        check(resources.create(id, take<d3d9_gl::NativeResourceDescriptor>(from)), "shadow", error);
        break;
    }
    case Kind::erase:
        resources.erase(take<std::uint32_t>(from));
        break;
    case Kind::lod: {
        const auto id = take<std::uint32_t>(from);
        std::uint32_t previous = 0;
        resources.set_texture_lod(id, take<std::uint32_t>(from), previous);
        break;
    }
    case Kind::update_buffer: {
        const auto id = take<std::uint32_t>(from);
        const auto offset = take<std::size_t>(from), size = take<std::size_t>(from);
        check(resources.update_buffer(id, offset, from, size), "buffer update", error);
        break;
    }
    case Kind::replace_buffer: {
        const auto id = take<std::uint32_t>(from);
        const std::unique_ptr<std::shared_ptr<Bytes>> storage(take<std::shared_ptr<Bytes> *>(from));
        check(resources.replace_buffer(id, std::move(*storage)), "buffer update", error);
        break;
    }
    case Kind::write_subresource: {
        const auto id = take<std::uint32_t>(from);
        const auto subresource = take<d3d9_gl::NativeSubresourceDescriptor>(from);
        const std::unique_ptr<std::shared_ptr<const Bytes>> bytes(
            take<std::shared_ptr<const Bytes> *>(from));
        check(resources.write_subresource(id, subresource, std::move(*bytes)), "texture update",
              error);
        break;
    }
    }
}

void RenderPipe::report() {
    const std::uint64_t now = os_monotonic_ns();
    if (!reported_at_) {
        reported_at_ = now;
        reported_cpu_ = os_thread_cpu_ns(token_);
        return;
    }
    if (++reported_frames_ < 120 && now - reported_at_ < 5000000000ull)
        return;
    const std::uint64_t cpu = os_thread_cpu_ns(token_), tail = tail_.load();
    const double frames = double(reported_frames_), ms = 1e6 * frames;
    std::fprintf(
        stderr,
        "[render-split] frames=%llu wall_ms=%.3f cpu_ms=%.3f idle_ms=%.3f naps=%.1f "
        "records=%.1f merged=%.1f kb=%.1f shared_kb=%.1f caller_waits_ms: frame=%.3f full=%.3f "
        "result=%.3f\n",
        (unsigned long long)reported_frames_, double(now - reported_at_) / ms,
        double(cpu - reported_cpu_) / ms, double(idle_ns_.exchange(0)) / ms,
        double(naps_.exchange(0)) / frames, double(records_.exchange(0)) / frames,
        double(merged_.exchange(0)) / frames,
        double(tail - reported_tail_ - skipped_.exchange(0)) / 1024.0 / frames,
        double(shared_bytes_.exchange(0)) / 1024.0 / frames, double(frame_ns_.exchange(0)) / ms,
        double(full_ns_.exchange(0)) / ms, double(drain_ns_.exchange(0)) / ms);
    reported_frames_ = 0;
    reported_at_ = now;
    reported_cpu_ = cpu;
    reported_tail_ = tail;
}

} // namespace d3d9_deko
