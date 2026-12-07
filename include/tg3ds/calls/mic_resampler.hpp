#pragma once
#include <cstring>

#include "tg3ds/calls/audio.hpp"

namespace tg3ds::calls {
inline constexpr float kMicResampleStep = 16364.479f / kCallSampleRate;
// MIC has at least 512 samples; a frame consumes fewer than 330. Therefore
// each source index crosses the ring boundary at most once. Keep the exact
// existing interpolation while avoiding two integer divisions per sample.
inline std::uint32_t resample_mic_frame(const std::uint8_t* ring, std::uint32_t bytes,
                                        std::uint32_t read, float& fraction, AudioFrame& frame) {
    const auto count = bytes / 2, base = read / 2;
    float position = fraction;
    for (auto& sample : frame) {
        const auto index = static_cast<std::uint32_t>(position);
        auto first = base + index;
        if (first >= count) first -= count;
        const auto second = first + 1 == count ? 0 : first + 1;
        std::int16_t a = 0, b = 0;
        std::memcpy(&a, ring + first * 2, 2);
        std::memcpy(&b, ring + second * 2, 2);
        sample =
            static_cast<std::int16_t>(float(a) + (float(b) - float(a)) * (position - float(index)));
        position += kMicResampleStep;
    }
    const auto consumed = static_cast<std::uint32_t>(position);
    fraction = position - consumed;
    return consumed;
}
}  // namespace tg3ds::calls
