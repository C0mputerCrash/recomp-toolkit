#include "../shader_variant_cache.h"
#include <cstdio>

int main() {
    ShaderVariantCache<int, 1> cache;
    using Key = decltype(cache)::Key;
    int a, b, c;
    Key first{&a, &b, 10, true, false};
    Key second{&b, nullptr, 10, false, true};
    Key third{&c, nullptr, 10, false, false};
    int failures = 0;
    auto check = [&](bool ok) { failures += !ok; };
    check(!cache.find(first));
    cache.insert(first, 7);
    cache.insert(second, 0); // A negative selection is a cached value.
    check(cache.find(first) == 7);
    check(cache.find(second) == 0);
    check(!cache.find(Key{&a, &b, 11, true, false}));
    check(!cache.find(Key{&a, nullptr, 10, true, false}));
    check(!cache.find(Key{&a, &b, 10, false, false}));
    check(!cache.find(Key{&a, &b, 10, true, true}));
    check(cache.find(first) == 7);
    cache.insert(third, 9);
    check(!cache.find(second));
    check(cache.find(first) == 7);
    check(cache.find(third) == 9);
    cache.reset(); // Required before destroying referenced GPU shaders.
    check(!cache.find(first));
    check(!cache.find(third));
    std::printf("shader variant cache: %d failures\n", failures);
    return failures ? 1 : 0;
}
