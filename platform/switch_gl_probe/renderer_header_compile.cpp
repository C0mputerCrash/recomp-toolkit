#include "../../graphics/d3d9-gl/live_sampler_bindings.h"
#include "../../graphics/d3d9-gl/query_device.h"
#include "../../graphics/d3d9-gl/live_raster.h"
#include "../../graphics/d3d9-gl/geometry_device.h"
#include "../../graphics/d3d9-gl/programmable_session.h"
#include "../../graphics/d3d9-gl/texture_snapshot_cache.h"
#include "../../graphics/d3d9-gl/render_target_cache.h"
#include "../../graphics/d3d9-gl/native_render_target.h"
#include "../../graphics/d3d9-gl/up_draw_stager.h"
#include "../../graphics/d3d9-gl/gl_program_binary.h"

static_assert(sizeof(d3d9_gl::LiveSamplerPlan) > 0);
static_assert(sizeof(d3d9_gl::RasterResult) > 0);
static_assert(sizeof(d3d9_gl::GeometryDevice) > 0);
static_assert(sizeof(d3d9_gl::SessionConfig) > 0);
static_assert(sizeof(d3d9_gl::ProgrammableSession) > 0);
static_assert(sizeof(d3d9_gl::TextureSnapshotCache) > 0);
static_assert(sizeof(d3d9_gl::RenderTargetCache) > 0);
static_assert(sizeof(d3d9_gl::NativeD3d9ResourceView) > 0);
static_assert(sizeof(d3d9_gl::NativeDrawDeviceView) > 0);
static_assert(sizeof(d3d9_gl::UpDrawResult) > 0);
static_assert(sizeof(d3d9_gl::ProgramBinaryApi) > 0);
