#include "../../d3d9-deko/image_page_arena.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <random>
#include <vector>

int main() {
    d3d9_deko::ImagePageArena page(8192);
    std::uint32_t offset = 123;
    bool reused = true;
    assert(!page.allocate(0, 4, offset) && offset == 123);
    assert(!page.allocate(1, 0, offset));
    assert(!page.allocate(1, 3, offset));
    assert(page.allocate(17, 16, offset, &reused) && offset == 0 && !reused);
    assert(page.allocate(512, 4096, offset) && offset == 4096);
    assert(page.allocate(3584, 1, offset) && offset == 17);
    assert(!page.allocate(4096, 4096, offset));
    assert(page.release(4096, 512));
    assert(!page.release(4096, 512));
    assert(page.release(0, 17));
    assert(page.release(17, 3584));
    assert(!page.release(8190, 8));
    assert(page.allocate(8192, 1, offset, &reused) && offset == 0 && reused);
    assert(!page.allocate(1, 1, offset));

    d3d9_deko::ImagePageArena large(UINT32_MAX);
    assert(large.allocate(UINT32_MAX - 2, 1, offset));
    assert(!large.allocate(1, 4096, offset));
    assert(large.allocate(2, 1, offset) && offset == UINT32_MAX - 2);
    assert(large.release(0, UINT32_MAX - 2));
    assert(large.release(UINT32_MAX - 2, 2));
    assert(large.allocate(UINT32_MAX, 1, offset) && offset == 0);

    struct Allocation { std::uint32_t offset, size; };
    d3d9_deko::ImagePageArena random_page(65536);
    std::vector<Allocation> live;
    std::mt19937 random(4311);
    for (unsigned step = 0; step < 100000; ++step) {
        if (!live.empty() && random() % 3 == 0) {
            const auto i = random() % live.size();
            assert(random_page.release(live[i].offset, live[i].size));
            assert(!random_page.release(live[i].offset, live[i].size));
            live.erase(live.begin() + i);
        } else {
            const std::uint32_t size = 1 + random() % 2048;
            const std::uint32_t alignment = 1u << (random() % 10);
            if (!random_page.allocate(size, alignment, offset))
                continue;
            assert(offset % alignment == 0 && offset + size <= 65536);
            for (const auto &other : live)
                assert(offset + size <= other.offset || other.offset + other.size <= offset);
            live.push_back({offset, size});
        }
    }
    for (const auto &allocation : live)
        assert(random_page.release(allocation.offset, allocation.size));
    assert(random_page.allocate(65536, 1, offset) && offset == 0);
}
