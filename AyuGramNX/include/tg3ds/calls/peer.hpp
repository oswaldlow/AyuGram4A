#pragma once
#include <deque>

#include "tg3ds/calls/audio.hpp"
#include "tg3ds/calls/relay.hpp"

namespace tg3ds::calls {
struct PeerStats {
    std::uint32_t datagrams = 0, unwrapped = 0, stun = 0, stun_rejected = 0, alternate_path = 0,
                  wire_rejected = 0;
    std::uint32_t transport = 0, rtp = 0, rtcp = 0, states = 0, path_changes = 0;
};
struct Datagram {
    std::size_t relay = 0;
    Bytes packet;
};
// Portable worker-owned media peer. No sockets or UI in the protocol: tests
// route these exact datagrams through a local reflector, including loss.
class CallPeer {
   public:
    CallPeer(const Key& key, bool caller, std::vector<RelayEndpoint> relays, IceParameters local,
             std::uint32_t tag, std::uint64_t tie_breaker);
    bool start(std::uint64_t now);
    void tick(std::uint64_t now);
    bool receive_signaling(const Bytes& packet, std::uint64_t now);
    bool receive_datagram(std::size_t relay, const Bytes& packet, std::uint64_t now);
    void capture(const AudioFrame& frame, bool muted, std::uint64_t now);
    // Accept a frame already encoded by an audio source; transport stays worker-owned.
    void send_audio_packet(Bytes rtp, std::uint64_t now);
    void play(std::uint64_t now, AudioFrame& frame);
    bool pop_datagram(Datagram& packet);
    bool pop_signaling(Bytes& packet);
    bool connected() const { return connected_; }
    bool remote_muted() const { return remote_muted_; }
    const std::string& error() const { return error_; }
    AudioStats audio_stats() const { return audio_.stats(); }
    PeerStats network_stats() const { return stats_; }
    std::int64_t selected_relay_id() const;

   private:
    struct Route {
        RelayEndpoint endpoint;
        std::uint32_t remote_tag = 0;
        std::uint64_t last_hello = 0, last_check = 0, consent_deadline = 0;
        std::deque<StunTransaction> checks;
        bool writable = false, nominated = false, signaled_tag = false;
    };
    void send_transport(WireMessage message, std::uint64_t now);
    void route(std::size_t index, Bytes payload, std::uint32_t target_tag = 0);
    void send_signal(WireMessage message, std::uint64_t now);
    bool dispatch(const std::vector<WireMessage>& messages, std::uint64_t now);
    bool bind(std::size_t index, std::uint32_t sender, const Bytes& payload, std::uint64_t now);
    void fail(const char* reason);
    PeerStats stats_;
    WireConnection signal_, transport_;
    CallAudio audio_;
    std::vector<Route> routes_;
    IceParameters local_, remote_;
    std::uint32_t tag_ = 0;
    std::uint64_t tie_ = 0, started_ = 0, last_valid_media_ = 0;
    int selected_ = -1;
    bool caller_ = false, started_flag_ = false, connected_ = false, remote_muted_ = false,
         muted_ = false;
    std::deque<Datagram> outgoing_;
    std::deque<Bytes> signaling_;
    std::string error_;
};
}  // namespace tg3ds::calls
