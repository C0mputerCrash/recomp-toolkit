#include "../constant_data_hash.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <array>
#include <cassert>
#include <cstring>

int main() {
    std::array<std::uint8_t, 1056> a{}, b{};
    for (std::size_t n = 0; n < a.size(); ++n)
        a[n] = std::uint8_t(n * 37 + n / 7);
    for (std::size_t size = 0; size <= 1024; ++size) {
        std::memcpy(b.data() + 1, a.data(), size);
        const auto expected = constant_data_hash(a.data(), size);
        assert(expected == constant_data_hash(b.data() + 1, size));
        if (size) {
            b[size] ^= 0x80;
            assert(expected != constant_data_hash(b.data() + 1, size));
        }
    }
}
