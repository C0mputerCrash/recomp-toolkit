#pragma once

#include <cstddef>

// Host heap supervision. All of it runs outside the guest address space.
void switch_memory_init();
// Gives the emergency reserve back to the heap. Returns whether a retry of the
// failed allocation is worthwhile.
bool switch_memory_release_reserve();
// Whether an allocation has failed since the last re-arm.
bool switch_memory_pressure();
void switch_memory_rearm();
// Unused host heap, including free chunks inside the allocated part. Slow: it visits every
// free chunk with the allocator locked.
std::size_t switch_memory_free();
