#include "../../d3d9-deko/upload_visibility.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <utility>
#include <vector>

int main() {
    d3d9_deko::UploadVisibility visibility;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;
    const auto clean = [&](std::uint32_t offset, std::uint32_t size) {
        ranges.emplace_back(offset, size);
    };
    visibility.publish(0, clean);
    visibility.publish(256, clean);
    visibility.publish(256, clean);
    visibility.publish(768, clean);
    visibility.reset();
    visibility.publish(128, clean);
    assert((ranges == decltype(ranges){{0, 256}, {256, 512}, {0, 128}}));
}
