#include "../../d3d9-deko/shader_cache_pack.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <filesystem>

using namespace d3d9_deko::shader_cache;

static void put32(std::vector<std::uint8_t> &out, std::uint32_t value) {
    for (unsigned n = 0; n < 4; ++n)
        out.push_back(std::uint8_t(value >> (8 * n)));
}

static void put64(std::vector<std::uint8_t> &out, std::uint64_t value) {
    put32(out, std::uint32_t(value));
    put32(out, std::uint32_t(value >> 32));
}

static std::vector<std::uint8_t> entry(const std::string &source) {
    std::vector<std::uint8_t> code;
    for (auto v : {0x48534b44u, 24u, 256u, 1u, 24u, 1u})
        put32(code, v);
    code.resize(257, 42);
    const auto hash = hash_bytes(code.data(), code.size());
    std::vector<std::uint8_t> data;
    for (auto v : {magic, version, std::uint32_t(source.size()), std::uint32_t(code.size()),
                   std::uint32_t(hash), std::uint32_t(hash >> 32)})
        put32(data, v);
    data.insert(data.end(), source.begin(), source.end());
    data.insert(data.end(), code.begin(), code.end());
    return data;
}

static std::vector<std::uint8_t> make_pack() {
    std::vector<std::string> sources{"first shader", "second shader"};
    std::sort(sources.begin(), sources.end(),
              [](const auto &a, const auto &b) { return source_hash(a) < source_hash(b); });
    std::vector<std::uint8_t> result;
    for (auto v : {0x4b503944u, 1u, 2u, 0u})
        put32(result, v);
    std::uint32_t offset = 48;
    for (const auto &source : sources) {
        const auto data = entry(source);
        put64(result, source_hash(source));
        put32(result, offset);
        put32(result, std::uint32_t(data.size()));
        offset += std::uint32_t(data.size());
    }
    for (const auto &source : sources) {
        const auto data = entry(source);
        result.insert(result.end(), data.begin(), data.end());
    }
    return result;
}

int main(int argc, char **argv) {
    Pack pack;
    auto valid = make_pack();
    assert(pack.parse(valid));
    std::vector<std::uint8_t> code;
    assert(pack.load("first shader", code) && valid_dksh(code));
    assert(pack.load("second shader", code) && valid_dksh(code));
    assert(!pack.load("missing", code) && code.empty());
    auto damaged = valid;
    damaged.back() ^= 1;
    assert(pack.parse(damaged));
    assert(!pack.load("first shader", code) || !pack.load("second shader", code));
    damaged = valid;
    damaged[24] = 0;
    assert(!pack.parse(damaged));
    assert(!pack.load("first shader", code));
    damaged = valid;
    damaged.pop_back();
    assert(!pack.parse(damaged));
    damaged = valid;
    damaged[32] = damaged[16];
    for (unsigned n = 1; n < 8; ++n)
        damaged[32 + n] = damaged[16 + n];
    assert(!pack.parse(damaged));
    // Optional real pack verification against every original D9K entry.
    if (argc == 3) {
        assert(pack.open(argv[1]));
        std::size_t count = 0;
        for (const auto &file : std::filesystem::directory_iterator(argv[2])) {
            if (file.path().extension() != ".d9k")
                continue;
            std::ifstream input(file.path(), std::ios::binary);
            std::array<std::uint32_t, 6> header{};
            assert(input.read(reinterpret_cast<char *>(header.data()), sizeof(header)));
            assert(header[2] <= max_size);
            std::string source(header[2], '\0');
            assert(input.read(source.data(), source.size()));
            std::vector<std::uint8_t> original;
            assert(load(std::filesystem::path(argv[2]).string(), source, original));
            assert(pack.load(source, code) && code == original);
            ++count;
        }
        assert(count > 0);
        std::printf("Verified %zu packed entries\n", count);
    }
}
