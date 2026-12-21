#include "../../../platform/window_upload_cache.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>

int main() {
    WindowUploadCache<1> cache;
    auto a = std::make_shared<const std::vector<std::uint8_t>>(16, 1);
    auto b = std::make_shared<const std::vector<std::uint8_t>>(16, 2);
    assert(!cache.find(1, 2, 0, 8, a));
    cache.insert(1, 2, 0, 8, a, 256);
    cache.insert(2, 3, 4, 8, b, 512);
    assert(cache.find(1, 2, 0, 8, a) == 256);
    assert(cache.find(2, 3, 4, 8, b) == 512);
    assert(!cache.find(1, 2, 0, 8, b));
    assert(!cache.find(1, 3, 0, 8, a));
    assert(!cache.find(1, 2, 1, 8, a));
    assert(!cache.find(1, 2, 0, 7, a));
    cache.insert(1, 2, 0, 8, b, 768);
    assert(!cache.find(1, 2, 0, 8, a));
    assert(cache.find(1, 2, 0, 8, b) == 768);
    b.reset();
    assert(!cache.find(1, 2, 0, 8, b));
    cache.clear();
    assert(!cache.find(1, 2, 0, 8, a));
}
