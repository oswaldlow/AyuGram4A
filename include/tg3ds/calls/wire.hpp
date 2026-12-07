#pragma once
#include <deque>
#include <string>

#include "tg3ds/calls/crypto.hpp"

namespace tg3ds::calls {
struct IceParameters {
    std::string ufrag, password;
    std::vector<std::string> candidates;
};
struct WireMessage {
    std::uint8_t type = 0;
    Bytes body;
    bool reliable = false;
};
WireMessage ice_message(const IceParameters& ice);
bool read_ice_message(const WireMessage& message, IceParameters& ice);
WireMessage audio_message(Bytes rtp);
WireMessage media_state_message(bool muted);
WireMessage audio_only_formats_message();

// Single worker ownership. Packet and queue ceilings prevent an authenticated
// but malfunctioning peer from growing memory without bound.
class WireConnection {
   public:
    WireConnection(const Key& key, bool caller, bool signaling);
    bool send(WireMessage message, std::uint64_t now_ms, Bytes& packet);
    bool service(std::uint64_t now_ms, Bytes& packet);
    bool receive(const Bytes& packet, std::vector<WireMessage>& messages);
    bool failed() const { return failed_; }
    std::size_t pending_count() const { return pending_.size(); }

   private:
    struct Pending {
        std::uint32_t seq;
        Bytes bytes;
        std::uint64_t sent = 0;
    };
    bool prepare(Bytes body, std::uint64_t now_ms, Bytes& packet);
    std::uint32_t next_seq();
    PacketCipher cipher_;
    ReplayWindow received_, reliable_received_;
    std::uint32_t counter_ = 0;
    std::size_t limit_;
    std::uint64_t retry_ms_;
    std::deque<Pending> pending_;
    std::vector<std::uint32_t> acks_;
    bool failed_ = false;
};
}  // namespace tg3ds::calls
