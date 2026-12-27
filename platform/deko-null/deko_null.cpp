// deko3d without a GPU: command lists are written to their memory blocks and
// dropped, fences are always signalled. It runs the real renderer on a desktop
// to measure its CPU cost and to find missing shader variants.

#include "../switch_memory.h"

#include <deko3d.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <new>

namespace dk::detail {
struct Device {
    DkDeviceMaker maker;
};
struct MemBlock {
    std::uint8_t *memory;
    std::uint32_t size;
    bool owned;
};
struct CmdBuf {
    DkCmdBufMaker maker;
    std::uint32_t *at, *end;
    std::uint64_t lists;
};
struct Queue {
    std::uint64_t submissions;
};
struct Swapchain {
    int next, count;
};
} // namespace dk::detail

namespace {
struct ShaderData {
    std::uint32_t stage, valid;
};
struct LayoutData {
    DkImageLayoutMaker maker;
    std::uint64_t size;
    std::uint32_t alignment;
};
static_assert(sizeof(LayoutData) <= sizeof(DkImageLayout));
struct ImageData {
    LayoutData layout;
    DkGpuAddr address;
};
static_assert(sizeof(ImageData) <= sizeof(DkImage));

template <class Data, class Opaque> Data &data(Opaque *object) {
    return *static_cast<Data *>(static_cast<void *>(object));
}
template <class Data, class Opaque> const Data &data(const Opaque *object) {
    return *static_cast<const Data *>(static_cast<const void *>(object));
}

std::uint32_t *reserve(DkCmdBuf buffer, std::uint32_t words) {
    if (std::uint32_t(buffer->end - buffer->at) < words) {
        if (buffer->maker.cbAddMem)
            buffer->maker.cbAddMem(buffer->maker.userData, buffer, words * 4u);
        if (std::uint32_t(buffer->end - buffer->at) < words) {
            std::fprintf(stderr, "[deko-null] out of command memory\n");
            std::abort();
        }
    }
    auto *result = buffer->at;
    buffer->at += words;
    return result;
}
void command(DkCmdBuf buffer, const void *source, std::size_t bytes) {
    const auto words = std::uint32_t((bytes + 3) / 4);
    auto *out = reserve(buffer, words + 1);
    out[0] = words;
    if (bytes)
        std::memcpy(out + 1, source, bytes);
}
std::uint64_t timestamp() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()) / 625 *
           384;
}
bool block_format(DkImageFormat format) {
    return format >= DkImageFormat_RGB_BC1 && format <= DkImageFormat_RGBA_BC6H_UF16_Float;
}
std::uint32_t format_bytes(DkImageFormat format) {
    if (block_format(format))
        return format == DkImageFormat_RGB_BC1 || format == DkImageFormat_RGBA_BC1 ||
                       format == DkImageFormat_RGB_BC1_sRGB ||
                       format == DkImageFormat_RGBA_BC1_sRGB ||
                       format == DkImageFormat_R_BC4_Unorm || format == DkImageFormat_R_BC4_Snorm
                   ? 8
                   : 16;
    if (format >= DkImageFormat_RGB32_Float && format <= DkImageFormat_RGB32_Sint)
        return 12;
    if ((format >= DkImageFormat_RGBA32_Float && format <= DkImageFormat_RGBA32_Sint))
        return 16;
    if ((format >= DkImageFormat_RGBA16_Float && format <= DkImageFormat_RGBA16_Sint) ||
        (format >= DkImageFormat_RG32_Float && format <= DkImageFormat_RG32_Sint))
        return 8;
    if (format >= DkImageFormat_R8_Unorm && format <= DkImageFormat_R8_Sint)
        return 1;
    if ((format >= DkImageFormat_R16_Float && format <= DkImageFormat_R16_Sint) ||
        (format >= DkImageFormat_RG8_Unorm && format <= DkImageFormat_RG8_Sint))
        return 2;
    return 4;
}
// Block-linear layout as in deko3d: 64 byte x 8 row GOBs, 2^tile_h of them stacked and
// 2^tile_d deep per block. Smaller levels use smaller blocks. deko3d shrinks the block of
// level 0 only when it computes sizes, not when it addresses the level.
struct Level {
    std::uint64_t offset = 0, size = 0;
    std::uint32_t gobs_wide = 0, blocks_high = 0, tile_h = 0, tile_d = 0;
};
struct Tiling {
    std::uint32_t unit, block, rows, depth, tile_h, tile_d;
    explicit Tiling(const DkImageLayoutMaker &maker) {
        const auto log2 = [](std::uint32_t value) {
            return std::min(std::uint32_t(std::bit_width(std::max(value, 1u))) - 1u, 4u);
        };
        const bool volume = maker.type == DkImageType_3D;
        unit = format_bytes(maker.format);
        block = block_format(maker.format) ? 4 : 1;
        rows = (std::max(maker.dimensions[1], 1u) + block - 1) / block;
        depth = volume ? std::max(maker.dimensions[2], 1u) : 1u;
        const bool custom = maker.flags & DkImageFlags_CustomTileSize;
        tile_h = volume   ? 0u
                 : custom ? std::uint32_t(maker.tileSize)
                          : log2((rows + rows / 2 + 7) / 8);
        tile_d = !volume ? 0u : custom ? std::uint32_t(maker.tileSize) : log2(depth + depth / 2);
    }
    static std::uint32_t shrink(std::uint32_t tile, std::uint32_t gob, std::uint32_t size) {
        while (tile && size <= gob << (tile - 1))
            --tile;
        return tile;
    }
    Level level(const DkImageLayoutMaker &maker, std::uint32_t wanted) const {
        Level result;
        for (std::uint32_t n = 0;; ++n) {
            const auto w = (std::max(maker.dimensions[0] >> n, 1u) + block - 1) / block;
            const auto h = (std::max(maker.dimensions[1] >> n, 1u) + block - 1) / block;
            const auto d = std::max(depth >> n, 1u);
            const auto small_h = shrink(tile_h, 8, h), small_d = shrink(tile_d, 1, d);
            const auto high = [&](std::uint32_t tile) {
                return ((h + 7) / 8 + (1u << tile) - 1) >> tile;
            };
            result.offset += result.size;
            result.gobs_wide = (w * unit + 63) / 64;
            result.tile_h = n ? small_h : tile_h;
            result.tile_d = n ? small_d : tile_d;
            result.blocks_high = high(result.tile_h);
            result.size = (std::uint64_t(result.gobs_wide) * high(small_h) *
                           ((d + (1u << small_d) - 1) >> small_d))
                          << (9 + small_h + small_d);
            if (n == wanted)
                return result;
        }
    }
    std::uint64_t layer_size(const DkImageLayoutMaker &maker) const {
        const auto last = level(maker, std::max(maker.mipLevels, 1u) - 1);
        const auto bytes = last.offset + last.size;
        if (maker.type != DkImageType_Cubemap)
            return bytes;
        const auto tile = std::uint64_t(512) << shrink(tile_h, 8, rows);
        return (bytes + tile - 1) / tile * tile;
    }
};
// Copies run when they are recorded.
void copy_image(const DkImageView *view, const DkImageRect *rect, const DkCopyBuf *buffer,
                bool to_image) {
    const auto &image = data<ImageData>(view->pImage);
    const auto &maker = image.layout.maker;
    const Tiling tiling(maker);
    const auto level = tiling.level(maker, view->mipLevelOffset);
    const auto base = image.address + level.offset + tiling.layer_size(maker) * view->layerOffset;
    const auto rows = (rect->height + tiling.block - 1) / tiling.block;
    const auto left = rect->x / tiling.block * tiling.unit;
    const auto bytes = (rect->width + tiling.block - 1) / tiling.block * tiling.unit;
    for (std::uint32_t slice = 0; slice < rect->depth; ++slice)
        for (std::uint32_t row = 0; row < rows; ++row) {
            const auto y = rect->y / tiling.block + row, z = rect->z + slice, gob = y / 8;
            for (std::uint32_t at = 0; at < bytes;) {
                const auto x = left + at, count = std::min(64 - x % 64, bytes - at);
                const auto block =
                    (std::uint64_t(z >> level.tile_d) * level.blocks_high + (gob >> level.tile_h)) *
                        level.gobs_wide +
                    x / 64;
                const auto inside = ((z & ((1u << level.tile_d) - 1)) << level.tile_h) +
                                    (gob & ((1u << level.tile_h) - 1));
                auto *in_image = reinterpret_cast<std::uint8_t *>(
                    std::uintptr_t(base + (block << (9 + level.tile_h + level.tile_d)) +
                                   inside * 512 + y % 8 * 64 + x % 64));
                auto *in_buffer = reinterpret_cast<std::uint8_t *>(std::uintptr_t(
                    buffer->addr + (std::uint64_t(slice) * rows + row) * bytes + at));
                std::memcpy(to_image ? in_image : in_buffer, to_image ? in_buffer : in_image,
                            count);
                at += count;
            }
        }
}
} // namespace

