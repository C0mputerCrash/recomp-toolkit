// sdl2_sink.cpp - SDL2 audio callback sink for platforms using SDL2 (Nintendo Switch).
#include "sink.h"
#include "../../platform/os.h"

#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

class Sdl2Sink final : public AudioSink {
  public:
    ~Sdl2Sink() override {
        stop();
    }

    bool start(double rate, std::function<void(float *, float *, uint32_t)> render) override {
        if (device_ != 0)
            return true;
        if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
            if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
                std::fprintf(stderr, "[host] audio: SDL2 SDL_InitSubSystem failed: %s\n",
                             SDL_GetError());
                return false;
            }
            owns_audio_ = true;
        }
        render_ = std::move(render);
        SDL_AudioSpec want{};
        want.freq = int(rate > 0.0 ? rate : 48000.0);
        want.format = AUDIO_F32SYS;
        want.channels = 2;
        want.samples = 1024;
        want.callback = &Sdl2Sink::pull;
        want.userdata = this;

        SDL_AudioSpec have{};
        device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
        if (device_ == 0) {
            std::fprintf(stderr, "[host] audio: SDL2 SDL_OpenAudioDevice failed: %s\n",
                         SDL_GetError());
            if (owns_audio_) {
                SDL_QuitSubSystem(SDL_INIT_AUDIO);
                owns_audio_ = false;
            }
            return false;
        }
        std::printf("[host] audio device running (SDL2): mixer %.0f Hz stereo, device %d Hz %d ch, "
                    "%u samples\n",
                    rate, have.freq, int(have.channels), unsigned(have.samples));
        std::fflush(stdout);
        SDL_PauseAudioDevice(device_, 0);
        return true;
    }

    void pause(bool paused) override {
        if (device_ != 0)
            SDL_PauseAudioDevice(device_, paused ? 1 : 0);
    }

    void stop() override {
        if (device_ == 0)
            return;
        SDL_CloseAudioDevice(device_);
        device_ = 0;
        if (owns_audio_) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            owns_audio_ = false;
        }
    }

    bool running() const override {
        return device_ != 0;
    }

  private:
    static void SDLCALL pull(void *userdata, Uint8 *stream, int len) {
        auto *self = static_cast<Sdl2Sink *>(userdata);
        if (!self || !self->render_ || len <= 0)
            return;
        const uint32_t frames = uint32_t(len) / (2u * sizeof(float));
        if (frames == 0)
            return;
        if (self->left_.size() < frames) {
            self->left_.resize(frames);
            self->right_.resize(frames);
        }
        std::fill_n(self->left_.data(), frames, 0.0f);
        std::fill_n(self->right_.data(), frames, 0.0f);
        self->render_(self->left_.data(), self->right_.data(), frames);
        auto *out = reinterpret_cast<float *>(stream);
        for (uint32_t i = 0; i < frames; ++i) {
            out[i * 2u] = self->left_[i];
            out[i * 2u + 1u] = self->right_[i];
        }
    }

    SDL_AudioDeviceID device_ = 0;
    bool owns_audio_ = false;
    std::function<void(float *, float *, uint32_t)> render_;
    std::vector<float> left_;
    std::vector<float> right_;
};

} // namespace

#ifdef __SWITCH__
std::unique_ptr<AudioSink> make_switch_audout_sink();
namespace {
class SwitchPreferredSink final : public AudioSink {
  public:
    bool start(double rate, std::function<void(float *, float *, uint32_t)> render) override {
        if (sink_) return sink_->running();
        const char *selection = recomp_env("SWITCH_AUDIO_SINK");
        if (!selection || std::string(selection) != "sdl") {
            auto native = make_switch_audout_sink();
            if (native->start(rate, render)) {
                sink_ = std::move(native);
                return true;
            }
            std::fprintf(stderr, "[host] audout unavailable, falling back to SDL2\n");
        }
        auto sdl = std::make_unique<Sdl2Sink>();
        if (!sdl->start(rate, std::move(render))) return false;
        sink_ = std::move(sdl);
        return true;
    }
    void stop() override { if (sink_) { sink_->stop(); sink_.reset(); } }
    bool running() const override { return sink_ && sink_->running(); }
    void pause(bool paused) override { if (sink_) sink_->pause(paused); }
  private:
    std::unique_ptr<AudioSink> sink_;
};
} // namespace
#endif

std::unique_ptr<AudioSink> make_sdl_sink() {
#ifdef __SWITCH__
    return std::make_unique<SwitchPreferredSink>();
#else
    return std::make_unique<Sdl2Sink>();
#endif
}
