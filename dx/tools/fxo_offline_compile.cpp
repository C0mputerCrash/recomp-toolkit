#include "../d3dx9_effect_disk_cache.h"
#include "../d3dx9_effect_recovery.h"
#include "../d3dx9_fxo_source_capture.h"
#include "../../platform/os.h"
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {
template <typename Method> Method d3dx_method(void *object, unsigned slot) {
    return reinterpret_cast<Method>((*static_cast<void ***>(object))[slot]);
}

void release_d3dx(void *object) {
    d3dx_method<uint32_t (*)(void *)>(object, 2)(object);
}

using NativeObj = std::unique_ptr<void, decltype(&release_d3dx)>;
using NativeFxCreate = int32_t (*)(const void *, uint32_t, const void *, void *, uint32_t, void **,
                                   void **);

const char *blob_data(void *blob) {
    return d3dx_method<const char *(*)(void *)>(blob, 3)(blob);
}

uint32_t blob_size(void *blob) {
    return d3dx_method<uint32_t (*)(void *)>(blob, 4)(blob);
}
} // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(
            stderr,
            "Usage: fxo_offline_compile <fxo-sources-dir> <out-fxo-cache-dir> [identity]\n");
        return 2;
    }
    const std::string src_dir = argv[1];
    const std::string out_dir = argv[2];
    const std::string identity = argc >= 4 ? argv[3] : "anno-fxo-v1";

    void *mod = os_dlopen_system("d3dx9_40.dll");
    if (!mod) {
        std::fprintf(stderr, "fxo_offline_compile: cannot load system d3dx9_40.dll\n");
        return 1;
    }
    auto create = reinterpret_cast<NativeFxCreate>(os_dlsym(mod, "D3DXCreateEffectCompiler"));
    if (!create) {
        std::fprintf(stderr, "fxo_offline_compile: D3DXCreateEffectCompiler not found\n");
        return 1;
    }

    std::filesystem::create_directories(out_dir);
    EffectCompileDiskCache cache(out_dir, identity);

    unsigned total = 0, compiled = 0, failed = 0;
    for (const auto &entry : std::filesystem::directory_iterator(src_dir)) {
        if (!entry.is_regular_file())
            continue;
        auto rec = FxoSourceCapture::load(entry.path().string());
        if (!rec) {
            std::fprintf(stderr, "[skip] invalid RKFXSRC1: %s\n", entry.path().string().c_str());
            continue;
        }
        ++total;
        std::string source = rec->source;
        bool ok = false;
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            void *raw_compiler = nullptr, *raw_parse_msg = nullptr, *raw_bytecode = nullptr,
                 *raw_comp_msg = nullptr;
            int32_t hr = create(source.data(), uint32_t(source.size()), nullptr, nullptr,
                                rec->flags, &raw_compiler, &raw_parse_msg);
            NativeObj compiler(raw_compiler, release_d3dx);
            NativeObj parse_msg(raw_parse_msg, release_d3dx);
            const bool entered = hr >= 0 && compiler;
            if (entered) {
                using Compile = int32_t (*)(void *, uint32_t, void **, void **);
                hr = d3dx_method<Compile>(compiler.get(), 59)(compiler.get(), rec->flags,
                                                              &raw_bytecode, &raw_comp_msg);
            }
            NativeObj comp_msg(raw_comp_msg, release_d3dx);
            NativeObj bytecode(raw_bytecode, release_d3dx);
            void *msg = comp_msg ? comp_msg.get() : parse_msg.get();
            std::string diag;
            if (msg && blob_size(msg))
                diag.assign(blob_data(msg), blob_size(msg));
            if (hr < 0 || !bytecode || !blob_size(bytecode.get())) {
                std::string cmd;
                if (entered && promote_over_budget_effect_shader(source, diag, cmd))
                    continue;
                std::fprintf(stderr, "[fail] %s hr=%08x %s\n",
                             entry.path().filename().string().c_str(), uint32_t(hr), diag.c_str());
                break;
            }
            const EffectCompileKey key{rec->source, rec->flags, true};
            if (!cache.store(key, blob_data(bytecode.get()), blob_size(bytecode.get()),
                             diag.c_str())) {
                std::fprintf(stderr, "[fail] cache.store failed for %s\n",
                             entry.path().filename().string().c_str());
                break;
            }
            ++compiled;
            ok = true;
            break;
        }
        if (!ok)
            ++failed;
    }
    std::printf("fxo_offline_compile: total=%u compiled=%u failed=%u out=%s id=%s\n", total,
                compiled, failed, out_dir.c_str(), identity.c_str());
    return failed ? 1 : 0;
}
