#include "native_device.h"

#include "mip_chain.h"
#include "shader_ir.h"
#include "texture_upload.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <new>
#include <type_traits>

namespace d3d9_gl {

namespace {
template <std::size_t N>
std::array<std::uint64_t, (N + 63) / 64> words_of(const std::bitset<N> &bits) {
    std::array<std::uint64_t, (N + 63) / 64> words{};
    if constexpr (N <= 64) {
        words[0] = bits.to_ullong();
    } else if constexpr (std::endian::native == std::endian::little &&
                         sizeof(bits) == sizeof(words)) {
        std::memcpy(words.data(), &bits, sizeof(words));
    } else {
        for (std::size_t bit = 0; bit < N; ++bit)
            words[bit / 64] |= std::uint64_t(bits.test(bit)) << (bit % 64);
    }
    return words;
}

template <std::size_t N, typename Fn> void visit_set_bits(const std::bitset<N> &bits, Fn &&visit) {
    const auto words = words_of(bits);
    for (std::size_t base = 0; base < N; base += 64) {
        auto word = words[base / 64];
        while (word) {
            visit(base + std::size_t(std::countr_zero(word)));
            word &= word - 1;
        }
    }
}

// Calls visit(first, end) for every run of set bits.
template <std::size_t N, typename Fn>
void visit_set_ranges(const std::array<std::uint64_t, N> &words, Fn &&visit) {
    std::size_t first = 0, end = 0;
    for (std::size_t base = 0; base < N * 64; base += 64) {
        auto word = words[base / 64];
        while (word) {
            const auto low = unsigned(std::countr_zero(word));
            const auto run = unsigned(std::countr_one(word >> low));
            if (base + low != end) {
                if (first != end)
                    visit(first, end);
                first = base + low;
            }
            end = base + low + run;
            word = low + run < 64 ? word & (~0ull << (low + run)) : 0;
        }
    }
    if (first != end)
        visit(first, end);
}

template <std::size_t Stride, bool Compare, std::size_t N, typename T, std::size_t Size>
bool copy_register_ranges(const std::bitset<N> &mask, const std::array<T, Size> &source,
                          std::array<T, Size> &destination, std::size_t *changed_first = nullptr,
                          std::size_t *changed_end = nullptr) {
    static_assert(Size == N * Stride);
    bool changed = false;
    auto copy = [&](std::size_t first, std::size_t end) {
        const auto offset = first * Stride;
        const auto bytes = (end - first) * Stride * sizeof(T);
        if constexpr (Compare) {
            if (!std::memcmp(source.data() + offset, destination.data() + offset, bytes))
                return;
        }
        std::memcpy(destination.data() + offset, source.data() + offset, bytes);
        if (changed_first) {
            *changed_first = changed ? std::min(*changed_first, first) : first;
            *changed_end = changed ? std::max(*changed_end, end) : end;
        }
        changed = true;
    };
    if (mask.all()) {
        copy(0, N);
        return changed;
    }
    visit_set_ranges(words_of(mask), copy);
    return changed;
}

std::uint64_t next_shader_revision() {
    static std::atomic<std::uint64_t> revision{0};
    return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}

std::uint64_t next_sampling_revision() {
    static std::atomic<std::uint64_t> revision{0};
    return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}
std::uint64_t next_transform_revision() {
    static std::atomic<std::uint64_t> revision{0};
    return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}

void note_transform_change(NativeDeviceSnapshot &snapshot, std::uint32_t state) {
    const std::uint64_t previous = snapshot.transform_revision;
    snapshot.transform_revision = next_transform_revision();
    auto &changes = snapshot.transform_changes;
    changes[snapshot.transform_change_count++ % changes.size()] = {snapshot.transform_revision,
                                                                   previous, state};
}

template <std::size_t Size>
bool transform_changes_since(const NativeDeviceSnapshot &snapshot, std::uint64_t since,
                             std::array<std::uint32_t, Size> &states, std::size_t &count) {
    std::uint64_t revision = snapshot.transform_revision;
    count = 0;
    if (revision == since)
        return true;
    for (; count < Size; ++count) {
        const auto &change =
            snapshot.transform_changes[(snapshot.transform_change_count - 1 - count) % Size];
        if (change.revision != revision)
            return false;
        states[count] = change.state;
        revision = change.previous;
        if (revision == since) {
            ++count;
            return true;
        }
    }
    return false;
}

// Records what the current constant revision wrote.
void note_constant_change(NativeDeviceSnapshot &snapshot, bool pixel, std::size_t first,
                          std::size_t end) {
    auto &changes = snapshot.constant_changes[pixel];
    const auto revision = snapshot.constant_revision[pixel];
    changes[revision % changes.size()] = {revision, static_cast<std::uint16_t>(first),
                                          static_cast<std::uint16_t>(end)};
}

bool constant_changes_known(const NativeDeviceSnapshot &snapshot, bool pixel, std::uint64_t since) {
    const auto &changes = snapshot.constant_changes[pixel];
    const auto revision = snapshot.constant_revision[pixel];
    if (since > revision || revision - since > changes.size())
        return false;
    for (auto at = since; at != revision; ++at)
        if (changes[(at + 1) % changes.size()].revision != at + 1)
            return false;
    return true;
}

// Copies the float registers either side wrote since they last agreed.
template <std::size_t Size>
bool copy_constant_changes(const NativeDeviceSnapshot &log, bool pixel, std::uint64_t since,
                           const std::array<float, Size> &source,
                           std::array<float, Size> &destination) {
    bool changed = false;
    const auto &changes = log.constant_changes[pixel];
    for (auto at = since; at != log.constant_revision[pixel]; ++at) {
        const auto &change = changes[(at + 1) % changes.size()];
        const auto offset = std::size_t{change.first} * 4;
        const auto bytes = std::size_t(change.end - change.first) * 4 * sizeof(float);
        if (!std::memcmp(destination.data() + offset, source.data() + offset, bytes))
            continue;
        std::memcpy(destination.data() + offset, source.data() + offset, bytes);
        changed = true;
    }
    return changed;
}

bool same_view(const NativeViewport &a, const NativeViewport &b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height &&
           a.min_z == b.min_z && a.max_z == b.max_z;
}
bool same_view(const NativeScissor &a, const NativeScissor &b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool same_lights(const std::map<std::uint32_t, NativeLight> &a,
                 const std::map<std::uint32_t, NativeLight> &b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](const auto &x, const auto &y) {
               return x.first == y.first && x.second.type == y.second.type &&
                      !std::memcmp(x.second.values.data(), y.second.values.data(),
                                   sizeof(x.second.values));
           });
}

template <typename T> void put(std::uint8_t *&at, const T &value) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(at, &value, sizeof value);
    at += sizeof value;
}
template <typename T> T take(const std::uint8_t *&at) {
    static_assert(std::is_trivially_copyable_v<T>);
    T value;
    std::memcpy(&value, at, sizeof value);
    at += sizeof value;
    return value;
}
template <typename T> bool take_changed(const std::uint8_t *&at, T &value) {
    static_assert(std::is_trivially_copyable_v<T>);
    const bool changed = std::memcmp(&value, at, sizeof value) != 0;
    if (changed)
        std::memcpy(&value, at, sizeof value);
    at += sizeof value;
    return changed;
}

// A draw changes a few of the many states. Only their words go to the reader,
// each behind its index, or all of them if that is shorter.
constexpr std::uint32_t all_words = UINT32_MAX;

template <typename T>
void put_word_changes(std::uint8_t *&at, bool known, T &sent, const T &value) {
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T) % sizeof(std::uint32_t) == 0);
    constexpr std::size_t words = sizeof(T) / sizeof(std::uint32_t), block = 16;
    constexpr std::size_t most = words / 4;
    const auto *now = reinterpret_cast<const std::uint8_t *>(&value);
    const auto *old = reinterpret_cast<const std::uint8_t *>(&sent);
    if (known && std::memcmp(now, old, sizeof(T)) == 0) {
        put(at, std::uint32_t(0));
        return;
    }
    std::array<std::uint32_t, most + block> changed;
    std::size_t count = 0;
    for (std::size_t first = 0; known && first < words && count <= most; first += block) {
        const std::size_t end = std::min(first + block, words);
        const auto offset = first * sizeof(std::uint32_t);
        const auto bytes = (end - first) * sizeof(std::uint32_t);
        if (std::memcmp(now + offset, old + offset, bytes) != 0) {
            for (std::size_t n = first; n < end; ++n) {
                const auto word_offset = n * sizeof(std::uint32_t);
                if (std::memcmp(now + word_offset, old + word_offset, sizeof(std::uint32_t)) != 0)
                    changed[count++] = std::uint32_t(n);
            }
        }
    }
    if (!known || count > most) {
        put(at, all_words);
        put(at, value);
        sent = value;
    } else {
        put(at, std::uint32_t(count));
        // Sparse records only advance the matching words in the sent mirror.
        auto *sent_bytes = reinterpret_cast<std::uint8_t *>(&sent);
        for (std::size_t n = 0; n < count; ++n) {
            const auto word = changed[n];
            const auto offset = std::size_t(word) * sizeof(std::uint32_t);
            put(at, word);
            std::memcpy(at, now + offset, sizeof(std::uint32_t));
            at += sizeof(std::uint32_t);
            std::memcpy(sent_bytes + offset, now + offset, sizeof(std::uint32_t));
        }
    }
}

template <typename T> bool take_word_changes(const std::uint8_t *&at, T &value) {
    auto count = take<std::uint32_t>(at);
    if (count == all_words)
        return take_changed(at, value);
    bool changed = false;
    for (; count; --count) {
        auto *to = reinterpret_cast<std::uint8_t *>(&value) + take<std::uint32_t>(at) * 4;
        const auto now = take<std::uint32_t>(at);
        changed |= std::memcmp(to, &now, sizeof now) != 0;
        std::memcpy(to, &now, sizeof now);
    }
    return changed;
}

template <typename T> bool take_same(const std::uint8_t *&at, const T &value) {
    const bool same = !std::memcmp(&value, at, sizeof value);
    at += sizeof value;
    return same;
}
template <typename T> bool take_same_words(const std::uint8_t *&at, const T &value) {
    auto count = take<std::uint32_t>(at);
    if (count == all_words)
        return take_same(at, value);
    bool same = true;
    for (; count; --count) {
        const auto *old = reinterpret_cast<const std::uint8_t *>(&value);
        old += take<std::uint32_t>(at) * 4;
        same &= !std::memcmp(old, at, sizeof(std::uint32_t));
        at += sizeof(std::uint32_t);
    }
    return same;
}

enum StateChange : std::uint32_t {
    change_raster = 1u << 0,
    change_view = 1u << 1,
    change_fixed = 1u << 2,
    change_lights = 1u << 3,
    change_transforms = 1u << 4,
    change_samplers = 1u << 5,
    change_textures = 1u << 6,
    change_declaration = 1u << 7,
    change_geometry = 1u << 8,
    change_targets = 1u << 9,
    change_shaders = 1u << 10,
    // One bit each for the vertex and the pixel shader.
    change_code = 1u << 12,
    change_constants = 1u << 14,
    change_all_constants = 1u << 16,
};

struct FixedMaps {
    std::map<std::uint32_t, NativeLight> lights;
    std::map<std::uint32_t, bool> light_enabled;
    std::map<std::uint32_t, std::array<float, 4>> clip_planes;
};

// Of the registers written since the last draw, only those with another value
// than at that draw go to the reader. Many are written back and forth in between.
template <std::size_t Size>
bool put_constant_changes(std::uint8_t *&at, const NativeDeviceSnapshot &source, bool pixel,
                          std::uint64_t since, const std::array<float, Size> &values,
                          std::array<float, Size> &sent) {
    auto *count_at = at;
    std::uint32_t count = 0;
    const auto emit = [&](std::size_t first, std::size_t end) {
        put(at, std::uint16_t(first));
        put(at, std::uint16_t(end));
        const auto bytes = (end - first) * 4 * sizeof(float);
        std::memcpy(at, values.data() + first * 4, bytes);
        std::memcpy(sent.data() + first * 4, values.data() + first * 4, bytes);
        at += bytes;
        ++count;
    };
    const auto &changes = source.constant_changes[pixel];
    const auto revision = source.constant_revision[pixel];
    if (since > revision || revision - since > changes.size())
        return false;
    std::array<std::uint64_t, (Size / 4 + 63) / 64> written{};
    constexpr auto full = ~std::uint64_t{0};
    for (auto n = since; n != revision; ++n) {
        const auto &change = changes[(n + 1) % changes.size()];
        if (change.revision != n + 1)
            return false;
        const unsigned first = change.first, last = change.end - 1u;
        const auto lo = full << (first % 64);
        const auto hi = full >> (63 - last % 64);
        if (first / 64 == last / 64) {
            written[first / 64] |= lo & hi;
        } else {
            written[first / 64] |= lo;
            for (auto word = first / 64 + 1; word < last / 64; ++word)
                written[word] = full;
            written[last / 64] |= hi;
        }
    }
    for (std::size_t word = 0; word < written.size(); ++word)
        for (auto rest = written[word]; rest; rest &= rest - 1) {
            const auto index = word * 64 + std::size_t(std::countr_zero(rest));
            std::array<std::uint64_t, 2> now, old;
            std::memcpy(now.data(), values.data() + index * 4, sizeof now);
            std::memcpy(old.data(), sent.data() + index * 4, sizeof old);
            if (!((now[0] ^ old[0]) | (now[1] ^ old[1])))
                written[word] &= ~(rest & -rest);
        }
    at += sizeof(std::uint32_t);
    visit_set_ranges(written, emit);
    std::memcpy(count_at, &count, sizeof count);
    return true;
}

template <std::size_t Size>
bool same_constants(const std::uint8_t *&at, const std::array<float, Size> &values,
                    const NativeDeviceState::Registers *except) {
    for (auto count = take<std::uint32_t>(at); count; --count) {
        const std::size_t first = take<std::uint16_t>(at), end = take<std::uint16_t>(at);
        for (auto n = first; n < end; ++n, at += 4 * sizeof(float)) {
            if (except && n / 64 < except->size() && ((*except)[n / 64] >> (n % 64)) & 1u)
                continue;
            if (std::memcmp(values.data() + n * 4, at, 4 * sizeof(float)))
                return false;
        }
    }
    return true;
}

