#pragma once
#include <vector>

#include "tg3ds/calls/audio.hpp"
struct SpeexEchoState_;
namespace tg3ds::calls {
inline constexpr unsigned kEchoFilterLength = 4096;
class EchoCanceller {
   public:
    EchoCanceller() = default;
    ~EchoCanceller();
    EchoCanceller(const EchoCanceller&) = delete;
    EchoCanceller& operator=(const EchoCanceller&) = delete;
    // filter_length: echo tail in 16 kHz samples; production uses the default.
    bool open(unsigned filter_length = kEchoFilterLength);
    // Times describe enqueue time and the first captured sample, on one clock.
    void playback(const AudioFrame& samples, std::int64_t enqueue_us);
    void capture(AudioFrame& samples, std::int64_t capture_us);
    void reset();
    // Where the adapted echo path lies: peak tap and cumulative energy share
    // (per mille) within the first 512/1024/2048/4096 taps. Costs M IFFTs;
    // call rarely (diagnostics), not per frame.
    struct ImpulseProfile {
        bool valid = false;
        unsigned peak_ms = 0;
        std::array<unsigned, 4> energy_permille{};
    };
    ImpulseProfile impulse_profile();

   private:
    struct Reference {
        AudioFrame pcm{};
        std::int64_t first = 0;
    };
    std::array<Reference, 16> reference_{};
    unsigned head_ = 0, count_ = 0;
    std::int64_t end_ = 0;
    SpeexEchoState_* state_ = nullptr;
    std::vector<std::int32_t> impulse_;
};
}  // namespace tg3ds::calls
