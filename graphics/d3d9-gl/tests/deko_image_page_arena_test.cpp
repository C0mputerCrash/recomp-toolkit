#include "../../d3d9-deko/image_page_arena.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>

int main() {
    d3d9_deko::ImagePageArena page(8192);
    std::uint32_t offset = 123;
    assert(!page.allocate(0, 4, offset) && offset == 123);
    assert(!page.allocate(1, 0, offset));
    assert(!page.allocate(1, 3, offset));
    assert(page.allocate(17, 16, offset) && offset == 0);
    assert(page.allocate(512, 4096, offset) && offset == 4096);
    assert(!page.allocate(4096, 4096, offset));
    assert(page.allocate(3584, 1, offset) && offset == 4608);
    assert(!page.allocate(1, 1, offset));
    d3d9_deko::ImagePageArena large(UINT32_MAX);
    assert(large.allocate(UINT32_MAX - 2, 1, offset));
    assert(!large.allocate(1, 4096, offset));
    assert(large.allocate(2, 1, offset) && offset == UINT32_MAX - 2);
}