template <std::size_t Size>
bool take_constant_changes(const std::uint8_t *&at, std::array<float, Size> &values) {
    bool changed = false;
    for (auto count = take<std::uint32_t>(at); count; --count) {
        const std::size_t first = take<std::uint16_t>(at), end = take<std::uint16_t>(at);
        const auto bytes = (end - first) * 4 * sizeof(float);
        if (std::memcmp(values.data() + first * 4, at, bytes)) {
            std::memcpy(values.data() + first * 4, at, bytes);
            changed = true;
        }
        at += bytes;
    }
    return changed;
}

std::uint64_t next_raster_revision() {
    static std::atomic<std::uint64_t> revision{0};
    return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}
std::uint64_t next_fixed_revision() {
    static std::atomic<std::uint64_t> revision{0};
    return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}

std::uint64_t next_geometry_revision() {
    static std::atomic<std::uint64_t> revision{0};
    return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}
std::uint64_t next_buffer_revision() {
    static std::atomic<std::uint64_t> revision{0};
    return revision.fetch_add(1, std::memory_order_relaxed) + 1;
}
} // namespace

NativeResourceDescriptor make_native_buffer_descriptor(NativeResourceKind kind,
                                                       std::size_t byte_size, std::uint32_t format,
                                                       std::uint32_t usage, std::uint32_t pool) {
    NativeResourceDescriptor descriptor{};
    descriptor.kind = kind;
    descriptor.byte_size = byte_size;
    descriptor.format = format;
    descriptor.usage = usage;
    descriptor.pool = pool;
    return descriptor;
}

NativeResourceDescriptor
make_native_texture_descriptor(NativeResourceKind kind, std::uint32_t width, std::uint32_t height,
                               std::uint32_t depth, std::uint32_t requested_levels,
                               std::uint32_t format, std::uint32_t usage, std::uint32_t pool) {
    NativeResourceDescriptor descriptor{};
    descriptor.kind = kind;
    descriptor.width = width;
    descriptor.height = height;
    descriptor.depth = depth;
    const auto full = static_cast<std::uint32_t>(
        full_mip_count(width, height, kind == NativeResourceKind::volume ? depth : 1u));
    descriptor.levels = usage & (native_usage_depth_stencil | native_usage_autogen_mipmaps)
                            ? 1u
                            : (requested_levels ? std::min(requested_levels, full) : full);
    descriptor.format = format;
    descriptor.usage = usage;
    descriptor.pool = pool;
    return descriptor;
}

NativeResourceDescriptor make_native_surface_descriptor(std::uint32_t width, std::uint32_t height,
                                                        std::uint32_t format, std::uint32_t usage,
                                                        std::uint32_t pool,
                                                        std::uint32_t multisample_type) {
    NativeResourceDescriptor descriptor{};
    descriptor.kind = NativeResourceKind::surface;
    descriptor.width = width;
    descriptor.height = height;
    descriptor.depth = 1;
    descriptor.levels = 1;
    descriptor.format = format;
    descriptor.usage = usage;
    descriptor.pool = pool;
    descriptor.multisample_type = multisample_type;
    return descriptor;
}

namespace {

bool is_buffer(NativeResourceKind kind) {
    return kind == NativeResourceKind::vertex_buffer || kind == NativeResourceKind::index_buffer;
}

struct RenderStateDefault {
    std::uint32_t state, value;
};

constexpr RenderStateDefault render_state_defaults[]{
    {7, 0},
    {8, 3},
    {9, 2},
    {14, 1},
    {15, 0},
    {16, 1},
    {19, 2},
    {20, 1},
    {22, 3},
    {23, 4},
    {24, 0},
    {25, 8},
    {26, 0},
    {27, 0},
    {28, 0},
    {29, 0},
    {34, 0},
    {35, 0},
    {36, 0},
    {37, 0x3f800000u},
    {38, 0x3f800000u},
    {48, 0},
    {52, 0},
    {53, 1},
    {54, 1},
    {55, 1},
    {56, 8},
    {57, 0},
    {58, 0xffffffffu},
    {59, 0xffffffffu},
    {60, 0xffffffffu},
    {128, 0},
    {129, 0},
    {130, 0},
    {131, 0},
    {132, 0},
    {133, 0},
    {134, 0},
    {135, 0},
    {136, 1},
    {137, 1},
    {139, 0},
    {140, 0},
    {141, 1},
    {142, 1},
    {143, 0},
    {145, 1},
    {146, 2},
    {147, 0},
    {148, 0},
    {151, 0},
    {152, 0},
    {154, 0x3f800000u},
    {155, 0x3f800000u},
    {156, 0},
    {157, 0},
    {158, 0x3f800000u},
    {159, 0},
    {160, 0},
    {161, 1},
    {162, 0xffffffffu},
    {163, 0},
    {165, 0},
    {166, 0x42800000u},
    {167, 0},
    {168, 0xf},
    {170, 0},
    {171, 1},
    {172, 3},
    {173, 1},
    {174, 0},
    {175, 0},
    {176, 0},
    {178, 0x3f800000u},
    {179, 0x3f800000u},
    {180, 0},
    {181, 0},
    {182, 0x3f800000u},
    {183, 0},
    {184, 0},
    {185, 0},
    {186, 1},
    {187, 1},
    {188, 1},
    {189, 8},
    {190, 0xf},
    {191, 0xf},
    {192, 0xf},
    {193, 0xffffffffu},
    {194, 0},
    {195, 0},
    {198, 0},
    {199, 0},
    {200, 0},
    {201, 0},
    {202, 0},
    {203, 0},
    {204, 0},
    {205, 0},
    {206, 0},
    {207, 2},
    {208, 1},
    {209, 1},
};

bool render_state_default(std::uint32_t state, std::uint32_t &value) {
    for (const auto &entry : render_state_defaults) {
        if (entry.state == state) {
            value = entry.value;
            return true;
        }
    }
    return false;
}

bool value_in(std::uint32_t value, std::initializer_list<std::uint32_t> valid_values) {
    return std::find(valid_values.begin(), valid_values.end(), value) != valid_values.end();
}

bool value_in_range(std::uint32_t value, std::uint32_t first, std::uint32_t last) {
    return value >= first && value <= last;
}

bool render_state_value_valid(std::uint32_t state, std::uint32_t value) {
    switch (state) {
    case 7:
        return value_in_range(value, 0, 2);
    case 8:
    case 9:
    case 22:
        return value_in_range(value, 1, 3);
    case 19:
    case 20:
    case 207:
    case 208:
        return value_in_range(value, 1, 17);
    case 23:
    case 25:
    case 53:
    case 54:
    case 55:
    case 56:
    case 189:
        return value_in_range(value, 1, 8);
    case 35:
    case 140:
        return value_in_range(value, 0, 3);
    case 145:
    case 146:
    case 147:
    case 148:
        return value_in_range(value, 0, 2);
    case 151:
        return value_in(value, {0, 1, 2, 3, 255, 256});
    case 163:
        return value_in_range(value, 0, 1);
    case 171:
        return value_in_range(value, 1, 5);
    case 172:
    case 173:
        return value_in(value, {1, 2, 3, 5});
    case 186:
    case 187:
    case 188:
        return value_in_range(value, 1, 8);
    case 209:
        return value_in_range(value, 1, 5);
    default:
        break;
    }

    switch (state) {
    case 7:
    case 8:
    case 9:
    case 14:
    case 15:
    case 16:
    case 19:
    case 20:
    case 22:
    case 23:
    case 24:
    case 25:
    case 26:
    case 27:
    case 28:
    case 29:
    case 34:
    case 35:
    case 36:
    case 37:
    case 38:
    case 48:
    case 52:
    case 53:
    case 54:
    case 55:
    case 56:
    case 57:
    case 58:
    case 59:
    case 60:
    case 128:
    case 129:
    case 130:
    case 131:
    case 132:
    case 133:
    case 134:
    case 135:
    case 136:
    case 137:
    case 139:
    case 140:
    case 141:
    case 142:
    case 143:
    case 145:
    case 146:
    case 147:
    case 148:
    case 151:
    case 152:
    case 154:
    case 155:
    case 156:
    case 157:
    case 158:
    case 159:
    case 160:
    case 161:
    case 162:
    case 163:
    case 165:
    case 166:
    case 167:
    case 168:
    case 170:
    case 171:
    case 172:
    case 173:
    case 174:
    case 175:
    case 176:
    case 178:
    case 179:
    case 180:
    case 181:
    case 182:
    case 183:
    case 184:
    case 185:
    case 186:
    case 187:
    case 188:
    case 189:
    case 190:
    case 191:
    case 192:
    case 193:
    case 194:
    case 195:
    case 198:
    case 199:
    case 200:
    case 201:
    case 202:
    case 203:
    case 204:
    case 205:
    case 206:
    case 207:
    case 208:
    case 209:
        return true;
    default:
        return false;
    }
}

bool texture_stage_state_value_valid(std::uint32_t state, std::uint32_t value) {
    switch (state) {
    case 1:
    case 4:
        return value_in_range(value, 1, 26);
    case 2:
    case 3:
    case 5:
    case 6:
    case 26:
    case 27:
        return (value & ~0x3fu) == 0 && (value & 0x0fu) <= 6;
    case 7:
    case 8:
    case 9:
    case 10:
    case 22:
    case 23:
    case 32:
        return true;
    case 11: {
        const auto generation = value & 0xffff0000u;
        return (value & 0xffffu) <= 7 &&
               value_in(generation, {0u, 0x00010000u, 0x00020000u, 0x00030000u, 0x00040000u});
    }
    case 24:
        return value_in(value, {0u, 1u, 2u, 3u, 4u, 0x100u, 0x102u, 0x103u, 0x104u});
    case 28:
        return value_in(value, {1u, 5u});
    default:
        return false;
    }
}

bool sampler_state_value_valid(std::uint32_t state, std::uint32_t value) {
    switch (state) {
    case 1:
    case 2:
    case 3:
        return value_in_range(value, 1, 5);
    case 4:
    case 8:
    case 9:
    case 12:
    case 13:
        return true;
    case 5:
    case 6:
        return value_in(value, {1u, 2u, 3u});
    case 7:
        return value_in_range(value, 0, 2);
    case 10:
        return value_in_range(value, 1, 16);
    case 11:
        return true;
    default:
        return false;
    }
}

bool transform_state_valid(std::uint32_t state) {
    return state == 2 || state == 3 || (state >= 16 && state <= 23) ||
           (state >= 256 && state <= 511);
}

constexpr std::uint32_t native_state_block_all = 1;
constexpr std::uint32_t native_state_block_pixel = 2;
constexpr std::uint32_t native_state_block_vertex = 3;

constexpr std::uint32_t pixel_state_block_render_states[]{
    7,   8,   9,   14,  15,  16,  19,  20,  23,  24,  25,  26,  27,  28,  34,  35,  36,
    37,  38,  52,  53,  54,  55,  56,  57,  58,  59,  60,  128, 129, 130, 131, 132, 133,
    134, 135, 161, 162, 168, 171, 174, 175, 176, 185, 186, 187, 188, 189, 190, 191, 192,
    193, 194, 195, 198, 199, 200, 201, 202, 203, 204, 205, 206, 207, 208, 209,
};

constexpr std::uint32_t vertex_state_block_render_states[]{
    22,  28,  29,  36,  37,  38,  48,  136, 137, 139, 140, 141, 142, 143,
    145, 146, 147, 148, 151, 152, 154, 155, 156, 157, 158, 159, 160, 163,
    166, 167, 170, 172, 173, 178, 179, 180, 181, 182, 183, 184,
};

NativeLight default_native_light() {
    NativeLight light;
    light.type = 3;
    light.values[0] = 1.0f;
    light.values[1] = 1.0f;
    light.values[2] = 1.0f;
    light.values[17] = 1.0f;
    return light;
}

bool stream_frequency_valid(std::uint32_t stream, std::uint32_t frequency) {
    constexpr std::uint32_t indexed_data = 0x40000000u;
    constexpr std::uint32_t instance_data = 0x80000000u;
    constexpr std::uint32_t flags_mask = indexed_data | instance_data;
    if (!frequency)
        return false;
    const auto flags = frequency & flags_mask;
    const auto count = frequency & ~flags_mask;
    if (!count || flags == flags_mask || (flags == indexed_data && stream != 0) ||
        (flags == instance_data && stream == 0))
        return false;
    return flags != 0 || frequency == 1;
}

std::uint32_t mip_dimension(std::uint32_t value, std::uint32_t level) {
    return std::max(1u, level >= 32 ? 0u : (value >> level));
}

std::uint64_t subresource_key(std::uint32_t face, std::uint32_t level, std::uint32_t levels) {
    return std::uint64_t(face) * levels + level;
}

bool texture_shape_valid(const NativeResourceDescriptor &descriptor,
                         const NativeSubresourceDescriptor &subresource) {
    if (subresource.level >= descriptor.levels || !subresource.width || !subresource.height ||
        !subresource.depth || !subresource.row_pitch || !subresource.slice_pitch)
        return false;
    const std::uint32_t faces = descriptor.kind == NativeResourceKind::cube ? 6u : 1u;
    if (subresource.face >= faces)
        return false;
    const bool volume = descriptor.kind == NativeResourceKind::volume;
    const std::uint32_t depth = volume ? mip_dimension(descriptor.depth, subresource.level) : 1u;
    std::size_t minimum_slice_pitch = 0;
    switch (descriptor.format) {
    case 21:           // A8R8G8B8
    case 22:           // X8R8G8B8
    case 23:           // R5G6B5
    case 28:           // A8
    case 0x31545844:   // DXT1
    case 0x33545844:   // DXT3
    case 0x35545844: { // DXT5
        TextureUpload layout;
        if (!describe_texture(descriptor.format, subresource.width, subresource.height,
                              subresource.row_pitch, layout))
            return false;
        // Reuse the upload planner's block-row count, minimum row width
        // and last-row span. Full trailing padding remains valid CPU data.
        minimum_slice_pitch = layout.source_bytes;
        break;
    }
    default:
        // Formats outside the GL upload planner keep their existing CPU
        // shadow layout contract until a format-specific planner exists.
        if (subresource.row_pitch > std::numeric_limits<std::size_t>::max() / subresource.height)
            return false;
        minimum_slice_pitch = subresource.row_pitch * subresource.height;
        break;
    }
    return subresource.width == mip_dimension(descriptor.width, subresource.level) &&
           subresource.height == mip_dimension(descriptor.height, subresource.level) &&
           subresource.depth == depth && subresource.slice_pitch >= minimum_slice_pitch &&
           subresource.slice_pitch <= std::numeric_limits<std::size_t>::max() / depth;
}

} // namespace

