#pragma once
#include <cstdint>

struct X86;

void d3d9_queue_register();
// Provided by d3d9.cpp; both need the baton and a drained queue.
bool d3d9_effect_knows_handle(uint32_t effect, uint32_t handle);
void d3d9_note_guest_frame();
// Stream sources, frequencies and indices that changed between two draws:
// (device, stream mask | 1 << 16 for indices, frequency mask, values...).
void d3d9_set_geometry(X86 *c);
// The id of the vertex or index buffer at `address`, 0 for anything else.
uint32_t d3d9_buffer_id(uint32_t address);
// True when the next Release of the buffer is the guest's last one.
bool d3d9_buffer_last_reference(uint32_t address);
// Its size if its contents live in the shadow copy, else 0. Needs the baton.
uint32_t d3d9_shadow_buffer_size(uint32_t address);
// Takes over new contents: (buffer, id, guest copy of the whole buffer, offset, size).
void d3d9_replace_buffer(X86 *c);
// The size of a color surface. False if it is unknown.
bool d3d9_surface_size(uint32_t address, uint32_t *width, uint32_t *height);
// Zero unless a surface lives there. No two objects ever share a number.
uint32_t d3d9_surface_id(uint32_t address);
// Level 0 of a 2D texture of an uncompressed format. `texel` is in bytes.
struct D3d9Level {
    uint32_t id, width, height, texel;
};
bool d3d9_texture_level(uint32_t address, D3d9Level *level);
uint32_t d3d9_texture_id(uint32_t address);
// Takes over a rectangle of level 0: (texture, id, block, left, top, right, bottom, row bytes).
// The rows start kRectBlockHeader bytes into the block, the rest is scratch space.
constexpr uint32_t kRectBlockHeader = 64;
void d3d9_replace_rect(X86 *c);
