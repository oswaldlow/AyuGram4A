#pragma once
#include <string>

#include "tg3ds/calls/audio.hpp"
#include "tg3ds/calls/echo.hpp"
namespace tg3ds::calls {
struct DeviceAudioStats {
    std::uint32_t captured = 0, played = 0, underruns = 0, capture_resets = 0;
    // Source samples discarded by stale-queue resets (16364 Hz).
    std::uint32_t reset_samples = 0;
    std::uint32_t max_capture_queue_ms = 0, output_peak = 0;
};
// Worker-owned 3DS MIC + NDSP channel2. The application retains channel0 for
// messages and channel1 for notifications. Destruction stops hardware before releasing its DMA
// buffers.
class CallDevice {
   public:
    CallDevice();
    ~CallDevice();
    bool open(std::string& error);
    bool capture_ready() const;
    bool capture(AudioFrame& frame);
    bool playback_ready() const;
    bool play(const AudioFrame& frame);
    DeviceAudioStats stats() const;
    EchoCanceller::ImpulseProfile echo_profile();

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace tg3ds::calls