NativeDeviceState::NativeDeviceState() {
    state_.geometry_revision = next_geometry_revision();
    state_.sampling_revision = next_sampling_revision();
    state_.sampler_revision = state_.sampling_revision;
    state_.stream_binding_revision = state_.geometry_revision;
    state_.vertex_layout_revision = state_.geometry_revision;
    state_.texture_binding_revision = state_.sampling_revision;
    state_.raster_revision = next_raster_revision();
    state_.target_binding_revision = state_.raster_revision;
    state_.fixed_revision = next_fixed_revision();
    state_.transform_revision = next_transform_revision();
    for (std::uint32_t state = 0; state < state_.render_states.size(); ++state) {
        std::uint32_t value = 0;
        if (render_state_default(state, value)) {
            state_.render_states[state] = value;
            state_.render_state_valid.set(state);
        }
    }
    for (auto &stage : state_.sampler_states) {
        stage[1] = stage[2] = stage[3] = stage[5] = stage[6] = stage[10] = 1;
        stage[8] = 0;
        stage[13] = 256;
    }
    // Zero is a valid default for border color, mip filter, LOD bias,
    // maximum mip level, sRGB and element index as well.
    for (auto &valid : state_.sampler_state_valid)
        for (std::uint32_t state = 1; state <= 13; ++state)
            valid.set(state);

    for (std::size_t stage = 0; stage < state_.texture_stage_states.size(); ++stage) {
        auto &values = state_.texture_stage_states[stage];
        values[1] = stage == 0 ? 4u : 1u;
        values[2] = 2;
        values[3] = 1;
        values[4] = stage == 0 ? 2u : 1u;
        values[5] = 2;
        values[6] = 1;
        values[11] = std::uint32_t(stage);
        values[26] = values[27] = values[28] = 1;
        auto &valid = state_.texture_stage_state_valid[stage];
        for (const std::uint32_t state :
             {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 22u, 23u, 24u, 26u, 27u, 28u, 32u})
            valid.set(state);
    }

    for (const std::uint32_t state : {2u, 3u}) {
        std::array<float, 16> identity{};
        identity[0] = identity[5] = identity[10] = identity[15] = 1.0f;
        state_.transforms.emplace(state, identity);
    }
    for (std::uint32_t state = 16; state <= 23; ++state) {
        std::array<float, 16> identity{};
        identity[0] = identity[5] = identity[10] = identity[15] = 1.0f;
        state_.transforms.emplace(state, identity);
    }
    for (std::uint32_t state = 256; state <= 511; ++state) {
        std::array<float, 16> identity{};
        identity[0] = identity[5] = identity[10] = identity[15] = 1.0f;
        state_.transforms.emplace(state, identity);
    }
}

bool NativeDeviceState::set_target_size(std::uint32_t width, std::uint32_t height) {
    if (!width || !height || width > std::uint32_t(std::numeric_limits<std::int32_t>::max()) ||
        height > std::uint32_t(std::numeric_limits<std::int32_t>::max()))
        return false;
    const auto previous_viewport = state_.viewport;
    const auto previous_scissor = state_.scissor;
    target_width_ = width;
    target_height_ = height;
    if (!state_.viewport_explicit)
        state_.viewport = {0, 0, width, height, 0.0f, 1.0f};
    if (!state_.scissor_explicit)
        state_.scissor = {0, 0, static_cast<std::int32_t>(width),
                          static_cast<std::int32_t>(height)};
    if (previous_viewport.x != state_.viewport.x || previous_viewport.y != state_.viewport.y ||
        previous_viewport.width != state_.viewport.width ||
        previous_viewport.height != state_.viewport.height ||
        previous_viewport.min_z != state_.viewport.min_z ||
        previous_viewport.max_z != state_.viewport.max_z ||
        previous_scissor.left != state_.scissor.left ||
        previous_scissor.top != state_.scissor.top ||
        previous_scissor.right != state_.scissor.right ||
        previous_scissor.bottom != state_.scissor.bottom) {
        state_.raster_revision = next_raster_revision();
        changed();
    }
    return true;
}

