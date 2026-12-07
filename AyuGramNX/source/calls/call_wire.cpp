#include <algorithm>
#include <utility>

#include "tg3ds/calls/wire.hpp"

namespace tg3ds::calls {
namespace {
constexpr std::uint32_t kSingle = 1U << 31, kReliable = 1U << 30, kCounter = kReliable - 1;
void u32(Bytes& b, std::uint32_t x) {
    for (int i = 3; i >= 0; --i) b.push_back(static_cast<std::uint8_t>(x >> (i * 8)));
}
struct Reader {
    const Bytes& bytes;
    std::size_t at = 0;
    bool number(unsigned n, std::uint32_t& x) {
        if (n > bytes.size() - at) return false;
        x = 0;
        for (unsigned i = 0; i < n; ++i) x = (x << 8) | bytes[at++];
        return true;
    }
    bool string(std::string* out, std::size_t limit = 1024) {
        std::uint32_t size = 0;
        if (!number(4, size) || size > limit || size > bytes.size() - at) return false;
        if (out) out->assign(reinterpret_cast<const char*>(bytes.data() + at), size);
        at += size;
        return true;
    }
};
void string(Bytes& bytes, const std::string& s) {
    u32(bytes, static_cast<std::uint32_t>(s.size()));
    bytes.insert(bytes.end(), s.begin(), s.end());
}
bool credential(const std::string& value, std::size_t min, std::size_t max) {
    if (value.size() < min || value.size() > max) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '+' || c == '/';
    });
}
bool parse_body(Reader& r, std::uint8_t type, bool single, Bytes& body) {
    const auto begin = r.at;
    std::uint32_t n = 0, m = 0, k = 0;
    switch (type) {
        case 1:
            if (!r.number(1, n) || n > 32) return false;
            for (std::uint32_t i = 0; i < n; ++i)
                if (!r.string(nullptr, 1024)) return false;
            if (!r.string(nullptr, 256) || !r.string(nullptr, 256)) return false;
            break;
        case 2:
            if (!r.number(1, n) || n > 64) return false;
            for (std::uint32_t i = 0; i < n; ++i) {
                if (!r.string(nullptr, 64) || !r.number(1, m) || m > 32) return false;
                for (std::uint32_t j = 0; j < m; ++j)
                    if (!r.string(nullptr, 128) || !r.string(nullptr, 512)) return false;
            }
            if (!r.number(1, k) || k > n) return false;
            break;
        case 3:
            break;
        case 4:
            if (!r.number(1, n) || n > 5) return false;
            break;
        case 5:
        case 6:
        case 7: {
            n = static_cast<std::uint32_t>(r.bytes.size() - r.at);
            if (!single && !r.number(2, n)) return false;
            if (n > r.bytes.size() - r.at) return false;
            body.assign(r.bytes.begin() + r.at, r.bytes.begin() + r.at + n);
            r.at += n;
            return true;
        }
        case 8:
            if (!r.number(4, n)) return false;
            break;
        case 9:
            if (!r.number(1, n) || n > 1) return false;
            break;
        case 10:
            if (!r.number(1, n) || n > 1) return false;
            if ((!single || r.at < r.bytes.size()) && (!r.number(1, n) || n > 1)) return false;
            break;
        case 254:
        case 255:
            break;
        default:
            return false;
    }
    body.assign(r.bytes.begin() + begin, r.bytes.begin() + r.at);
    return true;
}
Bytes serialize(const WireMessage& m, std::uint32_t seq) {
    Bytes out;
    out.reserve(m.body.size() + 7);
    u32(out, seq);
    out.push_back(m.type);
    if (m.type >= 5 && m.type <= 7 && !(seq & kSingle)) {
        out.push_back(static_cast<std::uint8_t>(m.body.size() >> 8));
        out.push_back(static_cast<std::uint8_t>(m.body.size()));
    }
    out.insert(out.end(), m.body.begin(), m.body.end());
    return out;
}
}  // namespace
WireMessage ice_message(const IceParameters& ice) {
    WireMessage out{1, {}, true};
    if (ice.candidates.size() > 32 || !credential(ice.ufrag, 4, 256) ||
        !credential(ice.password, 22, 256))
        return {};
    out.body.push_back(static_cast<std::uint8_t>(ice.candidates.size()));
    for (const auto& c : ice.candidates) {
        if (c.size() > 1024 || c.find_first_of("\r\n\0", 0, 3) != std::string::npos) return {};
        string(out.body, c);
    }
    string(out.body, ice.ufrag);
    string(out.body, ice.password);
    return out;
}
bool read_ice_message(const WireMessage& m, IceParameters& ice) {
    if (m.type != 1) return false;
    IceParameters next;
    Reader r{m.body};
    std::uint32_t count = 0;
    if (!r.number(1, count) || count > 32) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::string s;
        if (!r.string(&s) || s.find_first_of("\r\n\0", 0, 3) != std::string::npos) return false;
        next.candidates.push_back(std::move(s));
    }
    if (!r.string(&next.ufrag, 256) || !r.string(&next.password, 256) || r.at != m.body.size() ||
        !credential(next.ufrag, 4, 256) || !credential(next.password, 22, 256))
        return false;
    ice = std::move(next);
    return true;
}
WireMessage audio_message(Bytes rtp) { return {5, std::move(rtp), false}; }
WireMessage media_state_message(bool muted) {
    return {4, {static_cast<std::uint8_t>(muted ? 0 : 1)}, true};
}
WireMessage audio_only_formats_message() { return {2, {0, 0}, true}; }
WireConnection::WireConnection(const Key& key, bool caller, bool signaling)
    : cipher_(key, caller, signaling),
      limit_(signaling ? 16384 : 1452),
      retry_ms_(signaling ? 500 : 150) {}
