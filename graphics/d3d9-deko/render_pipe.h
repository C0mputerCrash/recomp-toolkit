#pragma once

#include "renderer.h"

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <vector>

struct OsThread;

namespace d3d9_deko {

// Runs the renderer on a thread of its own when RECOMP_RENDER_SPLIT=1, and on
// the caller's otherwise. The caller describes every call in a ring; the
// renderer reads a copy of the device that only its thread changes.
//
// Calls with a result wait until the ring is empty. The others report success,
// and what the renderer rejects goes to the log.
class RenderPipe final : private d3d9_gl::NativeResourceFollower {
  public:
    static std::unique_ptr<RenderPipe> create(d3d9_gl::NativeD3d9Device &device,
                                              std::uint32_t width, std::uint32_t height,
                                              std::uint32_t color_format,
                                              std::uint32_t depth_format, std::string &error);
    ~RenderPipe();
    RenderPipe(const RenderPipe &) = delete;
    RenderPipe &operator=(const RenderPipe &) = delete;
    bool restart(std::uint32_t width, std::uint32_t height, std::uint32_t color_format,
                 std::uint32_t depth_format, std::string &error);

    // Then `state` need not be the device's own; the device's supplies only the
    // render targets.
    bool threaded() const {
        return thread_ != nullptr;
    }

    bool draw(const d3d9_gl::NativeDeviceState &state, const d3d9_gl::BoundDrawRequest &request,
              std::string &error);
    bool draw_inline(const d3d9_gl::NativeDeviceState &state,
                     const d3d9_gl::InlineDrawRequest &request, const std::uint8_t *vertices,
                     std::size_t vertex_bytes, const std::uint8_t *indices, std::size_t index_bytes,
                     std::string &error);
    bool clear(const d3d9_gl::NativeDeviceState &state, std::uint32_t flags, std::uint32_t color,
               float depth, std::uint32_t stencil, const Rect *rects, std::size_t count,
               std::string &error);
    bool present(std::string &error);
    bool color_fill(const d3d9_gl::D3d9ColorView *target, const Rect *rect, std::uint32_t color,
                    std::string &error);
    bool stretch_rect(const d3d9_gl::D3d9ColorView *source, const Rect *source_rect,
                      const d3d9_gl::D3d9ColorView *target, const Rect *target_rect,
                      std::uint32_t filter, std::string &error);
    bool read_color(const d3d9_gl::D3d9ColorView *source, std::uint32_t &width,
                    std::uint32_t &height, std::uint32_t &format, std::vector<std::uint8_t> &pixels,
                    std::string &error);
    bool issue_query(std::uint32_t handle, std::uint32_t kind, std::uint32_t flags,
                     std::string &error);
    bool query_data(std::uint32_t handle, std::uint32_t kind, bool flush, bool &ready,
                    std::uint32_t &value, std::string &error);
    void release_query(std::uint32_t handle);
    void release(std::uint32_t resource);

  private:
    enum class Kind : std::uint32_t;
    struct Record;
    struct Report;

    explicit RenderPipe(d3d9_gl::NativeD3d9Device &device) : device_(device) {}
    void created(std::uint32_t id, const d3d9_gl::NativeResourceDescriptor &descriptor) override;
    void erased(std::uint32_t id) override;
    void lod_changed(std::uint32_t id, std::uint32_t value) override;
    void buffer_updated(std::uint32_t id, std::size_t offset, const std::uint8_t *bytes,
                        std::size_t size,
                        const std::shared_ptr<std::vector<std::uint8_t>> &storage) override;
    void
    subresource_written(std::uint32_t id, const d3d9_gl::NativeSubresourceDescriptor &subresource,
                        const std::shared_ptr<const std::vector<std::uint8_t>> &bytes) override;

    bool start();
    void stop();
    std::uint8_t *begin(Kind kind, std::size_t bytes);
    void end(const std::uint8_t *at, bool urgent = false);
    void wait_until(std::uint64_t position, std::atomic<std::uint64_t> &waited);
    void drain();
    static void *run(void *pipe);
    void loop();
    void played(std::uint64_t tail);
    void wait_for_records(std::uint64_t tail);
    void play(const Record &record, const std::uint8_t *from);
    bool merge(const d3d9_gl::BoundDrawRequest &request, const std::uint8_t *from);
    void hold();
    void flush();
    void check(bool ok, const char *what, const std::string &error);
    void report();

    d3d9_gl::NativeD3d9Device &device_;
    std::unique_ptr<Renderer> renderer_;
    OsThread *thread_ = nullptr;

    std::unique_ptr<std::uint8_t[]> ring_;
    // The caller's side.
    d3d9_gl::NativeStateWriter writer_;
    std::uint64_t written_ = 0, begun_ = 0, last_present_ = 0, tail_seen_ = 0, look_at_ = 0;
    // The renderer's side.
    d3d9_gl::NativeD3d9Device mirror_;
    // A draw that waits for the next ones, and what differs between them.
    struct Held {
        d3d9_gl::BoundDrawRequest request;
        const std::vector<std::uint16_t> *registers = nullptr;
        d3d9_gl::NativeDeviceState::Registers mask{};
        std::vector<float> values;
        std::uint32_t count = 0;
    } held_;
    std::uint32_t token_ = 0;
    unsigned complaints_ = 0;
    bool metrics_ = false;

    alignas(64) std::atomic<std::uint64_t> head_{0};
    alignas(64) std::atomic<std::uint64_t> tail_{0};
    std::atomic<std::uint64_t> wanted_{0};
    alignas(64) std::atomic<bool> sleeps_{false};
    std::atomic<bool> stopping_{false}, ended_{false}, failed_{false};
    std::mutex mutex_;
    std::condition_variable work_, progress_;
    std::string failure_;

    std::atomic<std::uint64_t> records_{0}, shared_bytes_{0}, full_ns_{0}, frame_ns_{0},
        drain_ns_{0}, idle_ns_{0}, naps_{0}, skipped_{0}, merged_{0};
    std::uint64_t reported_frames_ = 0, reported_at_ = 0, reported_cpu_ = 0, reported_tail_ = 0;
};

} // namespace d3d9_deko
