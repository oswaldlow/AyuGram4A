#include <arpa/inet.h>
// AF_INET lives in <sys/socket.h> on newlib; <arpa/inet.h> alone declares
// inet_pton but not the address family it takes.
#include <sys/socket.h>

#include <algorithm>

#include "tg3ds/calls/peer.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/platform/slow_trace.hpp"

namespace tg3ds::calls {
namespace {
constexpr std::uint64_t kConsentTimeoutMs = 15000;
}
CallPeer::CallPeer(const Key& key, bool caller, std::vector<RelayEndpoint> relays,
                   IceParameters local, std::uint32_t tag, std::uint64_t tie)
    : signal_(key, caller, true),
      transport_(key, caller, false),
      audio_(caller),
      local_(std::move(local)),
      tag_(tag),
      tie_(tie),
      caller_(caller) {
    for (auto& relay : relays)
        if (!relay.tcp && relay.port && !relay.ip.empty() && relay.server_id)
            routes_.push_back({std::move(relay), 0, 0, 0, 0, {}, false, false});
}
void CallPeer::fail(const char* reason) {
    if (error_.empty()) error_ = reason;
    connected_ = false;
}
bool CallPeer::start(std::uint64_t now) {
    if (started_flag_ || !tag_ || !tie_ || routes_.empty() || routes_.size() > 16 ||
        !audio_.ready() || ice_message(local_).type != 1) {
        fail("Call media initialization failed");
        return false;
    }
    started_flag_ = true;
    started_ = now;
    local_.candidates.clear();
    for (const auto& route : routes_)
        local_.candidates.push_back(
            relay_candidate({route.endpoint.server_id, tag_, route.endpoint.port}));
    send_signal(ice_message(local_), now);
    send_signal(audio_only_formats_message(), now);
    send_signal(media_state_message(false), now);
    tick(now);
    return error_.empty();
}
void CallPeer::send_signal(WireMessage message, std::uint64_t now) {
    Bytes packet;
    if (!signal_.send(std::move(message), now, packet)) {
        fail("Call signaling queue failed");
        return;
    }
    if (signaling_.size() >= 32) {
        fail("Call signaling queue overflow");
        return;
    }
    signaling_.push_back(std::move(packet));
}
void CallPeer::route(std::size_t index, Bytes payload, std::uint32_t target_tag) {
    if (index >= routes_.size() || payload.empty()) return;
    if (!target_tag) target_tag = routes_[index].remote_tag;
    if (!target_tag) return;
    if (outgoing_.size() >= 64) {
        fail("Call network queue overflow");
        return;
    }
    auto& r = routes_[index];
    outgoing_.push_back({index, relay_wrap(r.endpoint, tag_, target_tag, payload)});
}
void CallPeer::send_transport(WireMessage message, std::uint64_t now) {
    if (selected_ < 0) return;
    Bytes packet;
    if (transport_.send(std::move(message), now, packet))
        route(static_cast<std::size_t>(selected_), std::move(packet));
    else
        fail("Call transport queue failed");
}
void CallPeer::tick(std::uint64_t now) {
    if (!started_flag_ || !error_.empty()) return;
    if (!connected_ && now - started_ > 30000) {
        fail("Call connection timed out");
        return;
    }
    if (connected_ && (selected_ < 0 || now > routes_[selected_].consent_deadline)) {
        fail("Call connection lost");
        return;
    }
    for (std::size_t i = 0; i < routes_.size(); ++i) {
        auto& r = routes_[i];
        if (!r.last_hello || now - r.last_hello >= (connected_ ? 10000 : 500)) {
            if (outgoing_.size() >= 64) {
                fail("Call network queue overflow");
                return;
            }
            outgoing_.push_back({i, relay_hello(r.endpoint, tag_)});
            r.last_hello = std::max<std::uint64_t>(1, now);
        }
        if (r.remote_tag && (!r.last_check || now - r.last_check >= (r.writable ? 5000 : 500))) {
            StunTransaction tx{};
            if (!platform::secure_random(tx.data(), tx.size())) {
                fail("Call random source unavailable");
                return;
            }
            if (r.checks.size() >= 4) r.checks.pop_front();
            r.checks.push_back(tx);
            route(i, stun_request(tx, local_, remote_, caller_, tie_, caller_));
            r.last_check = std::max<std::uint64_t>(1, now);
        }
    }
    Bytes p;
    if (signal_.service(now, p)) {
        if (signaling_.size() >= 32) {
            fail("Call signaling queue overflow");
            return;
        }
        signaling_.push_back(std::move(p));
    }
    if (selected_ >= 0 && transport_.service(now, p))
        route(static_cast<std::size_t>(selected_), std::move(p));
    if (selected_ >= 0 && audio_.feedback(now, p)) send_transport(audio_message(std::move(p)), now);
    if (signal_.failed() || transport_.failed()) fail("Call packet limit reached");
}
bool CallPeer::dispatch(const std::vector<WireMessage>& messages, std::uint64_t now) {
    for (const auto& message : messages) {
        if (message.type == 1) {
            IceParameters ice;
            if (!read_ice_message(message, ice)) return false;
            if (!remote_.ufrag.empty() &&
                (remote_.ufrag != ice.ufrag || remote_.password != ice.password)) {
                fail("Peer restarted call negotiation");
                return false;
            }
            remote_.ufrag = ice.ufrag;
            remote_.password = ice.password;
            unsigned matched = 0;
            for (const auto& sdp : ice.candidates) {
                RelayCandidate candidate;
                if (!parse_relay_candidate(sdp, candidate)) continue;
                for (auto& r : routes_)
                    if (r.endpoint.server_id == candidate.server_id &&
                        r.endpoint.port == candidate.port &&
                        (!r.remote_tag || (!r.signaled_tag && !connected_))) {
                        // A connectivity probe can arrive before the offered
                        // candidate. Do not pin that provisional interface and
                        // silently ignore the subsequent signaling candidate.
                        if (r.remote_tag != candidate.tag) {
                            r.checks.clear();
                            r.writable = false;
                            r.last_check = 0;
                            if (selected_ == static_cast<int>(&r - routes_.data())) selected_ = -1;
                        }
                        r.remote_tag = candidate.tag;
                        r.signaled_tag = true;
                        ++matched;
                    }
            }
            platform::record_diagnostic_event("call/remote-candidates", ice.candidates.size());
            platform::record_diagnostic_event("call/matched-relays", matched);
        } else if (message.type == 4)
            remote_muted_ = (message.body[0] & 1) == 0;
        else if (message.type == 5)
            (void)audio_.receive(message.body, now);
    }
    return true;
}
bool CallPeer::receive_signaling(const Bytes& packet, std::uint64_t now) {
    if (!error_.empty()) return false;
    std::vector<WireMessage> messages;
    if (!signal_.receive(packet, messages)) return false;
    // Audio may only arrive on the authenticated UDP media transport.
    for (const auto& m : messages)
        if (m.type == 5 || m.type == 6) return false;
    return dispatch(messages, now);
}
bool CallPeer::bind(std::size_t index, std::uint32_t sender, const Bytes& payload,
                    std::uint64_t now) {
    auto& r = routes_[index];
    if (remote_.ufrag.empty()) return false;
    StunBinding b;
    const bool response = payload.size() >= 2 && payload[0] == 1;
    if (!stun_authenticate(payload, response ? remote_.password : local_.password, b)) return false;
    if (b.response) {
        if (sender != r.remote_tag) return false;
        const auto it = std::find(r.checks.begin(), r.checks.end(), b.transaction);
        if (it == r.checks.end()) return false;
        r.checks.erase(it);
        if (!r.writable) platform::record_diagnostic_event("call/ice-writable", index);
        r.writable = true;
        r.consent_deadline = now + kConsentTimeoutMs;
    } else {
        if (b.username != local_.ufrag + ":" + remote_.ufrag || b.controlling == caller_)
            return false;
        // Multiple peer interfaces may offer different tags on one reflector.
        // An authenticated nomination is the authority for the selected one.
        if (!r.remote_tag || (!caller_ && b.nominate)) r.remote_tag = sender;
        if (b.nominate && !caller_) {
            if (!r.nominated) platform::record_diagnostic_event("call/ice-nominated", index);
            r.nominated = true;
        }
        // ReflectorPort presents the sender's synthetic hostname resolved to
        // the reflector IP. A loopback XOR-MAPPED-ADDRESS creates a bogus
        // peer-reflexive local candidate in the other client's ICE stack.
        in_addr address{};
        if (inet_pton(AF_INET, r.endpoint.ip.c_str(), &address) != 1) return false;
        route(index,
              stun_response(b.transaction, local_.password, ntohl(address.s_addr), r.endpoint.port),
              sender);
    }
    if (r.writable && (caller_ || r.nominated) && selected_ < 0) {
        selected_ = static_cast<int>(index);
        send_transport(media_state_message(muted_), now);
    }
    return true;
}
bool CallPeer::receive_datagram(std::size_t index, const Bytes& packet, std::uint64_t now) {
    ++stats_.datagrams;
    if (!error_.empty() || index >= routes_.size()) return false;
    std::uint32_t sender = 0;
    Bytes payload;
    if (!relay_unwrap(routes_[index].endpoint, tag_, packet, sender, payload)) return false;
    ++stats_.unwrapped;
    if (is_stun(payload)) {
        ++stats_.stun;
        const bool accepted = bind(index, sender, payload, now);
        if (!accepted) ++stats_.stun_rejected;
        return accepted;
    }
    const bool alternate =
        selected_ != static_cast<int>(index) || sender != routes_[index].remote_tag;
    if (alternate) ++stats_.alternate_path;
    // One Telegram peer can gather several reflector tags (interfaces/paths).
    // The encrypted call key and replay window authenticate media, not the
    // first tag seen during ICE. Validate before learning/changing any route.
    std::vector<WireMessage> messages;
    if (!transport_.receive(payload, messages)) {
        ++stats_.wire_rejected;
        return false;
    }
    bool audio = false;
    for (const auto& m : messages) {
        if (m.type == 1) return false;
        if (m.type == 4) ++stats_.states;
        if (m.type == 5 && m.body.size() >= 2) {
            if (m.body[1] >= 192 && m.body[1] <= 223)
                ++stats_.rtcp;
            else {
                ++stats_.rtp;
                audio = true;
            }
        }
    }
    if (!dispatch(messages, now)) return false;
    ++stats_.transport;
    // Follow fresh authenticated audio when WebRTC changes its selected path.
    // Empty ACKs from another interface must not flap an established route.
    if (selected_ < 0 && !audio && sender != routes_[index].remote_tag) return true;
    if (alternate && (audio || selected_ < 0)) {
        auto& r = routes_[index];
        r.remote_tag = sender;
        r.last_check = 0;
        r.checks.clear();
        r.writable = false;
        // Authenticated media can discover a new reflector before its STUN
        // reply. Give this path a bounded window for fresh consent instead of
        // inheriting an absent/stale deadline. Only a matching STUN response
        // renews it afterwards; repeated audio on this path does not.
        r.consent_deadline = now + kConsentTimeoutMs;
        selected_ = static_cast<int>(index);
        ++stats_.path_changes;
        platform::record_diagnostic_event("call/authenticated-path-change", index);
    }
    if (!connected_) platform::record_diagnostic_event("call/encrypted-media", index);
    connected_ = true;
    last_valid_media_ = now;
    return true;
}
void CallPeer::capture(const AudioFrame& frame, bool muted, std::uint64_t now) {
    if (!error_.empty() || selected_ < 0) return;
    if (muted_ != muted) {
        muted_ = muted;
        send_signal(media_state_message(muted), now);
        send_transport(media_state_message(muted), now);
    }
    Bytes rtp;
    if (audio_.encode(frame, muted, rtp))
        send_audio_packet(std::move(rtp), now);
    else
        fail("Call audio encoder failed");
}
void CallPeer::send_audio_packet(Bytes rtp, std::uint64_t now) {
    if (error_.empty() && selected_ >= 0) send_transport(audio_message(std::move(rtp)), now);
}
void CallPeer::play(std::uint64_t now, AudioFrame& frame) {
    if (connected_ && error_.empty())
        audio_.play(now, frame);
    else
        frame.fill(0);
}
bool CallPeer::pop_datagram(Datagram& p) {
    if (outgoing_.empty()) return false;
    p = std::move(outgoing_.front());
    outgoing_.pop_front();
    return true;
}
bool CallPeer::pop_signaling(Bytes& p) {
    if (signaling_.empty()) return false;
    p = std::move(signaling_.front());
    signaling_.pop_front();
    return true;
}
std::int64_t CallPeer::selected_relay_id() const {
    return selected_ >= 0 ? routes_[selected_].endpoint.id : 0;
}
}  // namespace tg3ds::calls