#define DK_NULL_COMMAND(...)                                                                       \
    do {                                                                                           \
        const struct {                                                                             \
            std::uint32_t word[8];                                                                 \
        } values = {{__VA_ARGS__}};                                                                \
        command(obj, &values, sizeof values);                                                      \
    } while (0)

extern "C" {

DkDevice dkDeviceCreate(DkDeviceMaker const *maker) {
    return new dk::detail::Device{*maker};
}
void dkDeviceDestroy(DkDevice obj) {
    delete obj;
}

DkMemBlock dkMemBlockCreate(DkMemBlockMaker const *maker) {
    auto *memory = static_cast<std::uint8_t *>(maker->storage);
    const bool owned = !memory;
    if (owned)
        memory = static_cast<std::uint8_t *>(
            ::operator new(maker->size, std::align_val_t(DK_MEMBLOCK_ALIGNMENT), std::nothrow));
    return memory ? new dk::detail::MemBlock{memory, maker->size, owned} : nullptr;
}
void dkMemBlockDestroy(DkMemBlock obj) {
    if (obj->owned)
        ::operator delete(obj->memory, std::align_val_t(DK_MEMBLOCK_ALIGNMENT));
    delete obj;
}
void *dkMemBlockGetCpuAddr(DkMemBlock obj) {
    return obj->memory;
}
DkGpuAddr dkMemBlockGetGpuAddr(DkMemBlock obj) {
    return DkGpuAddr(reinterpret_cast<std::uintptr_t>(obj->memory));
}
uint32_t dkMemBlockGetSize(DkMemBlock obj) {
    return obj->size;
}

DkResult dkFenceWait(DkFence *, int64_t) {
    return DkResult_Success;
}

DkCmdBuf dkCmdBufCreate(DkCmdBufMaker const *maker) {
    return new dk::detail::CmdBuf{*maker, nullptr, nullptr, 0};
}
void dkCmdBufDestroy(DkCmdBuf obj) {
    delete obj;
}
void dkCmdBufAddMemory(DkCmdBuf obj, DkMemBlock mem, uint32_t offset, uint32_t size) {
    obj->at = static_cast<std::uint32_t *>(static_cast<void *>(mem->memory + offset));
    obj->end = obj->at + size / 4;
}
DkCmdList dkCmdBufFinishList(DkCmdBuf obj) {
    return DkCmdList(++obj->lists);
}
void dkCmdBufClear(DkCmdBuf obj) {
    obj->at = obj->end = nullptr;
}
void dkCmdBufSignalFence(DkCmdBuf obj, DkFence *, bool flush) {
    DK_NULL_COMMAND(flush);
}
void dkCmdBufBarrier(DkCmdBuf obj, DkBarrier mode, uint32_t invalidateFlags) {
    DK_NULL_COMMAND(std::uint32_t(mode), invalidateFlags);
}
void dkCmdBufBindShaders(DkCmdBuf obj, uint32_t stageMask, DkShader const *const shaders[],
                         uint32_t numShaders) {
    for (uint32_t n = 0; n < numShaders; ++n)
        command(obj, shaders[n], sizeof(DkShader));
    DK_NULL_COMMAND(stageMask);
}
void dkCmdBufBindUniformBuffers(DkCmdBuf obj, DkStage, uint32_t, DkBufExtents const buffers[],
                                uint32_t numBuffers) {
    command(obj, buffers, numBuffers * sizeof *buffers);
}
void dkCmdBufBindStorageBuffers(DkCmdBuf obj, DkStage, uint32_t, DkBufExtents const buffers[],
                                uint32_t numBuffers) {
    command(obj, buffers, numBuffers * sizeof *buffers);
}
void dkCmdBufBindTextures(DkCmdBuf obj, DkStage, uint32_t, DkResHandle const handles[],
                          uint32_t numHandles) {
    command(obj, handles, numHandles * sizeof *handles);
}
void dkCmdBufBindImageDescriptorSet(DkCmdBuf obj, DkGpuAddr setAddr, uint32_t numDescriptors) {
    DK_NULL_COMMAND(std::uint32_t(setAddr), numDescriptors);
}
void dkCmdBufBindSamplerDescriptorSet(DkCmdBuf obj, DkGpuAddr setAddr, uint32_t numDescriptors) {
    DK_NULL_COMMAND(std::uint32_t(setAddr), numDescriptors);
}
void dkCmdBufBindRenderTargets(DkCmdBuf obj, DkImageView const *const colorTargets[],
                               uint32_t numColorTargets, DkImageView const *depthTarget) {
    for (uint32_t n = 0; n < numColorTargets; ++n)
        command(obj, colorTargets[n], sizeof(DkImageView));
    if (depthTarget)
        command(obj, depthTarget, sizeof *depthTarget);
}
void dkCmdBufBindRasterizerState(DkCmdBuf obj, DkRasterizerState const *state) {
    command(obj, state, sizeof *state);
}
void dkCmdBufBindColorState(DkCmdBuf obj, DkColorState const *state) {
    command(obj, state, sizeof *state);
}
void dkCmdBufBindColorWriteState(DkCmdBuf obj, DkColorWriteState const *state) {
    command(obj, state, sizeof *state);
}
void dkCmdBufBindBlendStates(DkCmdBuf obj, uint32_t, DkBlendState const states[],
                             uint32_t numStates) {
    command(obj, states, numStates * sizeof *states);
}
void dkCmdBufBindDepthStencilState(DkCmdBuf obj, DkDepthStencilState const *state) {
    command(obj, state, sizeof *state);
}
void dkCmdBufBindVtxAttribState(DkCmdBuf obj, DkVtxAttribState const attribs[],
                                uint32_t numAttribs) {
    command(obj, attribs, numAttribs * sizeof *attribs);
}
void dkCmdBufBindVtxBufferState(DkCmdBuf obj, DkVtxBufferState const buffers[],
                                uint32_t numBuffers) {
    command(obj, buffers, numBuffers * sizeof *buffers);
}
void dkCmdBufBindVtxBuffers(DkCmdBuf obj, uint32_t, DkBufExtents const buffers[],
                            uint32_t numBuffers) {
    command(obj, buffers, numBuffers * sizeof *buffers);
}
void dkCmdBufBindIdxBuffer(DkCmdBuf obj, DkIdxFormat format, DkGpuAddr address) {
    DK_NULL_COMMAND(std::uint32_t(format), std::uint32_t(address));
}
void dkCmdBufSetViewports(DkCmdBuf obj, uint32_t, DkViewport const viewports[],
                          uint32_t numViewports) {
    command(obj, viewports, numViewports * sizeof *viewports);
}
void dkCmdBufSetScissors(DkCmdBuf obj, uint32_t, DkScissor const scissors[], uint32_t numScissors) {
    command(obj, scissors, numScissors * sizeof *scissors);
}
void dkCmdBufSetDepthBias(DkCmdBuf obj, float, float, float) {
    DK_NULL_COMMAND(1);
}
void dkCmdBufSetBlendConst(DkCmdBuf obj, float, float, float, float) {
    DK_NULL_COMMAND(1);
}
void dkCmdBufSetStencil(DkCmdBuf obj, DkFace face, uint8_t mask, uint8_t funcRef,
                        uint8_t funcMask) {
    DK_NULL_COMMAND(std::uint32_t(face), mask, funcRef, funcMask);
}
void dkCmdBufClearColor(DkCmdBuf obj, uint32_t, uint32_t, const void *clearData) {
    command(obj, clearData, 16);
}
void dkCmdBufClearDepthStencil(DkCmdBuf obj, bool clearDepth, float, uint8_t stencilMask,
                               uint8_t stencilValue) {
    DK_NULL_COMMAND(clearDepth, stencilMask, stencilValue);
}
void dkCmdBufDraw(DkCmdBuf obj, DkPrimitive prim, uint32_t vertexCount, uint32_t instanceCount,
                  uint32_t firstVertex, uint32_t firstInstance) {
    DK_NULL_COMMAND(std::uint32_t(prim), vertexCount, instanceCount, firstVertex, firstInstance);
}
void dkCmdBufDrawIndexed(DkCmdBuf obj, DkPrimitive prim, uint32_t indexCount,
                         uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset,
                         uint32_t firstInstance) {
    DK_NULL_COMMAND(std::uint32_t(prim), indexCount, instanceCount, firstIndex,
                    std::uint32_t(vertexOffset), firstInstance);
}
void dkCmdBufPushConstants(DkCmdBuf obj, DkGpuAddr, uint32_t, uint32_t, uint32_t size,
                           const void *data) {
    command(obj, data, size);
}
void dkCmdBufCopyImage(DkCmdBuf obj, DkImageView const *srcView, DkImageRect const *srcRect,
                       DkImageView const *, DkImageRect const *, uint32_t) {
    command(obj, srcView, sizeof *srcView);
    command(obj, srcRect, sizeof *srcRect);
}
void dkCmdBufBlitImage(DkCmdBuf obj, DkImageView const *srcView, DkImageRect const *srcRect,
                       DkImageView const *, DkImageRect const *, uint32_t, uint32_t) {
    command(obj, srcView, sizeof *srcView);
    command(obj, srcRect, sizeof *srcRect);
}
void dkCmdBufCopyBufferToImage(DkCmdBuf obj, DkCopyBuf const *src, DkImageView const *dstView,
                               DkImageRect const *dstRect, uint32_t) {
    copy_image(dstView, dstRect, src, true);
    command(obj, src, sizeof *src);
    command(obj, dstRect, sizeof *dstRect);
}
void dkCmdBufCopyImageToBuffer(DkCmdBuf obj, DkImageView const *srcView, DkImageRect const *srcRect,
                               DkCopyBuf const *dst, uint32_t) {
    copy_image(srcView, srcRect, dst, false);
    command(obj, srcRect, sizeof *srcRect);
    command(obj, dst, sizeof *dst);
}
void dkCmdBufReportCounter(DkCmdBuf obj, DkCounter type, DkGpuAddr addr) {
    static std::uint64_t counters[17];
    const std::uint64_t report[2] = {counters[type] += 4096, timestamp()};
    std::memcpy(reinterpret_cast<void *>(std::uintptr_t(addr)), report, sizeof report);
    DK_NULL_COMMAND(std::uint32_t(type));
}

DkQueue dkQueueCreate(DkQueueMaker const *) {
    return new dk::detail::Queue{};
}
void dkQueueDestroy(DkQueue obj) {
    delete obj;
}
bool dkQueueIsInErrorState(DkQueue) {
    return false;
}
void dkQueueSignalFence(DkQueue, DkFence *, bool) {}
void dkQueueSubmitCommands(DkQueue obj, DkCmdList) {
    ++obj->submissions;
}
void dkQueueFlush(DkQueue) {}
void dkQueueWaitIdle(DkQueue) {}
int dkQueueAcquireImage(DkQueue, DkSwapchain swapchain) {
    const int slot = swapchain->next;
    swapchain->next = (slot + 1) % swapchain->count;
    return slot;
}
void dkQueuePresentImage(DkQueue, DkSwapchain, int) {}

void dkShaderInitialize(DkShader *obj, DkShaderMaker const *maker) {
    // DKSH: magic, header size, control size, code size, programs offset, count
    const auto *header =
        maker->control
            ? static_cast<const std::uint8_t *>(maker->control)
            : static_cast<const std::uint8_t *>(maker->codeMem->memory) + maker->codeOffset;
    std::uint32_t words[6];
    std::memcpy(words, header, sizeof words);
    auto &shader = data<ShaderData>(obj);
    shader = {};
    if (words[0] != 0x48534b44u)
        return;
    std::uint32_t type = 0;
    std::memcpy(&type, header + words[4], sizeof type);
    constexpr DkStage stages[] = {DkStage_Vertex,   DkStage_Fragment, DkStage_Geometry,
                                  DkStage_TessCtrl, DkStage_TessEval, DkStage_Compute};
    if (type >= std::size(stages))
        return;
    shader.stage = stages[type];
    shader.valid = 1;
}
bool dkShaderIsValid(DkShader const *obj) {
    return data<ShaderData>(obj).valid != 0;
}
DkStage dkShaderGetStage(DkShader const *obj) {
    return DkStage(data<ShaderData>(obj).stage);
}

void dkImageLayoutInitialize(DkImageLayout *obj, DkImageLayoutMaker const *maker) {
    auto &layout = data<LayoutData>(obj);
    layout.maker = *maker;
    const auto layers = maker->type == DkImageType_Cubemap ? 6u : 1u;
    const auto bytes = Tiling(*maker).layer_size(*maker) * layers;
    const bool compressed = maker->flags & DkImageFlags_HwCompression;
    layout.alignment = compressed ? 0x10000 : 512;
    layout.size = (bytes + layout.alignment - 1) & ~std::uint64_t(layout.alignment - 1);
}
uint64_t dkImageLayoutGetSize(DkImageLayout const *obj) {
    return data<LayoutData>(obj).size;
}
uint32_t dkImageLayoutGetAlignment(DkImageLayout const *obj) {
    return data<LayoutData>(obj).alignment;
}
void dkImageInitialize(DkImage *obj, DkImageLayout const *layout, DkMemBlock memBlock,
                       uint32_t offset) {
    data<ImageData>(obj) = {data<LayoutData>(layout), dkMemBlockGetGpuAddr(memBlock) + offset};
}
DkGpuAddr dkImageGetGpuAddr(DkImage const *obj) {
    return data<ImageData>(obj).address;
}
void dkImageDescriptorInitialize(DkImageDescriptor *obj, DkImageView const *view, bool, bool) {
    std::memcpy(obj, view, sizeof *obj);
}
void dkSamplerDescriptorInitialize(DkSamplerDescriptor *obj, DkSampler const *sampler) {
    std::memcpy(obj, sampler, sizeof *obj);
}

DkSwapchain dkSwapchainCreate(DkSwapchainMaker const *maker) {
    return new dk::detail::Swapchain{0, int(maker->numImages)};
}
void dkSwapchainDestroy(DkSwapchain obj) {
    delete obj;
}
void dkSwapchainSetSwapInterval(DkSwapchain, uint32_t) {}

bool switch_deko_cursor_position(int *, int *) {
    return false;
}
}

bool switch_memory_release_reserve() {
    return false;
}
bool switch_memory_pressure() {
    return false;
}
void switch_memory_rearm() {}
std::size_t switch_memory_free() {
    return std::size_t(1) << 30;
}
