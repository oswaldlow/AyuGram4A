#include <algorithm>
#include <cstring>
#include <set>

#include "tg3ds/calls/api.hpp"
#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"
#include "tg3ds/platform/slow_trace.hpp"

namespace tg3ds::calls {
namespace {
using namespace mtproto;
namespace c = tl_schema::ctor;
namespace f = tl_schema::field;
// RPC results and pushed updates may independently be gzip_packed. The
// transport deliberately passes that wrapper through to API parsers.
bool unpack(const Bytes& input, Bytes& storage, const Bytes*& body) {
    body = &input;
    if (input.size() > 1024 * 1024) return false;
    TlReader r(input);
    std::uint32_t constructor = 0;
    if (!r.get_u32(constructor)) return false;
    if (constructor != 0x3072cfa1) return true;
    Bytes packed;
    std::string error;
    if (!r.get_bytes(packed) || r.remaining() || !unpack_gzip_packed(packed, storage, error)) {
        platform::record_diagnostic_event("call/gzip-invalid");
        return false;
    }
    body = &storage;
    return true;
}
void peer(TlWriter& w, std::int64_t id, std::int64_t hash) {
    w.put_u32(c::inputPhoneCall);
    w.put_i64(id);
    w.put_i64(hash);
}
void protocol(TlWriter& w) {
    w.put_u32(c::phoneCallProtocol);
    w.put_u32(2);
    w.put_i32(65);
    w.put_i32(92);
    w.put_u32(0x1cb5c415);
    w.put_i32(1);
    w.put_string("2.7.7");
}
class Capture final : public TlVisitor {
   public:
    PhoneUpdates result;
    bool begin_object(std::uint32_t ctor, std::size_t depth, std::uint32_t parent,
                      std::uint16_t field) override {
        if (ctor == c::phoneCallEmpty || ctor == c::phoneCallWaiting ||
            ctor == c::phoneCallRequested || ctor == c::phoneCallAccepted || ctor == c::phoneCall ||
            ctor == c::phoneCallDiscarded) {
            if (active_ || result.calls.size() >= 8) return false;
            // Do not treat unrelated PhoneCall values nested in arbitrary
            // objects as an invitation to start microphone capture.
            if (depth != 0 &&
                !((parent == c::phone_phoneCall && field == f::phone_phoneCall_phone_call) ||
                  (parent == c::updatePhoneCall && field == f::updatePhoneCall_phone_call)))
                return false;
            call_ = {};
            active_ = true;
            depth_ = depth;
            call_.phase = ctor == c::phoneCallWaiting     ? PhonePhase::Waiting
                          : ctor == c::phoneCallRequested ? PhonePhase::Requested
                          : ctor == c::phoneCallAccepted  ? PhonePhase::Accepted
                          : ctor == c::phoneCall          ? PhonePhase::Ready
                          : ctor == c::phoneCallDiscarded ? PhonePhase::Discarded
                                                          : PhonePhase::Empty;
        } else if (active_ && ctor == c::phoneConnection) {
            if (call_.relays.size() >= 16) return false;
            call_.relays.push_back({});
            relay_active_ = true;
        } else if (active_ && ctor == c::phoneConnectionWebrtc) {
            // Include all connection ids when assigning reflector ordinals,
            // exactly as Telegram Desktop does, even for unsupported TURN.
            if (connection_ids_.size() >= 32) return false;
        } else if (ctor == c::updatePhoneCallSignalingData) {
            if (signal_active_ || result.signals.size() >= 32) return false;
            signal_ = {};
            signal_active_ = true;
        }
        if (active_) {
            if (ctor == c::phoneCallDiscardReasonBusy) call_.reason = DiscardReason::Busy;
            if (ctor == c::phoneCallDiscardReasonMissed) call_.reason = DiscardReason::Missed;
            if (ctor == c::phoneCallDiscardReasonDisconnect)
                call_.reason = DiscardReason::Disconnect;
        }
        return true;
    }
    void end_object(std::uint32_t ctor, std::size_t depth) override {
        if (ctor == c::phoneConnection) relay_active_ = false;
        if (active_ && depth == depth_) {
            for (auto& relay : call_.relays) {
                const auto it = connection_ids_.find(relay.id);
                relay.server_id =
                    static_cast<std::uint8_t>(1 + std::distance(connection_ids_.begin(), it));
            }
            result.calls.push_back(std::move(call_));
            connection_ids_.clear();
            active_ = false;
        }
        if (ctor == c::updatePhoneCallSignalingData && signal_active_) {
            result.signals.push_back(std::move(signal_));
            signal_active_ = false;
        }
    }
    void on_integer(std::uint32_t ctor, std::uint16_t field, std::int64_t value) override {
        if (signal_active_ && ctor == c::updatePhoneCallSignalingData &&
            field == f::updatePhoneCallSignalingData_phone_call_id)
            signal_.id = value;
        if (!active_) return;
#define COMMON(name)                                                                \
    if (ctor == c::name) {                                                          \
        if (field == f::name##_id) call_.id = value;                                \
        if (field == f::name##_access_hash) call_.access_hash = value;              \
        if (field == f::name##_admin_id) call_.admin_id = value;                    \
        if (field == f::name##_participant_id) call_.participant_id = value;        \
        if (field == f::name##_date) call_.date = static_cast<std::int32_t>(value); \
        if (field == f::name##_video) call_.video = value != 0;                     \
    }
        COMMON(phoneCallWaiting)
        COMMON(phoneCallRequested)
        COMMON(phoneCallAccepted)
        COMMON(phoneCall)
#undef COMMON
        if (ctor == c::phoneCall && field == f::phoneCall_key_fingerprint)
            call_.fingerprint = value;
        if (ctor == c::phoneCall && field == f::phoneCall_start_date)
            call_.start_date = static_cast<std::int32_t>(value);
        if (ctor == c::phoneCallWaiting && field == f::phoneCallWaiting_receive_date)
            call_.receive_date = static_cast<std::int32_t>(value);
        if (ctor == c::phoneCallDiscarded && field == f::phoneCallDiscarded_id) call_.id = value;
        if (ctor == c::phoneCallEmpty && field == f::phoneCallEmpty_id) call_.id = value;
        if (ctor == c::phoneCallProtocol) {
            if (field == f::phoneCallProtocol_min_layer)
                call_.min_layer = static_cast<std::int32_t>(value);
            if (field == f::phoneCallProtocol_max_layer)
                call_.max_layer = static_cast<std::int32_t>(value);
            if (field == f::phoneCallProtocol_udp_reflector) call_.reflector = value != 0;
        }
        if (ctor == c::phoneConnectionWebrtc && field == f::phoneConnectionWebrtc_id)
            connection_ids_.insert(value);
        if (relay_active_ && ctor == c::phoneConnection) {
            auto& r = call_.relays.back();
            if (field == f::phoneConnection_id) {
                r.id = value;
                connection_ids_.insert(value);
            }
            if (field == f::phoneConnection_tcp) r.tcp = value != 0;
            if (field == f::phoneConnection_port && value > 0 && value <= 65535)
                r.port = static_cast<std::uint16_t>(value);
        }
    }
    void on_string(std::uint32_t ctor, std::uint16_t field, const std::string& value) override {
        if (signal_active_ && ctor == c::updatePhoneCallSignalingData &&
            field == f::updatePhoneCallSignalingData_data) {
            if (value.size() > 16384) {
                invalid_ = true;
                return;
            }
            signal_.data.assign(value.begin(), value.end());
        }
        if (!active_) return;
        if ((ctor == c::phoneCallRequested && field == f::phoneCallRequested_g_a_hash) ||
            (ctor == c::phoneCallAccepted && field == f::phoneCallAccepted_g_b) ||
            (ctor == c::phoneCall && field == f::phoneCall_g_a_or_b)) {
            if (value.size() > 256) {
                invalid_ = true;
                return;
            }
            call_.public_value.assign(value.begin(), value.end());
        }
        if (ctor == c::phoneCallProtocol && field == f::phoneCallProtocol_library_versions) {
            if (value.size() > 32 || call_.versions.size() >= 16) {
                invalid_ = true;
                return;
            }
            call_.versions.push_back(value);
        }
        if (relay_active_ && ctor == c::phoneConnection) {
            auto& r = call_.relays.back();
            if (field == f::phoneConnection_ip) {
                if (value.size() > 64) {
                    invalid_ = true;
                    return;
                }
                r.ip = value;
            }
            if (field == f::phoneConnection_peer_tag) {
                if (value.size() != 16) {
                    invalid_ = true;
                    return;
                }
                std::copy(value.begin(), value.end(), r.tag.begin());
            }
        }
    }
    bool valid() const { return !invalid_; }

   private:
    PhoneCall call_;
    PhoneSignal signal_;
    std::set<std::int64_t> connection_ids_;
    bool active_ = false, relay_active_ = false, signal_active_ = false, invalid_ = false;
    std::size_t depth_ = 0;
};
}  // namespace
bool PhoneCall::supports_audio() const {
    return !video && reflector && min_layer <= 92 && max_layer >= 65 &&
           std::find(versions.begin(), versions.end(), "2.7.7") != versions.end();
}
Bytes request_dh_config() {
    TlWriter w;
    w.put_u32(0x26cf8950);
    w.put_i32(0);
    w.put_i32(256);
    return w.take();
}
bool parse_dh_config(const Bytes& body, DhConfig& result) {
    Bytes storage;
    const Bytes* decoded = nullptr;
    if (!unpack(body, storage, decoded) || decoded->size() > 2048) return false;
    TlReader r(*decoded);
    std::uint32_t ctor = 0;
    DhConfig next;
    if (!r.get_u32(ctor) || ctor != c::messages_dhConfig || !r.get_i32(next.generator) ||
        !r.get_bytes(next.prime) || !r.get_i32(next.version) || !r.get_bytes(next.random) ||
        r.remaining() || next.prime.size() != 256 || next.random.size() != 256)
        return false;
    result = std::move(next);
    return true;
}
Bytes request_call(std::int64_t user, std::int64_t hash, std::int32_t random,
                   const mtproto::Sha256Digest& commitment) {
    TlWriter w;
    w.put_u32(0x42ff96ed);
    w.put_u32(0);
    w.put_u32(c::inputUser);
    w.put_i64(user);
    w.put_i64(hash);
    w.put_i32(random);
    w.put_bytes(Bytes(commitment.begin(), commitment.end()));
    protocol(w);
    return w.take();
}
Bytes accept_call(std::int64_t id, std::int64_t hash, const Bytes& pub) {
    if (pub.empty() || pub.size() > 256) return {};
    TlWriter w;
    w.put_u32(0x3bd2b4a0);
    peer(w, id, hash);
    w.put_bytes(pub);
    protocol(w);
    return w.take();
}
Bytes confirm_call(std::int64_t id, std::int64_t hash, const Bytes& pub, std::int64_t fingerprint) {
    if (pub.empty() || pub.size() > 256) return {};
    TlWriter w;
    w.put_u32(0x2efe1722);
    peer(w, id, hash);
    w.put_bytes(pub);
    w.put_i64(fingerprint);
    protocol(w);
    return w.take();
}
Bytes received_call(std::int64_t id, std::int64_t hash) {
    TlWriter w;
    w.put_u32(0x17d54f61);
    peer(w, id, hash);
    return w.take();
}
Bytes discard_call(std::int64_t id, std::int64_t hash, int duration, DiscardReason reason,
                   std::int64_t connection) {
    TlWriter w;
    w.put_u32(0xb2cbc1c0);
    w.put_u32(0);
    peer(w, id, hash);
    w.put_i32(std::max(0, duration));
    w.put_u32(reason == DiscardReason::Busy         ? c::phoneCallDiscardReasonBusy
              : reason == DiscardReason::Missed     ? c::phoneCallDiscardReasonMissed
              : reason == DiscardReason::Disconnect ? c::phoneCallDiscardReasonDisconnect
                                                    : c::phoneCallDiscardReasonHangup);
    w.put_i64(connection);
    return w.take();
}
Bytes send_signaling(std::int64_t id, std::int64_t hash, const Bytes& data) {
    if (data.size() > 16384 || data.empty()) return {};
    TlWriter w;
    w.put_u32(0xff7a9383);
    peer(w, id, hash);
    w.put_bytes(data);
    return w.take();
}
bool parse_phone_updates(const Bytes& body, PhoneUpdates& result) {
    Bytes storage;
    const Bytes* decoded = nullptr;
    if (!unpack(body, storage, decoded)) return false;
    TlReader reader(*decoded);
    Capture capture;
    std::string error;
    if (!walk_object(reader, tl_schema::kAnyType, &capture, error) || reader.remaining() ||
        !capture.valid()) {
        platform::record_diagnostic_event(("call/parse-error " + error).c_str(),
                                          reader.remaining());
        return false;
    }
    result = std::move(capture.result);
    return true;
}
}  // namespace tg3ds::calls
