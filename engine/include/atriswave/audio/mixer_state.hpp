#pragma once

#include <atriswave/control_server.hpp>
#include <array>

namespace atriswave::audio {
struct SavedChannel {
    DynamicChannelInfo info;
    int32_t vad_slot{-1};
    std::array<float, 4> gains{1, 1, 1, 1};
};
struct MixerState {
    std::vector<SavedChannel> channels;
    std::array<OutputBusInfo, 4> buses;
    std::string microphone;
    std::string mic_json;
    float balance{};
    bool legacy{};
};

std::string encode_state(const MixerState& state);
std::optional<MixerState> decode_state(const std::string& json);
} // namespace atriswave::audio
