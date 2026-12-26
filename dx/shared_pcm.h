#pragma once
#include "host_api.h"
#include <memory>
#include <vector>

// Immutable decoded samples can outlive their Miles handle while the mixer plays them.
using SharedPcm16 = std::shared_ptr<const std::vector<int16_t>>;
void host_audio_play_shared(const HostAudioPlay *play, const SharedPcm16 &samples);
