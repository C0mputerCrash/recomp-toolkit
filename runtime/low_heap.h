#pragma once
#include <cstdint>

// The optional heap extension and D3D buffers share the gap below the stack.
// Both allocators must observe the same split for the whole heap generation.
namespace low_heap {
constexpr uint32_t base = 0x04000000u;
constexpr uint32_t split = 0x09000000u;
constexpr uint32_t end = 0x0e000000u;
bool enabled();
bool active();
} // namespace low_heap
