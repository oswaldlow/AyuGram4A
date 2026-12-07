#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

#include "tg3ds/calls/echo.hpp"
#include "tg3ds/platform/network.hpp"
namespace tg3ds::test {
struct EchoQuality {
    double attenuation_db = 0, double_talk_energy = 0;
    // Mean EchoCanceller::capture cost per 20 ms frame on this machine.
    std::uint64_t capture_us = 0;
    bool passed() const {
        return attenuation_db > 12 && double_talk_energy > 0.5 && double_talk_energy < 1.6;
    }
};
// 1500 frames: broadband far end delayed by 80 ms, then 300 frames of
// double talk. filter_length lets ARM budget checks compare shorter tails
// against the production default on one signal.
inline EchoQuality echo_quality(unsigned filter_length = calls::kEchoFilterLength) {
    using namespace calls;
    EchoCanceller echo;
    if (!echo.open(filter_length)) return {};
    std::deque<AudioFrame> delay(4);
    std::uint32_t random = 0x31415926;
    double input_energy = 0, output_energy = 0, near_energy = 0, near_output = 0;
    double smooth = 0;
    std::uint64_t capture_total = 0;
    for (unsigned frame = 0; frame < 1500; ++frame) {
        AudioFrame far{}, mic{};
        for (unsigned i = 0; i < far.size(); ++i) {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            smooth = smooth * 0.72 + (static_cast<int>(random & 65535) - 32768) * 0.12;
            // Broadband, speech-band far end with amplitude modulation.
            far[i] = static_cast<std::int16_t>(smooth * (0.55 + 0.4 * std::sin(frame * 0.031)));
        }
        const bool double_talk = frame >= 1200;
        for (unsigned i = 0; i < mic.size(); ++i) {
            const double near = double_talk ? 4000 * std::sin((frame * 320 + i) * 0.123) : 0;
            mic[i] = static_cast<std::int16_t>(delay.front()[i] * 0.6 + near);
            if (frame >= 900 && frame < 1200) input_energy += double(mic[i]) * mic[i];
            if (double_talk) near_energy += near * near;
        }
        // Playback is scheduled ahead of its physical acoustic echo, like NDSP.
        echo.playback(far, frame * 20000);
        const auto started = platform::monotonic_time_microseconds();
        echo.capture(mic, frame * 20000);
        capture_total +=
            static_cast<std::uint64_t>(platform::monotonic_time_microseconds() - started);
        if (frame >= 900 && frame < 1200)
            for (auto v : mic) output_energy += double(v) * v;
        if (double_talk)
            for (auto v : mic) near_output += double(v) * v;
        delay.pop_front();
        delay.push_back(far);
    }
    return {10 * std::log10(input_energy / std::max(1.0, output_energy)), near_output / near_energy,
            capture_total / 1500};
}
}  // namespace tg3ds::test