bool CpuShadowResources::create(std::uint32_t id, const NativeResourceDescriptor &descriptor) {
    if (!id || resources_.find(id) != resources_.end())
        return false;
    const bool known_kind = descriptor.kind == NativeResourceKind::vertex_buffer ||
                            descriptor.kind == NativeResourceKind::index_buffer ||
                            descriptor.kind == NativeResourceKind::texture_2d ||
                            descriptor.kind == NativeResourceKind::cube ||
                            descriptor.kind == NativeResourceKind::volume ||
                            descriptor.kind == NativeResourceKind::surface;
    if (!known_kind)
        return false;
    if (is_buffer(descriptor.kind)) {
        if (!descriptor.byte_size || descriptor.width || descriptor.height ||
            descriptor.depth != 1 || descriptor.levels != 1)
            return false;
    } else if (!descriptor.width || !descriptor.height || !descriptor.depth || !descriptor.levels ||
               descriptor.levels > full_mip_count(descriptor.width, descriptor.height,
                                                  descriptor.kind == NativeResourceKind::volume
                                                      ? descriptor.depth
                                                      : 1u) ||
               (descriptor.kind == NativeResourceKind::cube &&
                (descriptor.width != descriptor.height || descriptor.depth != 1)) ||
               (descriptor.kind == NativeResourceKind::texture_2d && descriptor.depth != 1) ||
               (descriptor.kind == NativeResourceKind::surface &&
                (descriptor.depth != 1 || descriptor.levels != 1)) ||
               descriptor.byte_size != 0) {
        return false;
    }
    try {
        Resource resource;
        resource.descriptor = descriptor;
        if (is_buffer(descriptor.kind))
            resource.bytes = std::make_shared<std::vector<std::uint8_t>>(descriptor.byte_size);
        resources_.emplace(id, std::move(resource));
        if (is_buffer(descriptor.kind))
            buffer_revision_ = next_buffer_revision();
        else
            ++texture_revision_;
        if (follower_)
            follower_->created(id, descriptor);
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

void CpuShadowResources::follow(NativeResourceFollower *follower) {
    follower_ = follower;
    if (!follower)
        return;
    for (const auto &[id, resource] : resources_) {
        follower->created(id, resource.descriptor);
        if (resource.lod)
            follower->lod_changed(id, resource.lod);
        if (resource.bytes)
            follower->buffer_updated(id, 0, resource.bytes->data(), resource.bytes->size(),
                                     resource.bytes);
        for (const auto &entry : resource.subresources)
            follower->subresource_written(id, entry.second.descriptor, entry.second.bytes);
    }
}

bool CpuShadowResources::erase(std::uint32_t id) {
    const auto it = resources_.find(id);
    if (it == resources_.end())
        return false;
    if (is_buffer(it->second.descriptor.kind))
        buffer_revision_ = next_buffer_revision();
    else
        ++texture_revision_;
    resources_.erase(it);
    if (follower_)
        follower_->erased(id);
    return true;
}

bool CpuShadowResources::contains(std::uint32_t id) const {
    return resources_.find(id) != resources_.end();
}

bool CpuShadowResources::descriptor(std::uint32_t id, NativeResourceDescriptor &out) const {
    const auto it = resources_.find(id);
    if (it == resources_.end())
        return false;
    out = it->second.descriptor;
    return true;
}

std::uint64_t CpuShadowResources::generation(std::uint32_t id) const {
    const auto it = resources_.find(id);
    return it == resources_.end() ? 0 : it->second.generation;
}

bool CpuShadowResources::get_texture_lod(std::uint32_t id, std::uint32_t &value) const {
    const auto it = resources_.find(id);
    if (it == resources_.end() || is_buffer(it->second.descriptor.kind) ||
        it->second.descriptor.kind == NativeResourceKind::surface)
        return false;
    value = it->second.lod;
    return true;
}

bool CpuShadowResources::set_texture_lod(std::uint32_t id, std::uint32_t value,
                                         std::uint32_t &previous) {
    auto it = resources_.find(id);
    if (it == resources_.end() || is_buffer(it->second.descriptor.kind) ||
        it->second.descriptor.kind == NativeResourceKind::surface)
        return false;
    auto &resource = it->second;
    previous = resource.lod;
    // D3DPOOL_MANAGED only. Other pools keep LOD zero.
    if (resource.descriptor.pool == 1)
        resource.lod = std::min(value, resource.descriptor.levels - 1);
    if (resource.lod != previous) {
        ++texture_revision_;
        if (follower_)
            follower_->lod_changed(id, resource.lod);
    }
    return true;
}

bool CpuShadowResources::update_buffer(std::uint32_t id, std::size_t offset,
                                       const std::uint8_t *bytes, std::size_t size) {
    auto it = resources_.find(id);
    if (it == resources_.end() || !is_buffer(it->second.descriptor.kind) ||
        offset > it->second.descriptor.byte_size ||
        size > it->second.descriptor.byte_size - offset || (size && !bytes))
        return false;
    if (!size)
        return true;
    try {
        auto &storage = it->second.bytes;
        // Published snapshots remain immutable while held. With no readers,
        // update the owned storage directly instead of copying the whole buffer.
        if (storage.use_count() == 1) {
            // The last other reader may have been on another thread.
            std::atomic_thread_fence(std::memory_order_acquire);
            std::memmove(storage->data() + offset, bytes, size);
        } else if (offset == 0 && size == it->second.descriptor.byte_size) {
            storage = std::make_shared<std::vector<std::uint8_t>>(bytes, bytes + size);
        } else {
            auto updated = std::make_shared<std::vector<std::uint8_t>>(*storage);
            std::memcpy(updated->data() + offset, bytes, size);
            storage = std::move(updated);
        }
        ++it->second.generation;
        buffer_revision_ = next_buffer_revision();
        if (follower_)
            follower_->buffer_updated(id, offset, bytes, size, storage);
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool CpuShadowResources::replace_buffer(std::uint32_t id,
                                        std::shared_ptr<std::vector<std::uint8_t>> storage) {
    const auto it = resources_.find(id);
    if (it == resources_.end() || !is_buffer(it->second.descriptor.kind) || !storage ||
        storage->size() != it->second.descriptor.byte_size)
        return false;
    it->second.bytes = std::move(storage);
    ++it->second.generation;
    buffer_revision_ = next_buffer_revision();
    if (follower_)
        follower_->buffer_updated(id, 0, it->second.bytes->data(), it->second.bytes->size(),
                                  it->second.bytes);
    return true;
}

bool CpuShadowResources::write_subresource(std::uint32_t id,
                                           const NativeSubresourceDescriptor &subresource,
                                           const std::uint8_t *bytes, std::size_t size) {
    auto it = resources_.find(id);
    if (it == resources_.end() || is_buffer(it->second.descriptor.kind) ||
        !texture_shape_valid(it->second.descriptor, subresource) || !bytes)
        return false;
    const std::size_t expected = subresource.slice_pitch * subresource.depth;
    if (size != expected)
        return false;
    try {
        return write_subresource(
            id, subresource,
            std::make_shared<const std::vector<std::uint8_t>>(bytes, bytes + size));
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool CpuShadowResources::write_subresource(
    std::uint32_t id, const NativeSubresourceDescriptor &subresource,
    std::shared_ptr<const std::vector<std::uint8_t>> snapshot) {
    auto it = resources_.find(id);
    if (it == resources_.end() || is_buffer(it->second.descriptor.kind) ||
        !texture_shape_valid(it->second.descriptor, subresource) || !snapshot ||
        snapshot->size() != subresource.slice_pitch * subresource.depth)
        return false;
    try {
        auto &entry = it->second.subresources[subresource_key(subresource.face, subresource.level,
                                                              it->second.descriptor.levels)];
        entry = {subresource, std::move(snapshot)};
        ++it->second.generation;
        ++texture_revision_;
        if (follower_)
            follower_->subresource_written(id, subresource, entry.bytes);
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

NativeResourceSnapshot CpuShadowResources::buffer_snapshot(std::uint32_t id) const {
    const auto it = resources_.find(id);
    if (it == resources_.end() || !is_buffer(it->second.descriptor.kind) || !it->second.bytes)
        return {};
    NativeResourceSnapshot snapshot;
    snapshot.resource = it->second.descriptor;
    snapshot.subresource.width = std::uint32_t(std::min<std::size_t>(
        it->second.descriptor.byte_size, std::numeric_limits<std::uint32_t>::max()));
    snapshot.subresource.row_pitch = it->second.descriptor.byte_size;
    snapshot.subresource.slice_pitch = it->second.descriptor.byte_size;
    snapshot.generation = it->second.generation;
    snapshot.bytes = it->second.bytes;
    return snapshot;
}

NativeResourceSnapshot CpuShadowResources::texture_snapshot(std::uint32_t id, std::uint32_t face,
                                                            std::uint32_t level) const {
    const auto it = resources_.find(id);
    if (it == resources_.end() || is_buffer(it->second.descriptor.kind) ||
        level >= it->second.descriptor.levels)
        return {};
    const auto sub =
        it->second.subresources.find(subresource_key(face, level, it->second.descriptor.levels));
    if (sub == it->second.subresources.end())
        return {};
    NativeResourceSnapshot snapshot;
    snapshot.resource = it->second.descriptor;
    snapshot.subresource = sub->second.descriptor;
    snapshot.generation = it->second.generation;
    snapshot.bytes = sub->second.bytes;
    return snapshot;
}

NativeBufferDescriptorResult NativeD3d9ResourceView::buffer_descriptor() const {
    const auto snapshot = resources_->buffer_snapshot(id_);
    if (!snapshot)
        return {};
    NativeBufferDescriptorResult result;
    result.status.code = NativeStatusCode::Ok;
    result.descriptor.kind = snapshot.resource.kind == NativeResourceKind::index_buffer
                                 ? NativeBufferKind::Index
                                 : NativeBufferKind::Vertex;
    result.descriptor.size = snapshot.resource.byte_size;
    result.descriptor.format = snapshot.resource.format;
    result.descriptor.generation = snapshot.generation;
    return result;
}

NativeByteSnapshot NativeD3d9ResourceView::buffer_bytes() const {
    return {resources_->buffer_snapshot(id_).bytes};
}

NativeTextureDescriptorResult NativeD3d9ResourceView::texture_descriptor() const {
    NativeResourceDescriptor descriptor;
    if (!resources_->descriptor(id_, descriptor) || is_buffer(descriptor.kind))
        return {};
    NativeTextureDescriptorResult result;
    result.status.code = NativeStatusCode::Ok;
    switch (descriptor.kind) {
    case NativeResourceKind::texture_2d:
        result.descriptor.resource_type = 3;
        break;
    case NativeResourceKind::volume:
        result.descriptor.resource_type = 4;
        break;
    case NativeResourceKind::cube:
        result.descriptor.resource_type = 5;
        break;
    case NativeResourceKind::surface:
        result.descriptor.resource_type = 1;
        break;
    default:
        return {};
    }
    result.descriptor.width = descriptor.width;
    result.descriptor.height = descriptor.height;
    result.descriptor.depth = descriptor.depth;
    result.descriptor.levels = descriptor.levels;
    result.descriptor.format = descriptor.format;
    result.descriptor.usage = descriptor.usage;
    result.descriptor.pool = descriptor.pool;
    result.descriptor.multisample_type = descriptor.multisample_type;
    return result;
}

NativeValueResult NativeD3d9ResourceView::lod() const {
    std::uint32_t value = 0;
    if (!resources_->get_texture_lod(id_, value))
        return {};
    return {{NativeStatusCode::Ok}, value};
}

NativeLevelDescriptorResult
NativeD3d9ResourceView::texture_level_descriptor(std::uint32_t face, std::uint32_t level) const {
    NativeResourceDescriptor resource;
    if (!resources_->descriptor(id_, resource) || is_buffer(resource.kind) ||
        level >= resource.levels ||
        (resource.kind == NativeResourceKind::cube ? face >= 6 : face != 0))
        return {};
    NativeLevelDescriptorResult result;
    result.status.code = NativeStatusCode::Ok;
    result.descriptor.width = mip_dimension(resource.width, level);
    result.descriptor.height = mip_dimension(resource.height, level);
    result.descriptor.depth =
        resource.kind == NativeResourceKind::volume ? mip_dimension(resource.depth, level) : 1;
    result.descriptor.levels = resource.levels;
    result.descriptor.format = resource.format;
    return result;
}

NativeCpuTextureLevel
NativeD3d9ResourceView::cpu_texture_snapshot_face_level(std::uint32_t face,
                                                        std::uint32_t level) const {
    const auto snapshot = resources_->texture_snapshot(id_, face, level);
    if (!snapshot)
        return {};
    NativeCpuTextureLevel result;
    result.status.code = NativeStatusCode::Ok;
    result.pitch = snapshot.subresource.row_pitch;
    result.size = snapshot.bytes->size();
    result.generation = snapshot.generation;
    return result;
}

NativeByteSnapshot NativeD3d9ResourceView::level_bytes(std::uint32_t face,
                                                       std::uint32_t level) const {
    return {resources_->texture_snapshot(id_, face, level).bytes};
}

bool NativeDeviceState::set_render_state(std::uint32_t state, std::uint32_t value) {
    if (state >= state_.render_states.size() || !render_state_value_valid(state, value))
        return false;
    if (recording_block_) {
        recording_block_->values.render_states[state] = value;
        recording_block_->values.render_state_valid.set(state);
        return true;
    }
    if (!state_.render_state_valid.test(state) || state_.render_states[state] != value) {
        state_.render_states[state] = value;
        state_.render_state_valid.set(state);
        state_.raster_revision = next_raster_revision();
        changed();
    }
    return true;
}

bool NativeDeviceState::get_render_state(std::uint32_t state, std::uint32_t &value) const {
    if (state >= state_.render_states.size() ||
        !render_state_value_valid(state, state_.render_states[state]) ||
        !state_.render_state_valid.test(state))
        return false;
    value = state_.render_states[state];
    return true;
}

bool NativeDeviceState::set_sampler_state(std::uint32_t sampler, std::uint32_t state,
                                          std::uint32_t value) {
    std::uint32_t stage = 0;
    if (!native_sampler_slot(sampler, stage) || state >= state_.sampler_states[stage].size() ||
        !sampler_state_value_valid(state, value))
        return false;
    if (recording_block_) {
        recording_block_->values.sampler_states[stage][state] = value;
        recording_block_->values.sampler_state_valid[stage].set(state);
        return true;
    }
    if (!state_.sampler_state_valid[stage].test(state) ||
        state_.sampler_states[stage][state] != value) {
        state_.sampler_states[stage][state] = value;
        state_.sampler_state_valid[stage].set(state);
        state_.sampling_revision = next_sampling_revision();
        state_.sampler_revision = state_.sampling_revision;
        changed();
    }
    return true;
}

bool NativeDeviceState::get_sampler_state(std::uint32_t sampler, std::uint32_t state,
                                          std::uint32_t &value) const {
    std::uint32_t stage = 0;
    if (!native_sampler_slot(sampler, stage) || state >= state_.sampler_states[stage].size() ||
        !sampler_state_value_valid(state, state_.sampler_states[stage][state]) ||
        !state_.sampler_state_valid[stage].test(state))
        return false;
    value = state_.sampler_states[stage][state];
    return true;
}

bool NativeDeviceState::set_texture_stage_state(std::uint32_t stage, std::uint32_t state,
                                                std::uint32_t value) {
    if (stage >= state_.texture_stage_states.size() ||
        state >= state_.texture_stage_states[stage].size() ||
        !texture_stage_state_value_valid(state, value))
        return false;
    if (recording_block_) {
        recording_block_->values.texture_stage_states[stage][state] = value;
        recording_block_->values.texture_stage_state_valid[stage].set(state);
        return true;
    }
    if (!state_.texture_stage_state_valid[stage].test(state) ||
        state_.texture_stage_states[stage][state] != value) {
        state_.texture_stage_states[stage][state] = value;
        state_.texture_stage_state_valid[stage].set(state);
        state_.fixed_revision = next_fixed_revision();
        changed();
    }
    return true;
}

bool NativeDeviceState::get_texture_stage_state(std::uint32_t stage, std::uint32_t state,
                                                std::uint32_t &value) const {
    if (stage >= state_.texture_stage_states.size() ||
        state >= state_.texture_stage_states[stage].size() ||
        !texture_stage_state_value_valid(state, state_.texture_stage_states[stage][state]) ||
        !state_.texture_stage_state_valid[stage].test(state))
        return false;
    value = state_.texture_stage_states[stage][state];
    return true;
}

bool NativeDeviceState::set_texture(std::uint32_t sampler, std::uint32_t resource) {
    std::uint32_t stage = 0;
    if (!native_sampler_slot(sampler, stage))
        return false;
    if (recording_block_) {
        recording_block_->values.textures[stage] = resource;
        recording_block_->textures.set(stage);
        return true;
    }
    if (state_.textures[stage] != resource) {
        state_.textures[stage] = resource;
        state_.sampling_revision = next_sampling_revision();
        state_.texture_binding_revision = state_.sampling_revision;
        changed();
    }
    return true;
}

bool NativeDeviceState::get_texture(std::uint32_t sampler, std::uint32_t &resource) const {
    std::uint32_t stage = 0;
    if (!native_sampler_slot(sampler, stage))
        return false;
    resource = state_.textures[stage];
    return true;
}

bool NativeDeviceState::set_render_target(std::uint32_t slot, const NativeTargetBinding &target) {
    if (slot >= state_.render_targets.size())
        return false;
    const auto &current = state_.render_targets[slot];
    if (current.view != target.view || current.resource != target.resource ||
        current.face != target.face || current.level != target.level ||
        current.volume != target.volume) {
        state_.render_targets[slot] = target;
        state_.target_binding_revision = next_raster_revision();
        changed();
    }
    return true;
}

bool NativeDeviceState::get_render_target(std::uint32_t slot, NativeTargetBinding &target) const {
    if (slot >= state_.render_targets.size())
        return false;
    target = state_.render_targets[slot];
    return true;
}

bool NativeDeviceState::set_depth_stencil(const NativeTargetBinding &target) {
    const auto &current = state_.depth_stencil;
    if (current.view != target.view || current.resource != target.resource ||
        current.face != target.face || current.level != target.level ||
        current.volume != target.volume) {
        state_.depth_stencil = target;
        state_.target_binding_revision = next_raster_revision();
        changed();
    }
    return true;
}

NativeTargetBinding NativeDeviceState::get_depth_stencil() const {
    return state_.depth_stencil;
}

bool NativeDeviceState::set_viewport(const NativeViewport &viewport) {
    if (viewport.x < 0 || viewport.y < 0 || !viewport.width || !viewport.height ||
        !std::isfinite(viewport.min_z) || !std::isfinite(viewport.max_z))
        return false;
    if (recording_block_) {
        recording_block_->values.viewport = viewport;
        recording_block_->values.viewport_explicit = true;
        recording_block_->viewport = true;
        return true;
    }
    const auto &current = state_.viewport;
    const bool changed_value = !state_.viewport_explicit || current.x != viewport.x ||
                               current.y != viewport.y || current.width != viewport.width ||
                               current.height != viewport.height ||
                               current.min_z != viewport.min_z || current.max_z != viewport.max_z;
    if (changed_value) {
        state_.viewport = viewport;
        state_.viewport_explicit = true;
        state_.raster_revision = next_raster_revision();
        changed();
    }
    return true;
}

NativeViewport NativeDeviceState::get_viewport() const {
    return state_.viewport;
}

bool NativeDeviceState::set_scissor(const NativeScissor &scissor) {
    if (scissor.right < scissor.left || scissor.bottom < scissor.top)
        return false;
    if (recording_block_) {
        recording_block_->values.scissor = scissor;
        recording_block_->values.scissor_explicit = true;
        recording_block_->scissor = true;
        return true;
    }
    const auto &current = state_.scissor;
    const bool changed_value = !state_.scissor_explicit || current.left != scissor.left ||
                               current.top != scissor.top || current.right != scissor.right ||
                               current.bottom != scissor.bottom;
    if (changed_value) {
        state_.scissor = scissor;
        state_.scissor_explicit = true;
        state_.raster_revision = next_raster_revision();
        changed();
    }
    return true;
}

NativeScissor NativeDeviceState::get_scissor() const {
    return state_.scissor;
}

bool NativeDeviceState::set_transform(std::uint32_t state, const float *matrix, std::size_t count) {
    if (!transform_state_valid(state) || !matrix || count != 16)
        return false;
    std::array<float, 16> value{};
    std::copy(matrix, matrix + count, value.begin());
    if (recording_block_) {
        try {
            recording_block_->values.transforms[state] = value;
        } catch (const std::bad_alloc &) {
            return false;
        }
        return true;
    }
    const auto it = state_.transforms.find(state);
    if (it == state_.transforms.end() || it->second != value) {
        state_.transforms[state] = value;
        note_transform_change(state_, state);
        changed();
    }
    return true;
}

bool NativeDeviceState::get_transform(std::uint32_t state, std::array<float, 16> &matrix) const {
    if (!transform_state_valid(state))
        return false;
    const auto it = state_.transforms.find(state);
    if (it == state_.transforms.end())
        return false;
    matrix = it->second;
    return true;
}

bool NativeDeviceState::set_material(const float *values, std::size_t count) {
    if (!values || count != state_.material.size())
        return false;
    std::array<float, 17> material{};
    std::copy(values, values + count, material.begin());
    if (recording_block_) {
        recording_block_->values.material = material;
        recording_block_->material = true;
        return true;
    }
    if (state_.material != material) {
        state_.material = material;
        state_.fixed_revision = next_fixed_revision();
        changed();
    }
    return true;
}

bool NativeDeviceState::set_light(std::uint32_t index, std::uint32_t type, const float *values,
                                  std::size_t count) {
    if (!values || count != 25 || (type != 1 && type != 2 && type != 3) ||
        ((type == 1 || type == 2) &&
         (!(values[20] >= 0.0f) || !(values[21] >= 0.0f) || !(values[22] >= 0.0f))))
        return false;
    NativeLight light;
    light.type = type;
    std::copy(values, values + count, light.values.begin());
    if (recording_block_) {
        try {
            recording_block_->values.lights[index] = light;
        } catch (const std::bad_alloc &) {
            return false;
        }
        return true;
    }
    const auto it = state_.lights.find(index);
    const bool differs = it == state_.lights.end() || it->second.type != light.type ||
                         it->second.values != light.values;
    try {
        state_.lights[index] = light;
        state_.light_enabled.try_emplace(index, false);
    } catch (const std::bad_alloc &) {
        return false;
    }
    if (differs) {
        state_.fixed_revision = next_fixed_revision();
        changed();
    }
    return true;
}

bool NativeDeviceState::get_light(std::uint32_t index, NativeLight &light) const {
    const auto it = state_.lights.find(index);
    if (it == state_.lights.end())
        return false;
    light = it->second;
    return true;
}

bool NativeDeviceState::set_light_enable(std::uint32_t index, bool enabled) {
    const auto current = state_.light_enabled.find(index);
    bool previous = current != state_.light_enabled.end() && current->second;
    if (recording_block_) {
        const auto recorded = recording_block_->values.light_enabled.find(index);
        if (recorded != recording_block_->values.light_enabled.end())
            previous = recorded->second;
    } else if (previous == enabled && current != state_.light_enabled.end()) {
        return true;
    }
    if (enabled && !previous) {
        auto is_enabled = [this](std::uint32_t light_index, bool value) {
            if (recording_block_) {
                const auto recorded = recording_block_->values.light_enabled.find(light_index);
                if (recorded != recording_block_->values.light_enabled.end())
                    return recorded->second;
            }
            return value;
        };
        std::size_t active = 0;
        for (const auto &[light_index, value] : state_.light_enabled)
            active += is_enabled(light_index, value);
        if (recording_block_)
            for (const auto &[light_index, value] : recording_block_->values.light_enabled)
                if (state_.light_enabled.find(light_index) == state_.light_enabled.end())
                    active += value;
        if (active >= 8)
            return false;
    }
    if (recording_block_) {
        try {
            recording_block_->values.light_enabled[index] = enabled;
        } catch (const std::bad_alloc &) {
            return false;
        }
        return true;
    }
    try {
        state_.light_enabled[index] = enabled;
        auto [light, inserted] = state_.lights.try_emplace(index);
        if (inserted)
            light->second = default_native_light();
    } catch (const std::bad_alloc &) {
        return false;
    }
    state_.fixed_revision = next_fixed_revision();
    changed();
    return true;
}

bool NativeDeviceState::get_light_enable(std::uint32_t index, bool &enabled) const {
    if (state_.lights.find(index) == state_.lights.end() &&
        state_.light_enabled.find(index) == state_.light_enabled.end())
        return false;
    const auto it = state_.light_enabled.find(index);
    enabled = it != state_.light_enabled.end() && it->second;
    return true;
}

bool NativeDeviceState::set_clip_plane(std::uint32_t index, const float *values,
                                       std::size_t count) {
    if (index >= 6 || !values || count != 4)
        return false;
    std::array<float, 4> plane{};
    std::copy(values, values + count, plane.begin());
    if (recording_block_) {
        try {
            recording_block_->values.clip_planes[index] = plane;
        } catch (const std::bad_alloc &) {
            return false;
        }
        return true;
    }
    const auto it = state_.clip_planes.find(index);
    if (it == state_.clip_planes.end() || it->second != plane) {
        try {
            state_.clip_planes[index] = plane;
        } catch (const std::bad_alloc &) {
            return false;
        }
        state_.fixed_revision = next_fixed_revision();
        changed();
    }
    return true;
}

bool NativeDeviceState::get_clip_plane(std::uint32_t index, std::array<float, 4> &values) const {
    if (index >= 6)
        return false;
    const auto it = state_.clip_planes.find(index);
    values = it == state_.clip_planes.end() ? std::array<float, 4>{} : it->second;
    return true;
}

bool NativeDeviceState::set_stream_source(std::uint32_t stream,
                                          const NativeStreamBinding &binding) {
    if (stream >= state_.streams.size() || binding.stride > 0xffffu ||
        !stream_frequency_valid(stream, binding.frequency))
        return false;
    if (recording_block_) {
        recording_block_->values.streams[stream].resource = binding.resource;
        recording_block_->values.streams[stream].offset = binding.offset;
        recording_block_->values.streams[stream].stride = binding.stride;
        recording_block_->streams.set(stream);
        return true;
    }
    const auto &current = state_.streams[stream];
    if (current.resource != binding.resource || current.offset != binding.offset ||
        current.stride != binding.stride || current.frequency != binding.frequency) {
        const bool resource_changed = current.resource != binding.resource;
        state_.streams[stream] = binding;
        state_.geometry_revision = next_geometry_revision();
        state_.vertex_layout_revision = state_.geometry_revision;
        if (resource_changed)
            state_.stream_binding_revision = state_.geometry_revision;
        changed();
    }
    return true;
}

bool NativeDeviceState::set_stream_frequency(std::uint32_t stream, std::uint32_t frequency) {
    if (stream >= state_.streams.size() || !stream_frequency_valid(stream, frequency))
        return false;
    if (recording_block_) {
        recording_block_->values.streams[stream].frequency = frequency;
        recording_block_->stream_frequencies.set(stream);
        return true;
    }
    if (state_.streams[stream].frequency != frequency) {
        state_.streams[stream].frequency = frequency;
        state_.geometry_revision = next_geometry_revision();
        state_.vertex_layout_revision = state_.geometry_revision;
        changed();
    }
    return true;
}

bool NativeDeviceState::get_stream_source(std::uint32_t stream,
                                          NativeStreamBinding &binding) const {
    if (stream >= state_.streams.size())
        return false;
    binding = state_.streams[stream];
    return true;
}

bool NativeDeviceState::set_indices(std::uint32_t resource) {
    if (recording_block_) {
        recording_block_->values.indices = resource;
        recording_block_->indices = true;
        return true;
    }
    if (state_.indices != resource) {
        state_.indices = resource;
        state_.geometry_revision = next_geometry_revision();
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_indices() const {
    return state_.indices;
}

bool NativeDeviceState::set_declaration(std::uint32_t declaration) {
    if (declaration != 0 && declarations_.find(declaration) == declarations_.end())
        return false;
    if (recording_block_) {
        recording_block_->values.declaration = declaration;
        recording_block_->values.fvf = 0;
        recording_block_->declaration = true;
        recording_block_->fvf = true;
        return true;
    }
    if (state_.declaration != declaration || state_.fvf != 0) {
        state_.declaration = declaration;
        state_.fvf = 0;
        state_.geometry_revision = next_geometry_revision();
        state_.vertex_layout_revision = state_.geometry_revision;
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_declaration() const {
    return state_.declaration;
}

bool NativeDeviceState::create_vertex_declaration(const NativeVertexElement *elements,
                                                  std::size_t count, std::uint32_t &handle) {
    if (!elements || count == 0 || count > 64 || next_declaration_ == 0)
        return false;
    while (next_declaration_ != 0 && declarations_.find(next_declaration_) != declarations_.end())
        ++next_declaration_;
    if (next_declaration_ == 0)
        return false;
    try {
        std::vector<NativeVertexElement> declaration(elements, elements + count);
        const auto id = next_declaration_++;
        declarations_.emplace(id, std::move(declaration));
        ++declaration_revision_;
        handle = id;
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::register_vertex_declaration(std::uint32_t handle,
                                                    const NativeVertexElement *elements,
                                                    std::size_t count) {
    if (handle == 0 || !elements || count == 0 || count > 64)
        return false;
    const auto existing = declarations_.find(handle);
    if (existing != declarations_.end() && existing->second.size() == count &&
        std::equal(existing->second.begin(), existing->second.end(), elements,
                   [](const NativeVertexElement &a, const NativeVertexElement &b) {
                       return a.stream == b.stream && a.offset == b.offset && a.type == b.type &&
                              a.method == b.method && a.usage == b.usage &&
                              a.usage_index == b.usage_index;
                   }))
        return true;
    try {
        std::vector<NativeVertexElement> declaration(elements, elements + count);
        declarations_.insert_or_assign(handle, std::move(declaration));
        ++declaration_revision_;
        if (state_.declaration == handle) {
            state_.geometry_revision = next_geometry_revision();
            state_.vertex_layout_revision = state_.geometry_revision;
        }
        changed();
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::destroy_vertex_declaration(std::uint32_t handle) {
    if (handle == 0 || declarations_.erase(handle) == 0)
        return false;
    ++declaration_revision_;
    if (state_.declaration == handle) {
        state_.declaration = 0;
        state_.fvf = 0;
        state_.geometry_revision = next_geometry_revision();
        state_.vertex_layout_revision = state_.geometry_revision;
        changed();
    }
    return true;
}

bool NativeDeviceState::vertex_declaration(std::uint32_t handle,
                                           std::vector<NativeVertexElement> &elements) const {
    const auto it = declarations_.find(handle);
    if (it == declarations_.end())
        return false;
    elements = it->second;
    return true;
}

bool NativeDeviceState::set_fvf_declaration(std::uint32_t handle, std::uint32_t fvf) {
    if (handle != 0 && declarations_.find(handle) == declarations_.end())
        return false;
    if (recording_block_) {
        recording_block_->values.declaration = handle;
        recording_block_->values.fvf = fvf;
        recording_block_->declaration = true;
        recording_block_->fvf = true;
        return true;
    }
    if (state_.declaration != handle || state_.fvf != fvf) {
        state_.declaration = handle;
        state_.fvf = fvf;
        state_.geometry_revision = next_geometry_revision();
        state_.vertex_layout_revision = state_.geometry_revision;
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_fvf() const {
    return state_.fvf;
}

NativeValueResult NativeDrawDeviceView::indices() const {
    return {{NativeStatusCode::Ok}, state_->get_indices()};
}

NativeValueResult NativeDrawDeviceView::vertex_declaration() const {
    return {{NativeStatusCode::Ok}, state_->get_declaration()};
}

NativeDeclarationResult NativeDrawDeviceView::declaration_elements(std::uint32_t handle) const {
    std::vector<NativeVertexElement> native_elements;
    if (!state_->vertex_declaration(handle, native_elements))
        return {};
    NativeDeclarationResult result;
    result.status.code = NativeStatusCode::Ok;
    try {
        result.elements.reserve(native_elements.size());
        for (const auto &element : native_elements) {
            result.elements.push_back({static_cast<std::uint16_t>(element.stream),
                                       static_cast<std::uint16_t>(element.offset),
                                       static_cast<std::uint8_t>(element.type),
                                       static_cast<std::uint8_t>(element.method),
                                       static_cast<std::uint8_t>(element.usage),
                                       static_cast<std::uint8_t>(element.usage_index)});
        }
    } catch (const std::bad_alloc &) {
        return {};
    }
    return result;
}

NativeStreamResult NativeDrawDeviceView::stream_source(std::uint32_t stream) const {
    NativeStreamBinding binding;
    if (!state_->get_stream_source(stream, binding))
        return {};
    NativeStreamResult result;
    result.status.code = NativeStatusCode::Ok;
    result.buffer = binding.resource;
    result.offset = binding.offset;
    result.stride = binding.stride;
    return result;
}

NativeValueResult NativeDrawDeviceView::stream_freq(std::uint32_t stream) const {
    NativeStreamBinding binding;
    if (!state_->get_stream_source(stream, binding))
        return {};
    return {{NativeStatusCode::Ok}, binding.frequency};
}

NativeValueResult NativeDrawDeviceView::render_state(std::uint32_t state) const {
    std::uint32_t value = 0;
    if (!state_->get_render_state(state, value))
        return {};
    return {{NativeStatusCode::Ok}, value};
}

NativeValueResult NativeDrawDeviceView::sampler_state(std::uint32_t stage,
                                                      std::uint32_t state) const {
    std::uint32_t value = 0;
    if (!state_->get_sampler_state(stage, state, value))
        return {};
    return {{NativeStatusCode::Ok}, value};
}
NativeValueResult NativeDrawDeviceView::texture(std::uint32_t stage) const {
    std::uint32_t value = 0;
    if (!state_->get_texture(stage, value))
        return {};
    return {{NativeStatusCode::Ok}, value};
}

NativeViewportResult NativeDrawDeviceView::viewport() const {
    NativeViewportResult result;
    result.viewport = state_->get_viewport();
    if (result.viewport.x < 0 || result.viewport.y < 0)
        return result;
    result.status.code = NativeStatusCode::Ok;
    return result;
}

NativeScissorResult NativeDrawDeviceView::scissor() const {
    const auto value = state_->get_scissor();
    return {{NativeStatusCode::Ok}, value.left, value.top, value.right, value.bottom};
}

NativeFloatValuesResult
NativeDrawDeviceView::shader_constants_f(bool pixel, std::uint32_t start,
                                         std::uint32_t register_count) const {
    const std::uint32_t register_limit = pixel ? 224u : 512u;
    if (start > register_limit || register_count > register_limit)
        return {};
    NativeFloatValuesResult result;
    try {
        result.values.resize(std::size_t(register_count) * 4);
    } catch (const std::bad_alloc &) {
        return {};
    }
    const std::uint32_t available = std::min(register_count, register_limit - start);
    if (available && !state_->get_float_constants(pixel, start, result.values.data(), available))
        return {};
    result.status.code = NativeStatusCode::Ok;
    return result;
}

NativeIntegerValuesResult
NativeDrawDeviceView::shader_constants_i(bool pixel, std::uint32_t start,
                                         std::uint32_t register_count) const {
    if (start > 16u || register_count > 16u - start)
        return {};
    NativeIntegerValuesResult result;
    try {
        result.values.resize(std::size_t(register_count) * 4);
    } catch (const std::bad_alloc &) {
        return {};
    }
    if (!state_->get_int_constants(pixel, start, result.values.data(), register_count))
        return {};
    result.status.code = NativeStatusCode::Ok;
    return result;
}

NativeWordValuesResult NativeDrawDeviceView::shader_constants_b(bool pixel, std::uint32_t start,
                                                                std::uint32_t count) const {
    if (start > 16u || count > 16u - start)
        return {};
    NativeWordValuesResult result;
    try {
        result.values.resize(count);
    } catch (const std::bad_alloc &) {
        return {};
    }
    if (!state_->get_bool_constants(pixel, start, result.values.data(), count))
        return {};
    result.status.code = NativeStatusCode::Ok;
    return result;
}

bool NativeDeviceState::set_shader(bool pixel, std::uint32_t handle, const std::uint32_t *bytecode,
                                   std::size_t word_count) {
    if (!handle || !bytecode || !word_count)
        return false;
    auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
    const auto existing = shaders.find(handle);
    if (existing != shaders.end() && existing->second.size() == word_count &&
        std::equal(existing->second.begin(), existing->second.end(), bytecode))
        return true;
    shader_ir::Program program;
    std::string error;
    if (!shader_ir::decode(bytecode, word_count, pixel, &program, &error))
        return false;
    try {
        shaders[handle] = std::vector<std::uint32_t>(bytecode, bytecode + word_count);
        shader_revision_ = next_shader_revision();
        const std::uint32_t active = pixel ? state_.pixel_shader : state_.vertex_shader;
        if (active == handle)
            changed();
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::destroy_shader(bool pixel, std::uint32_t handle) {
    auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
    if (!handle || shaders.erase(handle) == 0)
        return false;
    shader_revision_ = next_shader_revision();
    auto &active = pixel ? state_.pixel_shader : state_.vertex_shader;
    if (active == handle) {
        active = 0;
        changed();
    }
    return true;
}

bool NativeDeviceState::bind_shader(bool pixel, std::uint32_t handle) {
    if (handle) {
        const auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
        if (shaders.find(handle) == shaders.end())
            return false;
    }
    if (recording_block_) {
        auto &active =
            pixel ? recording_block_->values.pixel_shader : recording_block_->values.vertex_shader;
        if (pixel)
            recording_block_->pixel_shader = true;
        else
            recording_block_->vertex_shader = true;
        active = handle;
        return true;
    }
    auto &active = pixel ? state_.pixel_shader : state_.vertex_shader;
    if (active != handle) {
        active = handle;
        changed();
    }
    return true;
}

std::uint32_t NativeDeviceState::get_shader(bool pixel) const {
    return pixel ? state_.pixel_shader : state_.vertex_shader;
}

const std::vector<std::uint32_t> *NativeDeviceState::shader_bytecode_view(bool pixel) const {
    const std::uint32_t active = pixel ? state_.pixel_shader : state_.vertex_shader;
    const auto &shaders = pixel ? pixel_shaders_ : vertex_shaders_;
    const auto it = shaders.find(active);
    return !active || it == shaders.end() ? nullptr : &it->second;
}

bool NativeDeviceState::shader_bytecode(bool pixel, std::vector<std::uint32_t> &out) const {
    const auto *code = shader_bytecode_view(pixel);
    if (!code) {
        out.clear();
        return false;
    }
    try {
        out = *code;
        return true;
    } catch (const std::bad_alloc &) {
        out.clear();
        return false;
    }
}

bool NativeDeviceState::set_float_constants(bool pixel, std::uint32_t start, const float *values,
                                            std::size_t register_count) {
    auto update = [this, pixel, start, values, register_count](const auto &current,
                                                               auto &destination, auto *mask) {
        if ((register_count && !values) || start > current.size() / 4 ||
            register_count > current.size() / 4 - start)
            return false;
        if (!register_count)
            return true;
        if (!mask &&
            !std::memcmp(current.data() + start * 4, values, register_count * 4 * sizeof(float)))
            return true;
        std::copy(values, values + register_count * 4, destination.begin() + start * 4);
        if (mask) {
            for (std::size_t index = start; index < start + register_count; ++index)
                mask->set(index);
        } else {
            ++state_.constant_revision[pixel];
            note_constant_change(state_, pixel, start, start + register_count);
            changed();
        }
        return true;
    };
    if (pixel) {
        auto &recorded = recording_block_ ? recording_block_->values.pixel_float_constants
                                          : state_.pixel_float_constants;
        auto *mask = recording_block_ ? &recording_block_->pixel_float_constants : nullptr;
        return update(state_.pixel_float_constants, recorded, mask);
    }
    auto &recorded = recording_block_ ? recording_block_->values.vertex_float_constants
                                      : state_.vertex_float_constants;
    auto *mask = recording_block_ ? &recording_block_->vertex_float_constants : nullptr;
    return update(state_.vertex_float_constants, recorded, mask);
}

bool NativeDeviceState::set_int_constants(bool pixel, std::uint32_t start,
                                          const std::int32_t *values, std::size_t register_count) {
    auto &constants = pixel ? state_.pixel_int_constants : state_.vertex_int_constants;
    if ((register_count && !values) || start > constants.size() / 4 ||
        register_count > constants.size() / 4 - start)
        return false;
    if (register_count) {
        if (recording_block_) {
            auto &recording_constants = pixel ? recording_block_->values.pixel_int_constants
                                              : recording_block_->values.vertex_int_constants;
            auto &mask = pixel ? recording_block_->pixel_int_constants
                               : recording_block_->vertex_int_constants;
            std::copy(values, values + register_count * 4, recording_constants.begin() + start * 4);
            for (std::size_t index = start; index < start + register_count; ++index)
                mask.set(index);
            return true;
        }
        if (!std::memcmp(constants.data() + start * 4, values,
                         register_count * 4 * sizeof(std::int32_t)))
            return true;
        std::copy(values, values + register_count * 4, constants.begin() + start * 4);
        ++state_.constant_revision[pixel];
        changed();
    }
    return true;
}

bool NativeDeviceState::set_bool_constants(bool pixel, std::uint32_t start,
                                           const std::uint32_t *values, std::size_t count) {
    auto &constants = pixel ? state_.pixel_bool_constants : state_.vertex_bool_constants;
    if ((count && !values) || start > constants.size() || count > constants.size() - start)
        return false;
    if (count) {
        if (recording_block_) {
            auto &recording_constants = pixel ? recording_block_->values.pixel_bool_constants
                                              : recording_block_->values.vertex_bool_constants;
            auto &mask = pixel ? recording_block_->pixel_bool_constants
                               : recording_block_->vertex_bool_constants;
            std::copy(values, values + count, recording_constants.begin() + start);
            for (std::size_t index = start; index < start + count; ++index)
                mask.set(index);
            return true;
        }
        if (!std::memcmp(constants.data() + start, values, count * sizeof(std::uint32_t)))
            return true;
        std::copy(values, values + count, constants.begin() + start);
        ++state_.constant_revision[pixel];
        changed();
    }
    return true;
}

bool NativeDeviceState::get_float_constants(bool pixel, std::uint32_t start, float *values,
                                            std::size_t register_count) const {
    const auto copy = [start, values, register_count](const auto &constants) {
        if ((register_count && !values) || start > constants.size() / 4 ||
            register_count > constants.size() / 4 - start)
            return false;
        if (register_count)
            std::copy_n(constants.begin() + start * 4, register_count * 4, values);
        return true;
    };
    return pixel ? copy(state_.pixel_float_constants) : copy(state_.vertex_float_constants);
}

bool NativeDeviceState::get_int_constants(bool pixel, std::uint32_t start, std::int32_t *values,
                                          std::size_t register_count) const {
    const auto copy = [start, values, register_count](const auto &constants) {
        if ((register_count && !values) || start > constants.size() / 4 ||
            register_count > constants.size() / 4 - start)
            return false;
        if (register_count)
            std::copy_n(constants.begin() + start * 4, register_count * 4, values);
        return true;
    };
    return pixel ? copy(state_.pixel_int_constants) : copy(state_.vertex_int_constants);
}

bool NativeDeviceState::get_bool_constants(bool pixel, std::uint32_t start, std::uint32_t *values,
                                           std::size_t count) const {
    const auto copy = [start, values, count](const auto &constants) {
        if ((count && !values) || start > constants.size() || count > constants.size() - start)
            return false;
        if (count)
            std::copy_n(constants.begin() + start, count, values);
        return true;
    };
    return pixel ? copy(state_.pixel_bool_constants) : copy(state_.vertex_bool_constants);
}

void NativeDeviceState::restore_snapshot(const NativeDeviceSnapshot &snapshot) {
    const std::uint64_t next_revision = state_.revision + 1;
    auto next_constants = state_.constant_revision;
    for (auto &revision : next_constants)
        ++revision;
    state_ = snapshot;
    if (!state_.viewport_explicit)
        state_.viewport = {0, 0, target_width_, target_height_, 0.0f, 1.0f};
    if (!state_.scissor_explicit)
        state_.scissor = {0, 0, static_cast<std::int32_t>(target_width_),
                          static_cast<std::int32_t>(target_height_)};
    state_.revision = next_revision;
    state_.raster_revision = next_raster_revision();
    state_.target_binding_revision = state_.raster_revision;
    state_.fixed_revision = next_fixed_revision();
    state_.constant_revision = next_constants;
    state_.constant_changes = {};
    state_.transform_revision = next_transform_revision();
    state_.sampling_revision = next_sampling_revision();
    state_.sampler_revision = state_.sampling_revision;
    state_.geometry_revision = next_geometry_revision();
    state_.texture_binding_revision = state_.sampling_revision;
    state_.stream_binding_revision = state_.geometry_revision;
    state_.vertex_layout_revision = state_.geometry_revision;
}

NativeViewport NativeDeviceState::resolved_viewport(const NativeDeviceSnapshot &source) const {
    return source.viewport_explicit
               ? source.viewport
               : NativeViewport{0, 0, target_width_, target_height_, 0.0f, 1.0f};
}

NativeScissor NativeDeviceState::resolved_scissor(const NativeDeviceSnapshot &source) const {
    return source.scissor_explicit ? source.scissor
                                   : NativeScissor{0, 0, static_cast<std::int32_t>(target_width_),
                                                   static_cast<std::int32_t>(target_height_)};
}

bool NativeDeviceState::take_view(const NativeViewport &viewport, const NativeScissor &scissor,
                                  bool viewport_explicit, bool scissor_explicit) {
    if (same_view(state_.viewport, viewport) && same_view(state_.scissor, scissor) &&
        state_.viewport_explicit == viewport_explicit &&
        state_.scissor_explicit == scissor_explicit)
        return false;
    state_.viewport = viewport;
    state_.scissor = scissor;
    state_.viewport_explicit = viewport_explicit;
    state_.scissor_explicit = scissor_explicit;
    return true;
}

bool NativeDeviceState::take_geometry(const std::array<NativeStreamBinding, 16> &streams,
                                      std::uint32_t indices, std::uint32_t fvf,
                                      std::uint32_t declaration) {
    bool stream_resources = false, vertex_layout = false;
    for (std::size_t i = 0; i < state_.streams.size(); ++i) {
        const auto &a = state_.streams[i];
        const auto &b = streams[i];
        if (a.resource != b.resource || a.offset != b.offset || a.stride != b.stride ||
            a.frequency != b.frequency) {
            stream_resources |= a.resource != b.resource;
            state_.streams[i] = b;
            vertex_layout = true;
        }
    }
    vertex_layout |= state_.fvf != fvf || state_.declaration != declaration;
    if (!vertex_layout && state_.indices == indices)
        return false;
    state_.indices = indices;
    state_.fvf = fvf;
    state_.declaration = declaration;
    state_.geometry_revision = next_geometry_revision();
    if (stream_resources)
        state_.stream_binding_revision = state_.geometry_revision;
    if (vertex_layout)
        state_.vertex_layout_revision = state_.geometry_revision;
    return true;
}

void NativeDeviceState::sync_snapshot(const NativeDeviceSnapshot &src,
                                      const NativeSyncRevisions *previous,
                                      const NativeSyncRevisions *previous_own) {
    // A category is settled while neither side wrote it since the last call.
    const NativeSyncRevisions own(state_), theirs(src);
    const bool known = previous && previous_own;
    const auto settled = [&](auto category) {
        return known && category(*previous) == category(theirs) &&
               category(*previous_own) == category(own);
    };
    auto update = [](auto &dst, const auto &value) {
        if (dst == value)
            return false;
        dst = value;
        return true;
    };
    auto update_bytes = [](auto &dst, const auto &value) {
        if (!std::memcmp(dst.data(), value.data(), dst.size() * sizeof(dst[0])))
            return false;
        dst = value;
        return true;
    };
    bool differs = false;
    bool raster = false;
    if (!settled([](const auto &r) { return r.raster; })) {
        raster = update(state_.render_states, src.render_states);
        raster |= update(state_.render_state_valid, src.render_state_valid);
    }
    raster |= take_view(resolved_viewport(src), resolved_scissor(src), src.viewport_explicit,
                        src.scissor_explicit);
    if (raster)
        state_.raster_revision = next_raster_revision();

    bool fixed = false;
    if (!settled([](const auto &r) { return r.fixed; })) {
        fixed = update(state_.texture_stage_states, src.texture_stage_states);
        fixed |= update(state_.texture_stage_state_valid, src.texture_stage_state_valid);
        fixed |= update_bytes(state_.material, src.material);
        fixed |= update(state_.light_enabled, src.light_enabled);
        fixed |= update(state_.clip_planes, src.clip_planes);
        if (!same_lights(state_.lights, src.lights)) {
            state_.lights = src.lights;
            fixed = true;
        }
    }
    if (fixed)
        state_.fixed_revision = next_fixed_revision();
    bool transforms = false;
    if (!settled([](const auto &r) { return r.transform; })) {
        std::array<std::uint32_t, std::tuple_size_v<decltype(src.transform_changes)>>
            changed_states;
        bool listed = known;
        for (const bool source : {false, true}) {
            std::size_t count = 0;
            listed = listed &&
                     transform_changes_since(source ? src : state_,
                                             source ? previous->transform : previous_own->transform,
                                             changed_states, count);
            for (std::size_t n = 0; listed && n < count; ++n) {
                const auto value = src.transforms.find(changed_states[n]);
                if (value == src.transforms.end())
                    listed = false;
                else
                    transforms |= update(state_.transforms[changed_states[n]], value->second);
            }
        }
        if (!listed)
            transforms |= update(state_.transforms, src.transforms);
    }
    if (transforms)
        state_.transform_revision = next_transform_revision();

    bool vs_constants = false, ps_constants = false;
    const auto constants_known = [&](bool pixel) {
        return known && constant_changes_known(src, pixel, previous->constants[pixel]) &&
               constant_changes_known(state_, pixel, previous_own->constants[pixel]);
    };
    const auto sync_changes = [&](bool pixel, const auto &source, auto &destination) {
        const bool own_changed = copy_constant_changes(
            state_, pixel, previous_own->constants[pixel], source, destination);
        return copy_constant_changes(src, pixel, previous->constants[pixel], source, destination) ||
               own_changed;
    };
    if (settled([](const auto &r) { return r.constants[0]; })) {
    } else if (constants_known(false)) {
        vs_constants =
            sync_changes(false, src.vertex_float_constants, state_.vertex_float_constants);
    } else {
        vs_constants = update_bytes(state_.vertex_float_constants, src.vertex_float_constants);
        vs_constants |= update(state_.vertex_int_constants, src.vertex_int_constants);
        vs_constants |= update(state_.vertex_bool_constants, src.vertex_bool_constants);
    }
    if (settled([](const auto &r) { return r.constants[1]; })) {
    } else if (constants_known(true)) {
        ps_constants = sync_changes(true, src.pixel_float_constants, state_.pixel_float_constants);
    } else {
        ps_constants = update_bytes(state_.pixel_float_constants, src.pixel_float_constants);
        ps_constants |= update(state_.pixel_int_constants, src.pixel_int_constants);
        ps_constants |= update(state_.pixel_bool_constants, src.pixel_bool_constants);
    }
    state_.constant_revision[0] += vs_constants;
    state_.constant_revision[1] += ps_constants;

    if (!settled([](const auto &r) { return r.sampling; })) {
        bool samplers = false;
        if (!settled([](const auto &r) { return r.samplers; })) {
            samplers = update(state_.sampler_states, src.sampler_states);
            samplers |= update(state_.sampler_state_valid, src.sampler_state_valid);
        }
        const bool textures = update(state_.textures, src.textures);
        const bool sampling = samplers || textures;
        if (sampling)
            state_.sampling_revision = next_sampling_revision();
        if (samplers)
            state_.sampler_revision = state_.sampling_revision;
        if (textures)
            state_.texture_binding_revision = state_.sampling_revision;
        differs |= sampling;
    }
    differs |= take_geometry(src.streams, src.indices, src.fvf, src.declaration);
    differs |= update(state_.vertex_shader, src.vertex_shader);
    differs |= update(state_.pixel_shader, src.pixel_shader);
    if (differs || raster || fixed || transforms || vs_constants || ps_constants)
        changed();
}

std::uint8_t *NativeStateWriter::write(const NativeDeviceState &state,
                                       const NativeDeviceState &targets, std::uint8_t *to) {
    const auto &s = state.snapshot();
    const auto &t = targets.snapshot();
    std::uint32_t parts = 0;
    std::uint8_t *at = to + sizeof parts;
    if (known_ && revision_ == s.revision && target_revision_ == t.revision) {
        std::memcpy(to, &parts, sizeof parts);
        return at;
    }
    const auto differs = [&](std::uint64_t &sent, std::uint64_t revision) {
        const bool changed = !known_ || sent != revision;
        sent = revision;
        return changed;
    };
    if (differs(raster_, s.raster_revision)) {
        parts |= change_raster;
        put_word_changes(at, known_, render_states_, s.render_states);
        put_word_changes(at, known_, render_state_valid_, s.render_state_valid);
    }
    const auto viewport = targets.resolved_viewport(s);
    const auto scissor = targets.resolved_scissor(s);
    const std::array<bool, 2> set{s.viewport_explicit, s.scissor_explicit};
    if (!known_ || set != explicit_ || !same_view(viewport, viewport_) ||
        !same_view(scissor, scissor_)) {
        parts |= change_view;
        put(at, viewport);
        put(at, scissor);
        put(at, set);
        viewport_ = viewport;
        scissor_ = scissor;
        explicit_ = set;
    }
    if (differs(fixed_, s.fixed_revision)) {
        parts |= change_fixed;
        put(at, s.texture_stage_states);
        put(at, s.texture_stage_state_valid);
        put(at, s.material);
        if (!same_lights(lights_, s.lights) || light_enabled_ != s.light_enabled ||
            clip_planes_ != s.clip_planes) {
            parts |= change_lights;
            put(at, new FixedMaps{s.lights, s.light_enabled, s.clip_planes});
            lights_ = s.lights;
            light_enabled_ = s.light_enabled;
            clip_planes_ = s.clip_planes;
        }
    }
    const auto transform = transform_;
    if (differs(transform_, s.transform_revision)) {
        parts |= change_transforms;
        std::array<std::uint32_t, std::tuple_size_v<decltype(s.transform_changes)>> states;
        std::size_t count = 0;
        if (known_ && transform_changes_since(s, transform, states, count)) {
            put(at, std::uint32_t(count));
            for (std::size_t n = 0; n < count; ++n) {
                put(at, states[n]);
                put(at, s.transforms.at(states[n]));
            }
        } else {
            put(at, std::uint32_t(s.transforms.size()));
            for (const auto &[index, matrix] : s.transforms) {
                put(at, index);
                put(at, matrix);
            }
        }
    }
    if (differs(samplers_, s.sampler_revision)) {
        parts |= change_samplers;
        put_word_changes(at, known_, sampler_states_, s.sampler_states);
        put_word_changes(at, known_, sampler_state_valid_, s.sampler_state_valid);
    }
    if (differs(textures_, s.texture_binding_revision)) {
        parts |= change_textures;
        put(at, s.textures);
    }
    const bool declared = differs(declarations_, state.declaration_revision());
    if (s.declaration && (declared || declaration_ != s.declaration)) {
        const auto found = state.declarations().find(s.declaration);
        if (found != state.declarations().end() && found->second.size() <= 64) {
            parts |= change_declaration;
            put(at, s.declaration);
            put(at, std::uint32_t(found->second.size()));
            for (const auto &element : found->second)
                put(at, element);
        }
    }
    declaration_ = s.declaration;
    if (differs(geometry_, s.geometry_revision)) {
        parts |= change_geometry;
        put(at, s.streams);
        put(at, s.indices);
        put(at, s.fvf);
        put(at, s.declaration);
    }
    if (differs(targets_, t.target_binding_revision)) {
        parts |= change_targets;
        put(at, t.render_targets);
        put(at, t.depth_stencil);
    }
    const bool shaders_changed = differs(shaders_, state.shader_revision());
    if (shaders_changed)
        for (auto &sent : sent_shaders_)
            sent.clear();
    const std::array<std::uint32_t, 2> bound{s.vertex_shader, s.pixel_shader};
    for (const bool pixel : {false, true}) {
        if (!bound[pixel] || (!shaders_changed && bound[pixel] == bound_shaders_[pixel]) ||
            sent_shaders_[pixel].count(bound[pixel]))
            continue;
        const auto *code = state.shader_bytecode_view(pixel);
        if (!code)
            continue;
        parts |= change_code << unsigned(pixel);
        put(at, new std::vector<std::uint32_t>(*code));
        sent_shaders_[pixel].insert(bound[pixel]);
        bound_shaders_[pixel] = ~bound[pixel];
    }
    if (!known_ || bound != bound_shaders_) {
        parts |= change_shaders;
        put(at, bound);
        bound_shaders_ = bound;
    }
    for (const bool pixel : {false, true}) {
        const auto since = constants_[pixel];
        if (!differs(constants_[pixel], s.constant_revision[pixel]))
            continue;
        if (known_ && (pixel ? put_constant_changes(at, s, pixel, since, s.pixel_float_constants,
                                                    pixel_constants_)
                             : put_constant_changes(at, s, pixel, since, s.vertex_float_constants,
                                                    vertex_constants_))) {
            parts |= change_constants << unsigned(pixel);
            continue;
        }
        parts |= change_all_constants << unsigned(pixel);
        if (pixel) {
            put(at, s.pixel_float_constants);
            put(at, s.pixel_int_constants);
            put(at, s.pixel_bool_constants);
            pixel_constants_ = s.pixel_float_constants;
        } else {
            put(at, s.vertex_float_constants);
            put(at, s.vertex_int_constants);
            put(at, s.vertex_bool_constants);
            vertex_constants_ = s.vertex_float_constants;
        }
    }
    known_ = true;
    revision_ = s.revision;
    target_revision_ = t.revision;
    std::memcpy(to, &parts, sizeof parts);
    return at;
}

bool NativeDeviceState::changes_only(const std::uint8_t *from, const Registers &registers) const {
    const auto parts = take<std::uint32_t>(from);
    constexpr std::uint32_t known = change_raster | change_samplers | change_textures |
                                    change_geometry | change_constants | change_constants << 1u;
    if (parts & ~known)
        return false;
    if ((parts & change_raster) && (!take_same_words(from, state_.render_states) ||
                                    !take_same_words(from, state_.render_state_valid)))
        return false;
    if ((parts & change_samplers) && (!take_same_words(from, state_.sampler_states) ||
                                      !take_same_words(from, state_.sampler_state_valid)))
        return false;
    if ((parts & change_textures) && !take_same(from, state_.textures))
        return false;
    if (parts & change_geometry) {
        const auto streams = take<std::array<NativeStreamBinding, 16>>(from);
        for (std::size_t n = 0; n < streams.size(); ++n) {
            const auto &now = streams[n], &old = state_.streams[n];
            if (now.resource != old.resource || now.offset != old.offset ||
                now.stride != old.stride || now.frequency != old.frequency)
                return false;
        }
        if (!take_same(from, state_.indices) || !take_same(from, state_.fvf) ||
            !take_same(from, state_.declaration))
            return false;
    }
    if ((parts & change_constants) &&
        !same_constants(from, state_.vertex_float_constants, &registers))
        return false;
    return !(parts & (change_constants << 1u)) ||
           same_constants(from, state_.pixel_float_constants, nullptr);
}

const std::uint8_t *NativeDeviceState::read_changes(const std::uint8_t *from) {
    const auto parts = take<std::uint32_t>(from);
    if (!parts)
        return from;
    bool differs = false, raster = false;
    if (parts & change_raster) {
        raster = take_word_changes(from, state_.render_states);
        raster |= take_word_changes(from, state_.render_state_valid);
    }
    if (parts & change_view) {
        const auto viewport = take<NativeViewport>(from);
        const auto scissor = take<NativeScissor>(from);
        const auto set = take<std::array<bool, 2>>(from);
        raster |= take_view(viewport, scissor, set[0], set[1]);
    }
    if (raster)
        state_.raster_revision = next_raster_revision();
    differs |= raster;
    if (parts & change_fixed) {
        bool fixed = take_changed(from, state_.texture_stage_states);
        fixed |= take_changed(from, state_.texture_stage_state_valid);
        fixed |= take_changed(from, state_.material);
        if (parts & change_lights) {
            const std::unique_ptr<FixedMaps> maps(take<FixedMaps *>(from));
            state_.lights = std::move(maps->lights);
            state_.light_enabled = std::move(maps->light_enabled);
            state_.clip_planes = std::move(maps->clip_planes);
            fixed = true;
        }
        if (fixed)
            state_.fixed_revision = next_fixed_revision();
        differs |= fixed;
    }
    if (parts & change_transforms) {
        bool transforms = false;
        for (auto count = take<std::uint32_t>(from); count; --count)
            transforms |= take_changed(from, state_.transforms[take<std::uint32_t>(from)]);
        if (transforms)
            state_.transform_revision = next_transform_revision();
        differs |= transforms;
    }
    bool samplers = false, textures = false;
    if (parts & change_samplers) {
        samplers = take_word_changes(from, state_.sampler_states);
        samplers |= take_word_changes(from, state_.sampler_state_valid);
    }
    if (parts & change_textures)
        textures = take_changed(from, state_.textures);
    if (samplers || textures) {
        state_.sampling_revision = next_sampling_revision();
        if (samplers)
            state_.sampler_revision = state_.sampling_revision;
        if (textures)
            state_.texture_binding_revision = state_.sampling_revision;
        differs = true;
    }
    if (parts & change_declaration) {
        const auto handle = take<std::uint32_t>(from);
        std::array<NativeVertexElement, 64> elements;
        const auto count = take<std::uint32_t>(from);
        for (std::uint32_t n = 0; n < count; ++n)
            elements[n] = take<NativeVertexElement>(from);
        register_vertex_declaration(handle, elements.data(), count);
    }
    if (parts & change_geometry) {
        const auto streams = take<std::array<NativeStreamBinding, 16>>(from);
        const auto indices = take<std::uint32_t>(from), fvf = take<std::uint32_t>(from),
                   declaration = take<std::uint32_t>(from);
        differs |= take_geometry(streams, indices, fvf, declaration);
    }
    if (parts & change_targets) {
        const auto colors = take<std::array<NativeTargetBinding, 4>>(from);
        for (std::uint32_t slot = 0; slot < colors.size(); ++slot)
            set_render_target(slot, colors[slot]);
        set_depth_stencil(take<NativeTargetBinding>(from));
    }
    std::array<std::unique_ptr<std::vector<std::uint32_t>>, 2> code;
    for (const bool pixel : {false, true})
        if (parts & (change_code << unsigned(pixel)))
            code[pixel].reset(take<std::vector<std::uint32_t> *>(from));
    if (parts & change_shaders) {
        const auto bound = take<std::array<std::uint32_t, 2>>(from);
        for (const bool pixel : {false, true}) {
            if (code[pixel])
                set_shader(pixel, bound[pixel], code[pixel]->data(), code[pixel]->size());
            bind_shader(pixel, bound[pixel]);
        }
    }
    std::array<bool, 2> constants{};
    if (parts & (change_constants << 0u))
        constants[0] = take_constant_changes(from, state_.vertex_float_constants);
    if (parts & (change_all_constants << 0u)) {
        constants[0] = take_changed(from, state_.vertex_float_constants);
        constants[0] |= take_changed(from, state_.vertex_int_constants);
        constants[0] |= take_changed(from, state_.vertex_bool_constants);
    }
    if (parts & (change_constants << 1u))
        constants[1] = take_constant_changes(from, state_.pixel_float_constants);
    if (parts & (change_all_constants << 1u)) {
        constants[1] = take_changed(from, state_.pixel_float_constants);
        constants[1] |= take_changed(from, state_.pixel_int_constants);
        constants[1] |= take_changed(from, state_.pixel_bool_constants);
    }
    for (const bool pixel : {false, true})
        state_.constant_revision[pixel] += constants[pixel];
    if (differs || constants[0] || constants[1])
        changed();
    return from;
}

bool NativeDeviceState::create_state_block(std::uint32_t type, NativeStateBlock &block) const {
    if (recording_block_ || (type != native_state_block_all && type != native_state_block_pixel &&
                             type != native_state_block_vertex))
        return false;

    NativeStateBlock created;
    created.type = type;
    try {
        if (type == native_state_block_all) {
            created.values.render_state_valid = state_.render_state_valid;
            created.values.texture_stage_state_valid = state_.texture_stage_state_valid;
            for (std::uint32_t stage = 0; stage < native_sampler_slot_count; ++stage) {
                for (std::uint32_t state = 1; state <= 13; ++state)
                    created.values.sampler_state_valid[stage].set(state);
                created.textures.set(stage);
            }
            for (std::uint32_t stream = 0; stream < 16; ++stream) {
                created.streams.set(stream);
                created.stream_frequencies.set(stream);
            }
            created.viewport = created.scissor = created.material = true;
            created.indices = created.fvf = created.declaration = true;
            created.vertex_shader = created.pixel_shader = true;
            created.all_lights = true;
            created.vertex_float_constants.set();
            created.pixel_float_constants.set();
            created.vertex_int_constants.set();
            created.pixel_int_constants.set();
            created.vertex_bool_constants.set();
            created.pixel_bool_constants.set();
            for (std::uint32_t state = 0; state < 512; ++state)
                if (transform_state_valid(state))
                    created.values.transforms.emplace(state, std::array<float, 16>{});
            for (std::uint32_t index = 0; index < 6; ++index)
                created.values.clip_planes.emplace(index, std::array<float, 4>{});
        } else {
            const auto *render_states = type == native_state_block_pixel
                                            ? pixel_state_block_render_states
                                            : vertex_state_block_render_states;
            const std::size_t render_count = type == native_state_block_pixel
                                                 ? std::size(pixel_state_block_render_states)
                                                 : std::size(vertex_state_block_render_states);
            for (std::size_t i = 0; i < render_count; ++i)
                created.values.render_state_valid.set(render_states[i]);

            if (type == native_state_block_pixel) {
                for (std::uint32_t stage = 0; stage < 8; ++stage)
                    for (const std::uint32_t state :
                         {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 22u, 23u, 26u, 27u, 28u, 32u})
                        created.values.texture_stage_state_valid[stage].set(state);
                for (std::uint32_t sampler = 0; sampler < native_sampler_slot_count; ++sampler)
                    for (std::uint32_t state = 1; state <= 12; ++state)
                        created.values.sampler_state_valid[sampler].set(state);
                created.textures.set();
                created.pixel_shader = true;
                created.pixel_float_constants.set();
                created.pixel_int_constants.set();
                created.pixel_bool_constants.set();
            } else {
                for (std::uint32_t stage = 0; stage < 8; ++stage) {
                    created.values.texture_stage_state_valid[stage].set(11);
                    created.values.texture_stage_state_valid[stage].set(24);
                }
                for (std::uint32_t sampler = 0; sampler < native_sampler_slot_count; ++sampler)
                    created.values.sampler_state_valid[sampler].set(13);
                created.stream_frequencies.set();
                created.vertex_shader = created.fvf = created.declaration = true;
                created.all_lights = true;
                created.vertex_float_constants.set();
                created.vertex_int_constants.set();
                created.vertex_bool_constants.set();
            }
        }
    } catch (const std::bad_alloc &) {
        return false;
    }
    if (!capture_state_block(created))
        return false;
    block = std::move(created);
    return true;
}

bool NativeDeviceState::begin_state_block() {
    if (recording_block_)
        return false;
    try {
        recording_block_.emplace();
        recording_block_->type = native_state_block_all;
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::end_state_block(NativeStateBlock &block) {
    if (!recording_block_)
        return false;
    try {
        block = std::move(*recording_block_);
        recording_block_.reset();
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::capture_state_block(NativeStateBlock &block) const {
    try {
        std::map<std::uint32_t, NativeLight> captured_lights;
        std::map<std::uint32_t, bool> captured_light_enabled;
        if (block.all_lights) {
            captured_lights = state_.lights;
            captured_light_enabled = state_.light_enabled;
        }
        auto &values = block.values;
        visit_set_bits(values.render_state_valid, [&](std::size_t state) {
            values.render_states[state] = state_.render_states[state];
        });
        for (std::size_t stage = 0; stage < values.sampler_state_valid.size(); ++stage)
            visit_set_bits(values.sampler_state_valid[stage], [&](std::size_t state) {
                values.sampler_states[stage][state] = state_.sampler_states[stage][state];
            });
        for (std::size_t stage = 0; stage < values.texture_stage_state_valid.size(); ++stage)
            visit_set_bits(values.texture_stage_state_valid[stage], [&](std::size_t state) {
                values.texture_stage_states[stage][state] =
                    state_.texture_stage_states[stage][state];
            });
        visit_set_bits(block.textures,
                       [&](std::size_t stage) { values.textures[stage] = state_.textures[stage]; });
        for (std::uint32_t stream = 0; stream < block.streams.size(); ++stream) {
            if (block.streams.test(stream)) {
                values.streams[stream].resource = state_.streams[stream].resource;
                values.streams[stream].offset = state_.streams[stream].offset;
                values.streams[stream].stride = state_.streams[stream].stride;
            }
            if (block.stream_frequencies.test(stream))
                values.streams[stream].frequency = state_.streams[stream].frequency;
        }
        if (block.viewport) {
            values.viewport = state_.viewport;
            values.viewport_explicit = true;
        }
        if (block.scissor) {
            values.scissor = state_.scissor;
            values.scissor_explicit = true;
        }
        if (block.material)
            values.material = state_.material;
        for (auto &[index, transform] : values.transforms) {
            const auto current = state_.transforms.find(index);
            transform =
                current == state_.transforms.end() ? std::array<float, 16>{} : current->second;
        }
        if (block.all_lights) {
            values.lights = std::move(captured_lights);
            values.light_enabled = std::move(captured_light_enabled);
        } else {
            for (auto &[index, light] : values.lights) {
                const auto current = state_.lights.find(index);
                light = current == state_.lights.end() ? default_native_light() : current->second;
            }
            for (auto &[index, enabled] : values.light_enabled) {
                const auto current = state_.light_enabled.find(index);
                enabled = current != state_.light_enabled.end() && current->second;
            }
        }
        for (auto &[index, plane] : values.clip_planes) {
            const auto current = state_.clip_planes.find(index);
            plane = current == state_.clip_planes.end() ? std::array<float, 4>{} : current->second;
        }
        if (block.indices)
            values.indices = state_.indices;
        if (block.fvf)
            values.fvf = state_.fvf;
        if (block.declaration)
            values.declaration = state_.declaration;
        if (block.vertex_shader)
            values.vertex_shader = state_.vertex_shader;
        if (block.pixel_shader)
            values.pixel_shader = state_.pixel_shader;
        copy_register_ranges<4, false>(block.vertex_float_constants, state_.vertex_float_constants,
                                       values.vertex_float_constants);
        copy_register_ranges<4, false>(block.pixel_float_constants, state_.pixel_float_constants,
                                       values.pixel_float_constants);
        copy_register_ranges<4, false>(block.vertex_int_constants, state_.vertex_int_constants,
                                       values.vertex_int_constants);
        copy_register_ranges<4, false>(block.pixel_int_constants, state_.pixel_int_constants,
                                       values.pixel_int_constants);
        copy_register_ranges<1, false>(block.vertex_bool_constants, state_.vertex_bool_constants,
                                       values.vertex_bool_constants);
        copy_register_ranges<1, false>(block.pixel_bool_constants, state_.pixel_bool_constants,
                                       values.pixel_bool_constants);
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeDeviceState::apply_state_block(const NativeStateBlock &block) {
    try {
        std::map<std::uint32_t, NativeLight> next_lights;
        std::map<std::uint32_t, bool> next_light_enabled;
        if (block.all_lights || !block.values.lights.empty() ||
            !block.values.light_enabled.empty()) {
            std::size_t active_lights = 0;
            if (block.all_lights) {
                for (const auto &[index, enabled] : block.values.light_enabled)
                    active_lights += enabled;
            } else {
                for (const auto &[index, value] : state_.light_enabled) {
                    const auto it = block.values.light_enabled.find(index);
                    active_lights += (it != block.values.light_enabled.end() ? it->second : value);
                }
                for (const auto &[index, value] : block.values.light_enabled)
                    if (state_.light_enabled.find(index) == state_.light_enabled.end())
                        active_lights += value;
            }
            if (active_lights > 8)
                return false;

            if (block.all_lights) {
                next_lights = block.values.lights;
                next_light_enabled = block.values.light_enabled;
                for (const auto &[index, enabled] : next_light_enabled)
                    if (enabled && next_lights.find(index) == next_lights.end())
                        next_lights.emplace(index, default_native_light());
            } else {
                next_lights = state_.lights;
                next_light_enabled = state_.light_enabled;
                for (const auto &[index, value] : block.values.lights)
                    next_lights[index] = value;
                for (const auto &[index, value] : block.values.light_enabled) {
                    next_light_enabled[index] = value;
                    if (value && next_lights.find(index) == next_lights.end())
                        next_lights.emplace(index, default_native_light());
                }
            }
        }

        auto &next = state_;
        // One flag per revision, so that restoring a shader constant does not make
        // every other category look rewritten.
        bool other = false, raster = false, sampling = false, texture_binding = false,
             fixed = false, geometry = false, vertex_layout = false, stream_binding = false;
        std::array<bool, 2> constants{};
        auto assign = [](bool &differs, auto &destination, const auto &value) {
            if (destination != value) {
                destination = value;
                differs = true;
            }
        };
        visit_set_bits(block.values.render_state_valid, [&](std::size_t state) {
            raster |= !next.render_state_valid.test(state);
            assign(raster, next.render_states[state], block.values.render_states[state]);
            next.render_state_valid.set(state);
        });
        for (std::size_t stage = 0; stage < block.values.sampler_state_valid.size(); ++stage)
            visit_set_bits(block.values.sampler_state_valid[stage], [&](std::size_t state) {
                sampling |= !next.sampler_state_valid[stage].test(state);
                assign(sampling, next.sampler_states[stage][state],
                       block.values.sampler_states[stage][state]);
                next.sampler_state_valid[stage].set(state);
            });
        for (std::size_t stage = 0; stage < block.values.texture_stage_state_valid.size(); ++stage)
            visit_set_bits(block.values.texture_stage_state_valid[stage], [&](std::size_t state) {
                fixed |= !next.texture_stage_state_valid[stage].test(state);
                assign(fixed, next.texture_stage_states[stage][state],
                       block.values.texture_stage_states[stage][state]);
                next.texture_stage_state_valid[stage].set(state);
            });
        visit_set_bits(block.textures, [&](std::size_t stage) {
            assign(texture_binding, next.textures[stage], block.values.textures[stage]);
        });
        visit_set_bits(block.streams, [&](std::size_t stream) {
            assign(stream_binding, next.streams[stream].resource,
                   block.values.streams[stream].resource);
            assign(vertex_layout, next.streams[stream].offset, block.values.streams[stream].offset);
            assign(vertex_layout, next.streams[stream].stride, block.values.streams[stream].stride);
        });
        visit_set_bits(block.stream_frequencies, [&](std::size_t stream) {
            assign(vertex_layout, next.streams[stream].frequency,
                   block.values.streams[stream].frequency);
        });
        if (block.viewport) {
            const auto &viewport = block.values.viewport;
            if (next.viewport.x != viewport.x || next.viewport.y != viewport.y ||
                next.viewport.width != viewport.width || next.viewport.height != viewport.height ||
                next.viewport.min_z != viewport.min_z || next.viewport.max_z != viewport.max_z) {
                next.viewport = viewport;
                raster = true;
            }
            assign(raster, next.viewport_explicit, block.values.viewport_explicit);
        }
        if (block.scissor) {
            const auto &scissor = block.values.scissor;
            if (next.scissor.left != scissor.left || next.scissor.top != scissor.top ||
                next.scissor.right != scissor.right || next.scissor.bottom != scissor.bottom) {
                next.scissor = scissor;
                raster = true;
            }
            assign(raster, next.scissor_explicit, block.values.scissor_explicit);
        }
        if (block.material)
            assign(fixed, next.material, block.values.material);
        for (const auto &[index, value] : block.values.transforms) {
            auto current = next.transforms.find(index);
            if (current == next.transforms.end() || current->second != value) {
                next.transforms[index] = value;
                note_transform_change(next, index);
                other = true;
            }
        }
        if (block.all_lights || !block.values.lights.empty() ||
            !block.values.light_enabled.empty()) {
            if (next.lights.size() != next_lights.size() ||
                next.light_enabled != next_light_enabled) {
                fixed = true;
            } else {
                for (const auto &[index, value] : next_lights) {
                    const auto cur = next.lights.find(index);
                    if (cur == next.lights.end() || cur->second.type != value.type ||
                        cur->second.values != value.values) {
                        fixed = true;
                        break;
                    }
                }
            }
            next.lights = std::move(next_lights);
            next.light_enabled = std::move(next_light_enabled);
        }
        for (const auto &[index, value] : block.values.clip_planes) {
            const auto current = next.clip_planes.find(index);
            if (current == next.clip_planes.end() || current->second != value) {
                next.clip_planes[index] = value;
                fixed = true;
            }
        }
        if (block.indices)
            assign(geometry, next.indices, block.values.indices);
        if (block.fvf)
            assign(vertex_layout, next.fvf, block.values.fvf);
        if (block.declaration) {
            const std::uint32_t decl =
                (block.values.declaration == 0 ||
                 declarations_.find(block.values.declaration) != declarations_.end())
                    ? block.values.declaration
                    : 0u;
            assign(vertex_layout, next.declaration, decl);
        }
        if (block.vertex_shader) {
            const std::uint32_t vs =
                (block.values.vertex_shader == 0 ||
                 vertex_shaders_.find(block.values.vertex_shader) != vertex_shaders_.end())
                    ? block.values.vertex_shader
                    : 0u;
            assign(other, next.vertex_shader, vs);
        }
        if (block.pixel_shader) {
            const std::uint32_t ps =
                (block.values.pixel_shader == 0 ||
                 pixel_shaders_.find(block.values.pixel_shader) != pixel_shaders_.end())
                    ? block.values.pixel_shader
                    : 0u;
            assign(other, next.pixel_shader, ps);
        }
        std::array<std::size_t, 2> first{}, end{};
        std::array<bool, 2> floats{}, others{};
        floats[0] = copy_register_ranges<4, true>(block.vertex_float_constants,
                                                  block.values.vertex_float_constants,
                                                  next.vertex_float_constants, &first[0], &end[0]);
        floats[1] = copy_register_ranges<4, true>(block.pixel_float_constants,
                                                  block.values.pixel_float_constants,
                                                  next.pixel_float_constants, &first[1], &end[1]);
        others[0] = copy_register_ranges<4, true>(block.vertex_int_constants,
                                                  block.values.vertex_int_constants,
                                                  next.vertex_int_constants);
        others[1] = copy_register_ranges<4, true>(
            block.pixel_int_constants, block.values.pixel_int_constants, next.pixel_int_constants);
        others[0] |= copy_register_ranges<1, true>(block.vertex_bool_constants,
                                                   block.values.vertex_bool_constants,
                                                   next.vertex_bool_constants);
        others[1] |= copy_register_ranges<1, true>(block.pixel_bool_constants,
                                                   block.values.pixel_bool_constants,
                                                   next.pixel_bool_constants);
        for (const bool pixel : {false, true}) {
            constants[pixel] = floats[pixel] || others[pixel];
            if (!constants[pixel])
                continue;
            ++next.constant_revision[pixel];
            if (!others[pixel])
                note_constant_change(next, pixel, first[pixel], end[pixel]);
        }
        vertex_layout |= stream_binding;
        geometry |= vertex_layout;
        const bool samplers = sampling;
        sampling |= texture_binding;
        if (geometry)
            next.geometry_revision = next_geometry_revision();
        if (stream_binding)
            next.stream_binding_revision = next.geometry_revision;
        if (vertex_layout)
            next.vertex_layout_revision = next.geometry_revision;
        if (sampling)
            next.sampling_revision = next_sampling_revision();
        if (samplers)
            next.sampler_revision = next.sampling_revision;
        if (texture_binding)
            next.texture_binding_revision = next.sampling_revision;
        if (raster)
            next.raster_revision = next_raster_revision();
        if (fixed)
            next.fixed_revision = next_fixed_revision();
        if (other || raster || sampling || fixed || geometry || constants[0] || constants[1])
            ++next.revision;
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeD3d9Device::create_state_block(std::uint32_t handle, std::uint32_t type) {
    if (!handle || state_blocks_.find(handle) != state_blocks_.end())
        return false;
    NativeStateBlock block;
    if (!state_.create_state_block(type, block))
        return false;
    try {
        state_blocks_.emplace(handle, std::move(block));
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeD3d9Device::begin_state_block() {
    return state_.begin_state_block();
}

bool NativeD3d9Device::end_state_block(std::uint32_t handle) {
    if (!handle || state_blocks_.find(handle) != state_blocks_.end())
        return false;
    try {
        const auto [it, inserted] = state_blocks_.try_emplace(handle);
        if (!inserted)
            return false;
        if (!state_.end_state_block(it->second)) {
            state_blocks_.erase(it);
            return false;
        }
        return true;
    } catch (const std::bad_alloc &) {
        return false;
    }
}

bool NativeD3d9Device::capture_state_block(std::uint32_t handle) {
    auto it = state_blocks_.find(handle);
    if (it == state_blocks_.end() || state_.recording_state_block())
        return false;
    return state_.capture_state_block(it->second);
}

bool NativeD3d9Device::apply_state_block(std::uint32_t handle) {
    const auto it = state_blocks_.find(handle);
    if (it == state_blocks_.end() || state_.recording_state_block())
        return false;
    return state_.apply_state_block(it->second);
}

bool NativeD3d9Device::destroy_state_block(std::uint32_t handle) {
    return state_blocks_.erase(handle) != 0;
}

void NativeD3d9Device::clear_state_blocks() {
    state_blocks_.clear();
}

} // namespace d3d9_gl
