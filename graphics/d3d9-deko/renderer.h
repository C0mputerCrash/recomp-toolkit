#pragma once

#include "../d3d9-gl/bound_geometry.h"
#include "../d3d9-gl/native_device.h"
#include "../d3d9-gl/render_target_cache.h"

#include <memory>
#include <string>
#include <vector>

namespace d3d9_deko {

struct Rect {
    std::int32_t left, top, right, bottom;
};

// Draws with the same request and state. `values` has the contents of the merged
// registers for the first draw, then for the second and so on.
struct MergedDraws {
    const float *values = nullptr;
    std::uint32_t count = 0;
    std::uint32_t registers = 0; // set by the renderer
};

class Renderer {
  public:
    static std::unique_ptr<Renderer> create(std::uint32_t width, std::uint32_t height,
                                            std::uint32_t color_format, std::uint32_t depth_format,
                                            std::string &error);
    ~Renderer();
    bool draw(const d3d9_gl::NativeD3d9Device &device, const d3d9_gl::BoundDrawRequest &request,
              std::string &error);
    // The vertex float registers in which the draws of one call may differ with
    // the bound shader. Null means that each draw needs a call of its own.
    const std::vector<std::uint16_t> *merged_registers(const d3d9_gl::NativeD3d9Device &device);
    // On failure nothing was drawn. The state then is that of the last draw.
    bool draw_merged(const d3d9_gl::NativeD3d9Device &device,
                     const d3d9_gl::BoundDrawRequest &request, const MergedDraws &draws,
                     std::string &error);
    bool draw_inline(const d3d9_gl::NativeD3d9Device &device,
                     const d3d9_gl::InlineDrawRequest &request, const std::uint8_t *vertices,
                     std::size_t vertex_bytes, const std::uint8_t *indices, std::size_t index_bytes,
                     std::string &error);
    bool clear(const d3d9_gl::NativeD3d9Device &device, std::uint32_t flags, std::uint32_t color,
               float depth, std::uint32_t stencil, const Rect *rects, std::size_t count,
               std::string &error);
    bool present(std::string &error);
    bool color_fill(const d3d9_gl::CpuShadowResources &resources,
                    const d3d9_gl::D3d9ColorView *target, const Rect *rect, std::uint32_t color,
                    std::string &error);
    bool stretch_rect(const d3d9_gl::CpuShadowResources &resources,
                      const d3d9_gl::D3d9ColorView *source, const Rect *source_rect,
                      const d3d9_gl::D3d9ColorView *target, const Rect *target_rect,
                      std::uint32_t filter, std::string &error);
    bool read_color(const d3d9_gl::CpuShadowResources &resources,
                    const d3d9_gl::D3d9ColorView *source, std::uint32_t &width,
                    std::uint32_t &height, std::uint32_t &format, std::vector<std::uint8_t> &pixels,
                    std::string &error);
    bool issue_query(std::uint32_t handle, std::uint32_t kind, std::uint32_t flags,
                     std::string &error);
    bool query_data(std::uint32_t handle, std::uint32_t kind, bool flush, bool &ready,
                    std::uint32_t &value, std::string &error);
    void release_query(std::uint32_t handle);
    void release(std::uint32_t resource);

  private:
    struct Impl;
    explicit Renderer(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace d3d9_deko