std::uint32_t WireConnection::next_seq() {
    if (counter_ == kCounter) {
        failed_ = true;
        return 0;
    }
    return ++counter_;
}
bool WireConnection::send(WireMessage message, std::uint64_t now, Bytes& packet) {
    packet.clear();
    if (failed_ || message.type == 0 || message.type >= 254 || message.body.size() + 23 > limit_)
        return false;
    // Validate our own serialization as well, so callers cannot emit malformed
    // control messages that would desynchronize the peer's compound packet.
    const bool single = !message.reliable && pending_.empty() && acks_.empty();
    auto encoded = serialize(message, 1U | (single ? kSingle : 0));
    Reader check{encoded, 5};
    Bytes ignored;
    if (!parse_body(check, message.type, single, ignored) || check.at != encoded.size())
        return false;
    if (message.reliable) {
        std::size_t total = 0;
        for (const auto& p : pending_) total += p.bytes.size();
        if (pending_.size() >= 32 || total + encoded.size() > 16384) {
            failed_ = true;
            return false;
        }
    }
    const auto seq = next_seq();
    if (!seq) return false;
    if (message.reliable) {
        pending_.push_back({seq | kReliable, serialize(message, seq | kReliable), 0});
        // All outstanding control messages are replayed in original order.
        for (auto& p : pending_) p.sent = 0;
        return service(now, packet);
    }
    return prepare(serialize(message, seq | (single ? kSingle : 0)), now, packet);
}
bool WireConnection::service(std::uint64_t now, Bytes& packet) {
    packet.clear();
    const bool due =
        !pending_.empty() && (!pending_.front().sent || now - pending_.front().sent >= retry_ms_);
    if (failed_ || (acks_.empty() && !due)) return false;
    const auto seq = next_seq();
    if (!seq) return false;
    Bytes body;
    u32(body, seq);
    body.push_back(254);
    return prepare(std::move(body), now, packet);
}
bool WireConnection::prepare(Bytes body, std::uint64_t now, Bytes& packet) {
    auto a = acks_.begin();
    while (a != acks_.end() && body.size() + 21 <= limit_) {
        u32(body, *a++);
        body.push_back(255);
    }
    acks_.erase(acks_.begin(), a);
    for (auto& p : pending_) {
        if (p.sent && now - p.sent < retry_ms_) break;
        if (body.size() + p.bytes.size() + 16 > limit_) break;
        body.insert(body.end(), p.bytes.begin(), p.bytes.end());
        p.sent = std::max<std::uint64_t>(1, now);
    }
    if (!cipher_.seal(body, packet)) {
        failed_ = true;
        return false;
    }
    return true;
}
bool WireConnection::receive(const Bytes& packet, std::vector<WireMessage>& messages) {
    messages.clear();
    if (failed_ || packet.size() > limit_) return false;
    Bytes plain;
    if (!cipher_.open(packet, plain)) return false;
    struct Item {
        std::uint32_t seq;
        WireMessage message;
    };
    std::vector<Item> parsed;
    Reader r{plain};
    std::uint32_t first = 0;
    while (r.at < plain.size()) {
        std::uint32_t seq = 0, type = 0;
        if (!r.number(4, seq) || !r.number(1, type) || !(seq & kCounter)) return false;
        if (parsed.empty()) {
            first = seq;
            if (received_.contains_or_old(seq & kCounter)) return false;
        }
        const bool single = (seq & kSingle) != 0;
        if ((single && (!parsed.empty() || (seq & kReliable))) ||
            (type == 254 && !parsed.empty()) || (type == 255 && parsed.empty()))
            return false;
        WireMessage m{static_cast<std::uint8_t>(type), {}, (seq & kReliable) != 0};
        if (!parse_body(r, m.type, single, m.body) || (single && r.at != plain.size()))
            return false;
        if (m.type == 1) {
            IceParameters ice;
            if (!read_ice_message(m, ice)) return false;
        }
        if (type != 255 && (seq & kCounter) > (first & kCounter)) return false;
        parsed.push_back({seq, std::move(m)});
        if (parsed.size() > 128) return false;
    }
    received_.accept(first & kCounter);
    for (auto& item : parsed) {
        auto& m = item.message;
        const auto seq = item.seq;
        if (m.type == 255) {
            pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                          [&](const Pending& p) { return p.seq == seq; }),
                           pending_.end());
        } else if (m.type != 254) {
            bool deliver = true;
            if (m.reliable) {
                if (std::find(acks_.begin(), acks_.end(), seq) == acks_.end()) {
                    if (acks_.size() >= 64) acks_.erase(acks_.begin());
                    acks_.push_back(seq);
                }
                deliver = reliable_received_.accept(seq & kCounter);
            } else if (seq != first)
                deliver = received_.accept(seq & kCounter);
            if (deliver) messages.push_back(std::move(m));
        }
    }
    return true;
}
}  // namespace tg3ds::calls
