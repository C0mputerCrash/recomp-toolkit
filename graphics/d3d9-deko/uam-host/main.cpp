#include "uam_api.h"
#include "../shader_cache.h"
#include "../shader_2d.h"
#include "../shader_simple_output.h"
#include "../shader_merged.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

bool compile_shader(const std::string &stage, const std::filesystem::path &source_path,
                    const std::filesystem::path &output_path, const std::string &cache_dir = {}) {
    std::ifstream input(source_path, std::ios::binary);
    if (!input) {
        std::cerr << "Cannot open " << source_path << '\n';
        return false;
    }
    const std::string source{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
    if (input.bad())
        return false;
    auto result =
        uam::compile(stage == "vert" ? uam::Stage::Vertex : uam::Stage::Fragment, source.c_str());
    if (!result.ok || result.dksh.empty()) {
        std::cerr << source_path << ": " << result.log << '\n';
        return false;
    }
    std::ofstream output(output_path, std::ios::binary);
    output.write(reinterpret_cast<const char *>(result.dksh.data()), result.dksh.size());
    return bool(output) &&
           (cache_dir.empty() || d3d9_deko::shader_cache::save(cache_dir, source, result.dksh));
}

int compile_batch(const std::filesystem::path &source, const std::filesystem::path &output,
                  bool cache) {
    std::error_code ec;
    std::filesystem::create_directories(output, ec);
    if (ec)
        return 2;
    const auto cache_dir = output / "cache";
    if (cache) {
        std::filesystem::create_directories(cache_dir, ec);
        if (ec)
            return 2;
    }
    std::vector<std::filesystem::path> files;
    std::filesystem::directory_iterator entries(source, ec);
    if (ec)
        return 2;
    for (const auto &entry : entries) {
        const auto ext = entry.path().extension();
        if (entry.is_regular_file() && (ext == ".vert" || ext == ".frag"))
            files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    bool ok = !files.empty();
    for (const auto &file : files) {
        auto dest = output / file.filename();
        dest.replace_extension(".dksh");
        const auto start = std::chrono::steady_clock::now();
        const bool compiled = compile_shader(file.extension() == ".vert" ? "vert" : "frag", file,
                                             dest, cache ? cache_dir.string() : std::string{});
        const auto elapsed =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        std::cout << file.filename().string() << '\t' << std::fixed << std::setprecision(3)
                  << elapsed << '\t' << (compiled ? 1 : 0) << '\n';
        ok &= compiled;
    }
    return ok ? 0 : 1;
}

int verify_cache(const std::filesystem::path &source, const std::string &directory) {
    std::error_code ec;
    std::filesystem::directory_iterator entries(source, ec);
    if (ec)
        return 2;
    unsigned count = 0, failed = 0;
    for (const auto &entry : entries) {
        const auto ext = entry.path().extension();
        if (!entry.is_regular_file() || (ext != ".vert" && ext != ".frag"))
            continue;
        ++count;
        std::ifstream input(entry.path(), std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(input),
                               std::istreambuf_iterator<char>()};
        std::vector<std::uint8_t> bytes;
        if (!input || input.bad() || !d3d9_deko::shader_cache::load(directory, text, bytes)) {
            std::cerr << "Cache miss or invalid entry: " << entry.path() << '\n';
            ++failed;
        }
    }
    std::cout << "Cache entries verified " << count - failed << '/' << count << '\n';
    return count && !failed ? 0 : 1;
}

int specialize_cache(const std::filesystem::path &input_dir,
                     const std::filesystem::path &output_dir, bool simple_output,
                     const std::vector<std::uint16_t> &merged) {
    std::error_code ec;
    if (!std::filesystem::is_directory(input_dir, ec) || ec ||
        std::filesystem::exists(output_dir, ec) || ec ||
        !std::filesystem::create_directories(output_dir, ec) || ec)
        return 2;
    unsigned compiled = 0, skipped = 0, failed = 0;
    for (const auto &entry : std::filesystem::directory_iterator(input_dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".d9k")
            continue;
        std::ifstream input(entry.path(), std::ios::binary);
        std::array<std::uint32_t, 6> header{};
        if (!input.read(reinterpret_cast<char *>(header.data()), sizeof(header)) ||
            header[0] != d3d9_deko::shader_cache::magic ||
            header[1] != d3d9_deko::shader_cache::version ||
            header[2] > d3d9_deko::shader_cache::max_size) {
            ++failed;
            continue;
        }
        std::string source(header[2], '\0');
        std::vector<std::uint8_t> original;
        if (!input.read(source.data(), source.size()) ||
            entry.path().filename().string() != d3d9_deko::shader_cache::filename(source) ||
            !d3d9_deko::shader_cache::load(input_dir.string(), source, original)) {
            ++failed;
            continue;
        }
        std::vector<std::uint16_t> used;
        const bool specialized = !merged.empty()
                                     ? d3d9_deko::specialize_vertex_merged(source, merged, used)
                                 : simple_output ? d3d9_deko::specialize_pixel_simple_output(source)
                                                 : d3d9_deko::specialize_pixel_sampler_2d(source);
        if (!specialized) {
            ++skipped;
            continue;
        }
        auto result = uam::compile(merged.empty() ? uam::Stage::Fragment : uam::Stage::Vertex,
                                   source.c_str());
        if (!result.ok ||
            !d3d9_deko::shader_cache::save(output_dir.string(), source, result.dksh)) {
            std::cerr << entry.path() << ": " << result.log << '\n';
            ++failed;
        } else {
            ++compiled;
        }
    }
    std::cout << (!merged.empty() ? "Merged"
                  : simple_output ? "Simple output"
                                  : "2D")
              << " variants compiled=" << compiled << " skipped=" << skipped << " failed=" << failed
              << '\n';
    return compiled && !failed ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
    constexpr char merged_option[] = "--specialize-cache-merged=";
    if (argc == 4 && std::string(argv[1]).rfind(merged_option, 0) == 0) {
        const auto registers = d3d9_deko::parse_registers(argv[1] + sizeof(merged_option) - 1);
        if (registers.empty())
            return 2;
        uam::init(true);
        const int result = specialize_cache(argv[2], argv[3], false, registers);
        uam::shutdown();
        return result;
    }
    if (argc != 4 ||
        (std::string(argv[1]) != "vert" && std::string(argv[1]) != "frag" &&
         std::string(argv[1]) != "--batch" && std::string(argv[1]) != "--cache-batch" &&
         std::string(argv[1]) != "--verify-cache" &&
         std::string(argv[1]) != "--specialize-cache-2d" &&
         std::string(argv[1]) != "--specialize-cache-simple")) {
        std::cerr
            << "Usage: deko_uam_host <vert|frag> <source> <output>\n"
               "       deko_uam_host --batch|--cache-batch <source-directory> <output-directory>\n"
               "       deko_uam_host --verify-cache <source-directory> <cache-directory>\n"
               "       deko_uam_host --specialize-cache-2d|--specialize-cache-simple "
               "<cache-directory> <new-directory>\n"
               "       deko_uam_host --specialize-cache-merged=<registers> "
               "<cache-directory> <new-directory>\n";
        return 2;
    }
    if (std::string(argv[1]) == "--verify-cache")
        return verify_cache(argv[2], argv[3]);
    uam::init(true);
    if (std::string(argv[1]) == "--specialize-cache-2d" ||
        std::string(argv[1]) == "--specialize-cache-simple") {
        const int result = specialize_cache(
            argv[2], argv[3], std::string(argv[1]) == "--specialize-cache-simple", {});
        uam::shutdown();
        return result;
    }
    const bool batch = std::string(argv[1]) == "--batch" || std::string(argv[1]) == "--cache-batch";
    const int result =
        batch ? compile_batch(argv[2], argv[3], std::string(argv[1]) == "--cache-batch")
              : (compile_shader(argv[1], argv[2], argv[3]) ? 0 : 1);
    uam::shutdown();
    return result;
}
