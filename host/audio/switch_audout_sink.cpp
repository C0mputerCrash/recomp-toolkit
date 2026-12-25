// Nintendo Switch PCM output through libnx audout. The mixer remains shared
// with the SDL sinks. Only the worker accesses the service after startup.
#include "sink.h"

#include <switch.h>
#include <malloc.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
constexpr unsigned frames = 2048;
constexpr unsigned bytes = frames * 2 * sizeof(int16_t);
constexpr unsigned slots = 3;

int16_t pcm16(float sample) {
    if (!std::isfinite(sample)) return 0;
    if (sample <= -1.0f) return -32768;
    if (sample >= 1.0f) return 32767;
    return static_cast<int16_t>(sample * 32768.0f);
}

class SwitchAudoutSink final : public AudioSink {
  public:
    ~SwitchAudoutSink() override { stop(); }

    bool start(double rate, std::function<void(float *, float *, uint32_t)> render) override {
        if (initialized_) return active_.load();
        if (rate != 48000.0 || !render) return false;
        Result rc = audoutInitialize();
        if (R_FAILED(rc)) {
            std::fprintf(stderr, "[host] audout initialize failed: %08x\n", unsigned(rc));
            return false;
        }
        initialized_ = true;
        if (audoutGetSampleRate() != 48000 || audoutGetChannelCount() != 2 ||
            audoutGetPcmFormat() != PcmFormat_Int16) {
            std::fprintf(stderr, "[host] audout unsupported output format\n");
            stop();
            return false;
        }
        render_ = std::move(render);
        for (auto &buffer : buffers_) {
            buffer.buffer = memalign(0x1000, bytes);
            if (!buffer.buffer) { stop(); return false; }
            buffer.buffer_size = bytes;
            buffer.data_size = bytes;
        }
        rc = audoutStartAudioOut();
        if (R_FAILED(rc)) {
            std::fprintf(stderr, "[host] audout start failed: %08x\n", unsigned(rc));
            stop();
            return false;
        }
        started_ = true;
        for (auto &buffer : buffers_) {
            if (!submit(buffer)) { stop(); return false; }
        }
        // The guest runs on the default core. Mix on another one, ahead of the graphics
        // thread there: threads of equal priority do not make room for each other.
        rc = threadCreate(&thread_, &SwitchAudoutSink::worker, this, nullptr, 0x20000, 0x2b, 1);
        if (R_FAILED(rc))
            rc = threadCreate(&thread_, &SwitchAudoutSink::worker, this, nullptr, 0x20000, 0x2c, -2);
        if (R_FAILED(rc)) { stop(); return false; }
        created_ = true;
        active_.store(true);
        rc = threadStart(&thread_);
        if (R_FAILED(rc)) { active_.store(false); stop(); return false; }
        running_thread_ = true;
        std::fprintf(stderr, "[host] audio device running (libnx audout): 48000 Hz stereo\n");
        return true;
    }

    void pause(bool paused) override { paused_.store(paused); }
    bool running() const override { return active_.load(); }

    void stop() override {
        active_.store(false);
        if (running_thread_) {
            threadWaitForExit(&thread_);
            running_thread_ = false;
        }
        if (created_) {
            threadClose(&thread_);
            created_ = false;
        }
        if (started_) {
            audoutStopAudioOut();
            started_ = false;
        }
        if (initialized_) {
            audoutExit();
            initialized_ = false;
        }
        for (auto &buffer : buffers_) {
            std::free(buffer.buffer);
            buffer = {};
        }
        render_ = {};
    }

  private:
    bool submit(AudioOutBuffer &buffer) {
        auto *dst = static_cast<int16_t *>(buffer.buffer);
        if (paused_.load()) {
            std::fill_n(dst, frames * 2, int16_t(0));
        } else {
            left_.fill(0);
            right_.fill(0);
            render_(left_.data(), right_.data(), frames);
            for (unsigned i = 0; i < frames; ++i) {
                dst[2 * i] = pcm16(left_[i]);
                dst[2 * i + 1] = pcm16(right_[i]);
            }
        }
        armDCacheFlush(buffer.buffer, bytes);
        const Result rc = audoutAppendAudioOutBuffer(&buffer);
        if (R_FAILED(rc))
            std::fprintf(stderr, "[host] audout append failed: %08x\n", unsigned(rc));
        return R_SUCCEEDED(rc);
    }

    static void worker(void *arg) {
        auto &self = *static_cast<SwitchAudoutSink *>(arg);
        while (self.active_.load()) {
            AudioOutBuffer *released = nullptr;
            u32 count = 0;
            const Result rc = audoutWaitPlayFinish(&released, &count, 50000000ull);
            if (R_FAILED(rc)) {
                if (R_MODULE(rc) == 1 && R_DESCRIPTION(rc) == 117) continue;
                std::fprintf(stderr, "[host] audout wait failed: %08x\n", unsigned(rc));
                break;
            }
            if (!count || !released) continue;
            bool owned = false;
            for (auto &buffer : self.buffers_)
                owned |= released == &buffer;
            if (!owned || !self.submit(*released)) break;
        }
        self.active_.store(false);
    }

    std::array<AudioOutBuffer, slots> buffers_{};
    std::array<float, frames> left_{}, right_{};
    std::function<void(float *, float *, uint32_t)> render_;
    Thread thread_{};
    std::atomic<bool> active_{false}, paused_{false};
    bool initialized_ = false, started_ = false, created_ = false, running_thread_ = false;
};
} // namespace

std::unique_ptr<AudioSink> make_switch_audout_sink() {
    return std::make_unique<SwitchAudoutSink>();
}
