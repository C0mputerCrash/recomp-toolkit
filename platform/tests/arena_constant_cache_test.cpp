#include "../arena_constant_cache.h"
#include <array>
#include <cstdio>

int main() {
    ArenaConstantCache<1> cache;
    std::array<std::uint8_t, 16> arena{{1, 2, 3, 4, 5, 6, 7, 8, 9}};
    const std::uint8_t a[] = {1, 2, 3}, b[] = {4, 5, 6}, c[] = {7, 8, 9}, wrong[] = {1, 2, 4};
    int failures = 0;
    auto check = [&](bool ok) { failures += !ok; };
    check(!cache.find(1, a, 3, arena.data(), 9));
    cache.insert(1, 3, 0);
    cache.insert(2, 3, 3);
    check(cache.find(1, a, 3, arena.data(), 9) == 0);
    check(!cache.find(1, wrong, 3, arena.data(), 9)); // hash collision
    check(!cache.find(2, b, 3, arena.data(), 5)); // outside published range
    cache.insert(3, 3, 6);
    check(!cache.find(2, b, 3, arena.data(), 9)); // least recently used
    check(cache.find(3, c, 3, arena.data(), 9) == 6);
    cache.reset();
    check(!cache.find(1, a, 3, arena.data(), 9));
    cache.insert(4, 0, 0);
    check(!cache.find(4, a, 0, arena.data(), 9));
    std::printf("arena constant cache: %d failures\n", failures);
    return failures ? 1 : 0;
}
