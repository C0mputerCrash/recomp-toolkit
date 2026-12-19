#include "uam_api.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main(int argc, char **argv) {
    if (argc != 4 || (std::string(argv[1]) != "vert" && std::string(argv[1]) != "frag")) {
        std::cerr << "Usage: deko_uam_host <vert|frag> <source> <output>\n";
        return 2;
    }
    std::ifstream input(argv[2], std::ios::binary);
    if (!input) {
        std::cerr << "Cannot open source\n";
        return 2;
    }
    const std::string source{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
    if (input.bad())
        return 2;
    uam::init(true);
    auto result = uam::compile(
        std::string(argv[1]) == "vert" ? uam::Stage::Vertex : uam::Stage::Fragment, source.c_str());
    uam::shutdown();
    if (!result.ok || result.dksh.empty()) {
        std::cerr << result.log << '\n';
        return 1;
    }
    std::ofstream output(argv[3], std::ios::binary);
    output.write(reinterpret_cast<const char *>(result.dksh.data()), result.dksh.size());
    return output ? 0 : 2;
}
