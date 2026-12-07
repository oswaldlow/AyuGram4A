#pragma once
#include <array>
#include <memory>

#include "tg3ds/calls/crypto.hpp"

namespace tg3ds::calls {
inline constexpr int kCallSampleRate = 16000, kCallFrameSamples = 320;
using AudioFrame = std::array<std::int16_t, kCallFrameSamples>;
struct AudioStats {
    std::uint32_t sent = 0, received = 0, concealed = 0, late = 0, invalid = 0;
    std::uint32_t queued_ms = 0, max_queued_ms = 0, trimmed_packets = 0, trim_events = 0;
    // Accepted packet durations: the remote's frame length choice sets the
    // playout floor and shows whether its network adaptation ever shortens.
    std::uint32_t duration_20 = 0, duration_40 = 0, duration_60 = 0, duration_120 = 0,
                  duration_other = 0;
    // Receive gaps longer than 400 ms that restarted playout, and their total.
    std::uint32_t outages = 0, outage_ms = 0;
};
// Opus/RTP only. Microphone, network, and playback have separate bounded
// queues; nothing is written to SD. A worker owns every method below.
class CallAudio {
   public:
    explicit CallAudio(bool caller);
    ~CallAudio();
    bool ready() const;
    bool encode(const AudioFrame& pcm, bool muted, Bytes& rtp);
    bool receive(const Bytes& rtp, std::uint64_t now_ms);
    void play(std::uint64_t now_ms, AudioFrame& pcm);
    bool feedback(std::uint64_t now_ms, Bytes& rtcp);
    AudioStats stats() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace tg3ds::calls
