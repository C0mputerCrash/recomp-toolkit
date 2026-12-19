#include "shader_jit.h"
#include "jit_sources.h"
#include "uam_api.h"

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <pthread.h>
#include <utility>

namespace d3d9_deko {
namespace {

std::string literal(const Word &word) {
    std::string result = "uvec4(";
    for (unsigned i = 0; i < 4; ++i) {
        if (i)
            result += ',';
        result += std::to_string(word[i]) + 'u';
    }
    return result + ')';
}

std::string specialize(const ShaderProgram &program, bool pixel) {
    using namespace d3d9_gl::shader_ir;
    if (program.words.size() % 6 || program.instruction_count() < 3 ||
        program.instruction_count() > 128)
        return {};
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        if (program.words[n][2] & 0xc0000000u)
            return {};
        const auto op = program.words[n][0];
        if (!(op <= kM3x2 || (op >= kPow && op <= kMova) || op == kTexkill || op == kTex ||
              op == kExpp || op == kLogp || op == kCnd || op == kCmp || op == kDp2add ||
              op == kDsx || op == kDsy || op == kTexldl) ||
            op == kLoop || (op >= kEndloop && op <= kBreakc) ||
            (!pixel && (op == kTexkill || op == kDsx || op == kDsy)))
            return {};
    }
    std::string source =
        "#version 460\n#extension GL_ARB_bindless_texture : require\n#define D9_JIT 1\n";
    if (pixel)
        source += "#define D9_PIXEL 1\n";
    if (pixel && program.writes_depth)
        source += "#define D9_DEPTH 1\n";
    source += jit_sources::common;
    source += R"(
void executeD9(uint count, bool pixel) {
    for(int i=0;i<32;++i) r[i]=vec4(0.0);
    for(int i=0;i<16;++i) outputs[i]=vec4(0.0);
    if(pixel) outputs[0].a=1.0; else outputs[11].x=1.0;
    address=vec4(0.0); loopAddress=0;
)";
    for (std::size_t n = 0; n < program.words.size(); n += 6) {
        const auto *w = program.words.data() + n;
        const auto op = w[0][0];
        if (op == kNop)
            continue;
        source += "{vec4 a=sourceValue(" + literal(w[2]) + ");";
        if (op == kTexkill) {
            source += "if(any(lessThan(a.xyz,vec3(0.0)))) discard; }\n";
            continue;
        }
        source += "vec4 b=sourceValue(" + literal(w[3]) + "), c=sourceValue(" + literal(w[4]) +
                  "), value;";
        if (op >= kM4x4 && op <= kM3x2) {
            const unsigned rows = op == kM4x4 || op == kM3x4 ? 4 : op == kM3x2 ? 2 : 3;
            const bool four = op == kM4x4 || op == kM4x3;
            source += "value=vec4(0.0);";
            for (unsigned row = 0; row < rows; ++row) {
                Word operand = w[3];
                operand[1] += row;
                source += "value[" + std::to_string(row) + "]=dot(" +
                          (four ? "a,sourceValue(" : "a.xyz,sourceValue(") + literal(operand) +
                          (four ? "));" : ").xyz);");
            }
        } else if (op == kTex || op == kTexldl) {
            const auto slot = w[1][3] >> 16;
            source += "value=sampleD9(" + std::to_string(slot) + "u,a," +
                      (op == kTexldl ? "true" : "false") + ',' + (w[0][1] == 2 ? "true" : "false") +
                      ',' + (w[0][1] == 1 ? "true" : "false") + ");";
        } else if (op == kDsx || op == kDsy) {
            source += op == kDsx ? "value=dFdx(a);" : "value=dFdy(a);";
        } else {
            source += "value=arithmetic(" + std::to_string(op) + "u,a,b,c);";
        }
        source += "uvec4 d=" + literal(w[1]) + R"(;
        int shift=int(d.w<<24u)>>24;
        value*=exp2(float(shift));
        if((d.w&256u)!=0u) value=clamp(value,0.0,1.0);
        if(d.x==3u && !pixel) value=sign(value)*floor(abs(value)+0.5);
        for(uint k=0u;k<4u;++k) if((d.z&(1u<<k))!=0u) {
            if(d.x==0u && d.y<32u) r[d.y][k]=value[k];
            else if(d.x==3u && pixel && d.y<8u) t[d.y][k]=value[k];
            else if(d.x==3u) address[k]=value[k];
            else if(d.x==4u && d.y<16u) outputs[d.y][k]=value[k];
        }}
)";
    }
    source += "}\n";
    source += pixel ? jit_sources::fsh : jit_sources::vsh;
    return source;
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
    std::map<const ShaderProgram *, Entry> entries;
    std::deque<Entry *> jobs;
    pthread_t thread{};
    std::size_t accepted = 0;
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
                                     std::vector<std::uint8_t> &dksh, std::string &error) {
    auto &i = *impl_;
    std::lock_guard<std::mutex> lock(i.mutex);
    auto found = i.entries.find(&program);
    if (found == i.entries.end()) {
        if (i.accepted >= 128)
            return Status::unsupported;
        auto source = specialize(program, pixel);
        if (source.empty()) {
            i.entries[&program].status = Status::unsupported;
            return Status::unsupported;
        }
        if (!i.start()) {
            error = "cannot start UAM compiler thread";
            return Status::failed;
        }
        auto &entry = i.entries[&program];
        ++i.accepted;
        entry.pixel = pixel;
        entry.source = std::move(source);
        i.jobs.push_back(&entry);
        i.wake.notify_one();
        return Status::pending;
    }
    auto &entry = found->second;
    if (entry.status == Status::ready)
        dksh = std::move(entry.dksh);
    if (entry.status == Status::failed)
        error = entry.error;
    return entry.status;
}

} // namespace d3d9_deko
