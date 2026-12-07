#include <cassert>
#include <iostream>
#include <vector>

#include "tg3ds/calls/mic_resampler.hpp"
using namespace tg3ds::calls;
int main() {
    std::uint32_t random = 0x71423412;
    for (unsigned bytes : {1024u, 2048u, 65532u, 65536u}) {
        std::vector<std::uint8_t> ring(bytes);
        for (auto& b : ring) {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            b = static_cast<std::uint8_t>(random);
        }
        float fraction = 0, reference_fraction = 0;
        unsigned read = bytes - 4;
        for (unsigned frame = 0; frame < 2000; ++frame) {
            AudioFrame actual{}, expected{};
            float position = reference_fraction;
            for (auto& sample : expected) {
                const auto index = static_cast<unsigned>(position);
                const auto first = (read / 2 + index) % (bytes / 2);
                const auto second = (first + 1) % (bytes / 2);
                std::int16_t a = 0, b = 0;
                std::memcpy(&a, ring.data() + first * 2, 2);
                std::memcpy(&b, ring.data() + second * 2, 2);
                sample = static_cast<std::int16_t>(float(a) + (float(b) - float(a)) *
                                                                  (position - float(index)));
                position += kMicResampleStep;
            }
            const auto expected_consumed = static_cast<unsigned>(position);
            reference_fraction = position - expected_consumed;
            const auto consumed = resample_mic_frame(ring.data(), bytes, read, fraction, actual);
            assert(actual == expected && consumed == expected_consumed);
            assert(fraction == reference_fraction);
            read = (read + consumed * 2) % bytes;
        }
    }
    std::cout << "CALL RESAMPLE PASS: 8000 frames bit-identical to previous interpolation, ring "
                 "boundaries, fraction continuity and signed samples\n";
}
