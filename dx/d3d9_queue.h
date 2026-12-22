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
