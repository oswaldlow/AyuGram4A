#pragma once
#include <array>

#include "tg3ds/calls/crypto.hpp"
namespace tg3ds::calls {
// Fixed-capacity receiver feedback for the V0 WebRTC sender. RTP clock 48kHz,
// transport-wide-cc extension id1. No allocation proportional to peer input.
class CallRtcp {
   public:
    explicit CallRtcp(bool caller) : local_(caller ? 2 : 1), remote_(caller ? 1 : 2) {}
    void received_rtp(const Bytes& packet, std::uint64_t now_ms);
    bool received_control(const Bytes& packet, std::uint64_t now_ms);
    bool feedback(std::uint64_t now_ms, Bytes& packet);

   private:
    std::uint32_t local_, remote_, base_ = 0, highest_ = 0, received_ = 0;
    std::uint32_t previous_expected_ = 0, previous_received_ = 0, last_sr_ = 0;
    std::uint64_t sr_at_ = 0, last_report_ = 0, last_feedback_ = 0, seen_ = 0;
    std::int64_t transit_ = 0, jitter16_ = 0;
    bool have_rtp_ = false, have_twcc_ = false;
    std::uint16_t twcc_base_ = 0;
    std::uint8_t feedback_count_ = 0;
    // Zero is an empty slot; stored times are microseconds + 1.
    std::array<std::uint64_t, 128> arrivals_{};
    unsigned arrival_count_ = 0;
};
}  // namespace tg3ds::calls
