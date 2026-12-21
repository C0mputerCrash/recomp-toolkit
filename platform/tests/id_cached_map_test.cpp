#include "../id_cached_map.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <memory>

int main() {
    IdCachedMap<std::unique_ptr<int>> map;
    auto *first = map.insert(0, std::make_unique<int>(10));
    auto *second = map.insert(257, std::make_unique<int>(20)); // Same cache slot.
    assert(map.size() == 2 && **first == 10 && **second == 20);
    assert(map.find(0) == first && map.find(257) == second);
    map.erase(0); // Must not invalidate the colliding entry.
    assert(!map.find(0) && map.find(257) == second);
    map.erase(257); // Must invalidate the cached pointer.
    assert(!map.find(257));
    auto *replacement = map.insert(257, std::make_unique<int>(30));
    assert(map.find(257) == replacement && **replacement == 30);
    assert(map.insert(257, std::make_unique<int>(40)) == replacement);
    assert(**replacement == 30);
    map.clear();
    assert(map.size() == 0 && !map.find(257));
}
