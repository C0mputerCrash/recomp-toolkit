#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <set>
#include <string>
#include <vector>

// Counts shader invocations per draw on the desktop GL backend and writes one
// CSV row per draw. RECOMP_DRAW_COST names the output directory;
// RECOMP_DRAW_COST_EVERY selects how many presents lie between two samples.
struct DrawCostProbe {
#if defined(_WIN32)
#define DRAW_COST_CALL __stdcall
#else
#define DRAW_COST_CALL
#endif
    struct Row {
        std::uint64_t vs = 0, ps = 0;
        std::uint32_t target = 0, width = 0, height = 0, format = 0, depth_format = 0, colors = 0;
        std::uint32_t alpha_func = 0, fog = 0, srgb = 0, point_sprite = 0, major = 0;
        std::uint32_t sampled = 0, null_mask = 0, shadow = 0, cube = 0, volume = 0;
        std::uint32_t blend = 0, depth_test = 0, depth_write = 0, depth_func = 0, color_mask = 0;
        std::uint32_t primitives = 0;
    };

    bool begin(std::uint64_t frame) {
        static const char *root = std::getenv("RECOMP_DRAW_COST");
        static const std::uint64_t every = [] {
            const char *value = std::getenv("RECOMP_DRAW_COST_EVERY");
            const auto parsed = value ? std::strtoull(value, nullptr, 10) : 0;
            return parsed ? parsed : 600ull;
        }();
        return root && *root && frame && frame % every == 0;
    }

    template <class Load> bool open(Load load) {
        if (!loaded) {
            loaded = true;
            ok = load(gen, "glGenQueries") && load(begin_query, "glBeginQuery") &&
                 load(end_query, "glEndQuery") && load(get, "glGetQueryObjectui64v");
            if (ok)
                gen(std::int32_t(queries.size()), queries.data());
        }
        if (!ok)
            return false;
        for (std::size_t n = 0; n < queries.size(); ++n)
            begin_query(kinds[n], queries[n]);
        return true;
    }

    void close(std::uint64_t frame, const Row &r) {
        std::array<std::uint64_t, 5> values{};
        for (std::size_t n = 0; n < queries.size(); ++n)
            end_query(kinds[n]);
        for (std::size_t n = 0; n < queries.size(); ++n)
            get(queries[n], 0x8866, &values[n]);
        if (frame != current) {
            current = frame;
            number = 0;
            out.close();
            out.open(std::string(std::getenv("RECOMP_DRAW_COST")) + "/draws-" +
                     std::to_string(frame) + ".csv");
            out << "n,vs,ps,target,width,height,format,depth_format,colors,alpha_func,fog,srgb,"
                   "point_sprite,major,sampled,null,shadow,cube,volume,blend,depth_test,"
                   "depth_write,depth_func,color_mask,primitives,vs_calls,fs_calls,samples,"
                   "clipped,time_ns\n";
        }
        char text[512];
        std::snprintf(
            text, sizeof(text),
            "%u,%016llx,%016llx,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
            "%llu,%llu,%llu,%llu,%llu\n",
            number++, (unsigned long long)r.vs, (unsigned long long)r.ps, r.target, r.width,
            r.height, r.format, r.depth_format, r.colors, r.alpha_func, r.fog, r.srgb,
            r.point_sprite, r.major, r.sampled, r.null_mask, r.shadow, r.cube, r.volume, r.blend,
            r.depth_test, r.depth_write, r.depth_func, r.color_mask, r.primitives,
            (unsigned long long)values[0], (unsigned long long)values[1],
            (unsigned long long)values[2], (unsigned long long)values[3],
            (unsigned long long)values[4]);
        out << text;
        out.flush();
    }

    std::uint64_t shader(const std::vector<std::uint32_t> &code, bool pixel) {
        std::uint64_t hash = 14695981039346656037ull;
        for (const auto word : code)
            hash = (hash ^ word) * 1099511628211ull;
        if (dumped.insert(hash).second) {
            char name[40];
            std::snprintf(name, sizeof(name), "/%s_%016llx.bin", pixel ? "ps" : "vs",
                          (unsigned long long)hash);
            std::ofstream file(std::string(std::getenv("RECOMP_DRAW_COST")) + name,
                               std::ios::binary);
            file.write(reinterpret_cast<const char *>(code.data()), code.size() * 4);
        }
        return hash;
    }

  private:
    static constexpr std::array<std::uint32_t, 5> kinds{0x82f0, 0x82f4, 0x8914, 0x82f7, 0x88bf};
    void(DRAW_COST_CALL *gen)(std::int32_t, std::uint32_t *) = nullptr;
    void(DRAW_COST_CALL *begin_query)(std::uint32_t, std::uint32_t) = nullptr;
    void(DRAW_COST_CALL *end_query)(std::uint32_t) = nullptr;
    void(DRAW_COST_CALL *get)(std::uint32_t, std::uint32_t, std::uint64_t *) = nullptr;
    bool loaded = false, ok = false;
    std::array<std::uint32_t, 5> queries{};
    std::uint64_t current = 0;
    std::uint32_t number = 0;
    std::ofstream out;
    std::set<std::uint64_t> dumped;
};
#undef DRAW_COST_CALL
