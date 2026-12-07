#pragma once
#include <string>

#include "tg3ds/calls/relay.hpp"

namespace tg3ds::calls {
enum class PhonePhase { Empty, Waiting, Requested, Accepted, Ready, Discarded };
enum class DiscardReason { Hangup, Missed, Busy, Disconnect };
struct PhoneCall {
    PhonePhase phase = PhonePhase::Empty;
    std::int64_t id = 0, access_hash = 0, admin_id = 0, participant_id = 0, fingerprint = 0;
    std::int32_t date = 0, receive_date = 0, start_date = 0, min_layer = 0, max_layer = 0;
    bool video = false, reflector = false;
    Bytes public_value;
    std::vector<std::string> versions;
    std::vector<RelayEndpoint> relays;
    DiscardReason reason = DiscardReason::Hangup;
    bool supports_audio() const;
};
struct PhoneSignal {
    std::int64_t id = 0;
    Bytes data;
};
struct PhoneUpdates {
    std::vector<PhoneCall> calls;
    std::vector<PhoneSignal> signals;
};
struct DhConfig {
    std::int32_t generator = 0, version = 0;
    Bytes prime, random;
};
Bytes request_dh_config();
bool parse_dh_config(const Bytes& body, DhConfig& result);
Bytes request_call(std::int64_t user, std::int64_t access_hash, std::int32_t random_id,
                   const mtproto::Sha256Digest& commitment);
Bytes accept_call(std::int64_t id, std::int64_t hash, const Bytes& public_value);
Bytes confirm_call(std::int64_t id, std::int64_t hash, const Bytes& public_value,
                   std::int64_t fingerprint);
Bytes received_call(std::int64_t id, std::int64_t hash);
Bytes discard_call(std::int64_t id, std::int64_t hash, int duration, DiscardReason reason,
                   std::int64_t connection_id);
Bytes send_signaling(std::int64_t id, std::int64_t hash, const Bytes& packet);
// Accepts phone.phoneCall, updateShort, Updates and difference containers.
// Call state is returned only after the complete TL object validated.
bool parse_phone_updates(const Bytes& body, PhoneUpdates& updates);
}  // namespace tg3ds::calls
