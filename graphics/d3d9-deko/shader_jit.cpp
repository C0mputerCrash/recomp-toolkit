#include "shader_jit.h"
#include "shader_2d.h"
#include "shader_cache.h"
#include "shader_cache_pack.h"
#include "shader_specialize.h"
#include "jit_sources.h"
#include "shader_simple_output.h"
#include "shader_merged.h"
#include "uam_api.h"
#include "../../platform/os.h"

#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <pthread.h>
#include <tuple>
#include <utility>

namespace d3d9_deko {
namespace {

void dump_source(const char *resources, const std::string &source, bool pixel) {
    const char *enabled = os_getenv("RECOMP_DEKO3D_SHADER_DUMP");
    if (!enabled || enabled[0] != '1' || !resources || !resources[0])
        return;
    const std::string directory = std::string(resources) + "/deko-shader-dump";
    os_mkdir(directory.c_str());
    auto name = shader_cache::filename(source);
    name.replace(name.size() - 4, 4, pixel ? ".frag" : ".vert");
    const auto path = directory + "/" + name;
    std::ifstream existing(path, std::ios::binary);
    if (existing) {
        const std::string previous{std::istreambuf_iterator<char>(existing),
                                   std::istreambuf_iterator<char>()};
        if (previous != source)
            std::fprintf(stderr, "[deko3d-jit] shader dump collision: %s\n", name.c_str());
        return;
    }
    std::ofstream output(path, std::ios::binary);
    output.write(source.data(), source.size());
    if (!output)
        std::fprintf(stderr, "[deko3d-jit] cannot write shader dump: %s\n", name.c_str());
}

} // namespace

struct ShaderJit::Impl {
    struct Entry {
        Status status = Status::pending;
        bool pixel = false;
        std::string source, error;
        std::vector<std::uint8_t> dksh;
    };
    std::mutex mutex;
    std::condition_variable wake;
    std::map<std::tuple<const ShaderProgram *, bool, bool, std::uint32_t>, Entry> entries;
    std::deque<Entry *> jobs;
    pthread_t thread{};
    std::size_t accepted = 0;
    std::uint64_t cache_hits = 0, cache_misses = 0;
    shader_cache::Pack cache_pack;
    std::string pack_resources;
    bool started = false, stopping = false;

    static void *run(void *arg) {
        auto &self = *static_cast<Impl *>(arg);
        uam::init(true);
        for (;;) {
            std::unique_lock<std::mutex> lock(self.mutex);
            self.wake.wait(lock, [&] { return self.stopping || !self.jobs.empty(); });
            if (self.stopping)
                break;
            Entry *entry = self.jobs.front();
            self.jobs.pop_front();
            lock.unlock();
            auto result = uam::compile(entry->pixel ? uam::Stage::Fragment : uam::Stage::Vertex,
                                       entry->source.c_str());
            lock.lock();
            entry->source.clear();
            entry->error = std::move(result.log);
            entry->dksh = std::move(result.dksh);
            entry->status = result.ok && !entry->dksh.empty() ? Status::ready : Status::failed;
        }
        uam::shutdown();
        return nullptr;
    }

    ~Impl() {
        if (!started)
            return;
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        pthread_join(thread, nullptr);
    }

    bool start() {
        if (started)
            return true;
        pthread_attr_t attr;
        if (pthread_attr_init(&attr))
            return false;
        const int stack = pthread_attr_setstacksize(&attr, 8 * 1024 * 1024);
        const int result = stack ? stack : pthread_create(&thread, &attr, run, this);
        pthread_attr_destroy(&attr);
        return started = result == 0;
    }
};

ShaderJit::ShaderJit() : impl_(std::make_unique<Impl>()) {}
ShaderJit::~ShaderJit() = default;

ShaderJit::Status ShaderJit::request(const ShaderProgram &program, bool pixel,
                                     std::vector<std::uint8_t> &dksh, std::string &error,
                                     bool samplers_2d, bool simple_output, const PixelState *state,
                                     const std::vector<std::uint16_t> *merged) {
    if (((samplers_2d || simple_output || state) && !pixel) || (merged && pixel))
        return Status::unsupported;
    auto &i = *impl_;
    std::lock_guard<std::mutex> lock(i.mutex);
    const auto key = std::make_tuple(&program, samplers_2d, simple_output,
                                     state    ? pixel_state_key(*state) | 0x80000000u
                                     : merged ? 0x40000000u
                                              : 0u);
    auto found = i.entries.find(key);
    if (found == i.entries.end()) {
        auto source = state ? specialize_pixel_state(program, *state)
                            : specialize(program, pixel, jit_sources::common, jit_sources::vsh,
                                         jit_sources::fsh);
        std::vector<std::uint16_t> used;
        if (source.empty() || (merged && !specialize_vertex_merged(source, *merged, used)) ||
            (samplers_2d && !specialize_pixel_sampler_2d(source)) ||
            (simple_output && !specialize_pixel_simple_output(source))) {
            i.entries[key].status = Status::unsupported;
            return Status::unsupported;
        }
        const char *resources = os_getenv("RECOMP_RESOURCES_DIR");
        if (resources && resources[0] && i.pack_resources != resources) {
            i.pack_resources = resources;
            i.cache_pack.open(i.pack_resources + "/deko-cache.d9pk");
        }
        if (resources && resources[0] &&
            (i.cache_pack.load(source, dksh) ||
             shader_cache::load(std::string(resources) + "/deko-cache", source, dksh))) {
            ++i.cache_hits;
            return Status::ready;
        }
        ++i.cache_misses;
        dump_source(resources, source, pixel);
        // Specialized variants are shipped as offline-compiled cache entries.
        // Fall back to the generic shader when the cache lacks this variant.
        if (samplers_2d || simple_output || state || merged) {
            i.entries[key].status = Status::unsupported;
            return Status::unsupported;
        }
        const char *runtime_uam = os_getenv("RECOMP_DEKO3D_RUNTIME_UAM");
        if (!runtime_uam || runtime_uam[0] != '1') {
            i.entries[key].status = Status::unsupported;
            return Status::unsupported;
        }
        if (i.accepted >= 128) {
            i.entries[key].status = Status::unsupported;
            return Status::unsupported;
        }
        if (!i.start()) {
            error = "cannot start UAM compiler thread";
            auto &entry = i.entries[key];
            entry.status = Status::failed;
            entry.error = error;
            return Status::failed;
        }
        auto &entry = i.entries[key];
        ++i.accepted;
        entry.pixel = pixel;
        entry.source = std::move(source);
        i.jobs.push_back(&entry);
        i.wake.notify_one();
        return Status::pending;
    }
    auto &entry = found->second;
    if (entry.status == Status::ready)
        dksh = entry.dksh;
    if (entry.status == Status::failed)
        error = entry.error;
    return entry.status;
}

std::uint64_t ShaderJit::cache_hits() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->cache_hits;
}

std::uint64_t ShaderJit::cache_misses() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->cache_misses;
}

} // namespace d3d9_deko
