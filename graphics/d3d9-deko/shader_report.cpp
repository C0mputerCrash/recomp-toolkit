#include "shader_program.h"
#include "shader_specialize.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace {

bool read_source(const std::filesystem::path &path, std::string &source, bool remove_version) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    std::string raw{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (input.bad())
        return false;
    source.clear();
    for (std::size_t n = 0; n < raw.size(); ++n) {
        if (raw[n] == '\r') {
            source += '\n';
            if (n + 1 < raw.size() && raw[n + 1] == '\n')
                ++n;
        } else {
            source += raw[n];
        }
    }
    if (remove_version) {
        const auto newline = source.find('\n');
        if (newline == std::string::npos)
            return false;
        source.erase(0, newline + 1);
    }
    return true;
}

std::uint32_t word_at(const std::vector<std::uint8_t> &data, std::size_t offset) {
    return std::uint32_t(data[offset]) | (std::uint32_t(data[offset + 1]) << 8) |
           (std::uint32_t(data[offset + 2]) << 16) | (std::uint32_t(data[offset + 3]) << 24);
}

bool shader_end(const std::vector<std::uint8_t> &data, std::size_t start, std::size_t &end) {
    std::size_t pos = start + 4;
    for (unsigned n = 0; n < 65536 && pos <= data.size() && data.size() - pos >= 4; ++n) {
        const auto token = word_at(data, pos);
        const auto op = token & 0xffffu;
        if (op == 0xffffu) {
            if (token != 0x0000ffffu)
                return false;
            end = pos + 4;
            return true;
        }
        if (op != 0xfffeu && (op > 95 || (token & 0x80000000u)))
            return false;
        const std::size_t operands = op == 0xfffeu ? (token >> 16) & 0x7fffu : (token >> 24) & 15u;
        if (operands + 1 > (data.size() - pos) / 4)
            return false;
        pos += (operands + 1) * 4;
    }
    return false;
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2 && argc != 4) {
        std::cerr << "Usage: d3d9_deko_shader_report <corpus> [<shader-sources> <output>]\n";
        return 2;
    }
    std::error_code ec;
    std::string common, vertex, fragment;
    if (argc == 4) {
        const std::filesystem::path sources(argv[2]);
        if (!read_source(sources / "interpreter_common.glsl", common, false) ||
            !read_source(sources / "interpreter_vsh.glsl", vertex, true) ||
            !read_source(sources / "interpreter_fsh.glsl", fragment, true)) {
            std::cerr << "Cannot read shader sources\n";
            return 2;
        }
        std::filesystem::create_directories(argv[3], ec);
        if (ec) {
            std::cerr << "Cannot create output directory: " << ec.message() << '\n';
            return 2;
        }
    }
    std::filesystem::directory_iterator files(argv[1], ec);
    if (ec) {
        std::cerr << "Cannot open directory: " << ec.message() << '\n';
        return 2;
    }
    std::set<std::vector<std::uint32_t>> seen;
    unsigned accepted[2]{}, fast[2]{}, jit[2]{}, rejected = 0, unreadable = 0;
    for (const auto &entry : files) {
        if (!entry.is_regular_file(ec) || ec) {
            ec.clear();
            continue;
        }
        const auto size = entry.file_size(ec);
        if (ec || size > 64 * 1024 * 1024) {
            ++unreadable;
            ec.clear();
            continue;
        }
        std::ifstream input(entry.path(), std::ios::binary);
        std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
        if (!input || (size && !input.read(reinterpret_cast<char *>(data.data()), size))) {
            ++unreadable;
            continue;
        }
        for (std::size_t pos = 0; pos <= data.size() && data.size() - pos >= 4; ++pos) {
            const auto version = word_at(data, pos);
            const auto kind = version >> 16, major = (version >> 8) & 255u;
            if ((kind != 0xfffe && kind != 0xffff) || (major != 2 && major != 3) ||
                (version & 255u) > 1)
                continue;
            std::size_t end;
            if (!shader_end(data, pos, end))
                continue;
            std::vector<std::uint32_t> words;
            for (auto at = pos; at < end; at += 4)
                words.push_back(word_at(data, at));
            if (seen.insert(words).second) {
                const bool pixel = kind == 0xffff;
                d3d9_deko::ShaderProgram program;
                std::string error;
                if (!d3d9_deko::compile_shader(words.data(), words.size(), pixel, program, error)) {
                    ++rejected;
                    std::cout << "rejected " << entry.path().filename().string()
                              << " offset=" << pos << " stage=" << (pixel ? "ps" : "vs")
                              << " reason=" << error << '\n';
                } else {
                    ++accepted[pixel];
                    fast[pixel] +=
                        pixel ? program.fast_pixel.mode != 0 : program.fast_vertex.mode != 0;
                    const bool eligible = d3d9_deko::jit_eligible(program, pixel);
                    jit[pixel] += eligible;
                    if (argc == 4 && eligible) {
                        const auto source = d3d9_deko::specialize(program, pixel, common.c_str(),
                                                                  vertex.c_str(), fragment.c_str());
                        const auto name = std::string(pixel ? "ps-" : "vs-") +
                                          std::to_string(accepted[pixel]) +
                                          (pixel ? ".frag" : ".vert");
                        std::ofstream output(std::filesystem::path(argv[3]) / name,
                                             std::ios::binary | std::ios::trunc);
                        output << source;
                        if (!output) {
                            std::cerr << "Cannot write " << name << '\n';
                            return 2;
                        }
                        std::cout << "exported " << name << " from "
                                  << entry.path().filename().string() << " offset=" << pos << '\n';
                    }
                }
            }
            pos = end - 1;
        }
    }
    std::cout << "accepted_vs=" << accepted[0] << " accepted_ps=" << accepted[1]
              << " fast_vs=" << fast[0] << " fast_ps=" << fast[1] << " jit_vs=" << jit[0]
              << " jit_ps=" << jit[1] << " rejected=" << rejected << " unreadable=" << unreadable
              << '\n';
    return rejected || unreadable || seen.empty() ? 1 : 0;
}
