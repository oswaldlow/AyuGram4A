#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <sstream>

#include "tg3ds/calls/relay.hpp"

namespace tg3ds::calls {
namespace {
void be(Bytes& b, std::uint64_t n, unsigned bytes) {
    for (unsigned i = bytes; i; --i) b.push_back(static_cast<std::uint8_t>(n >> ((i - 1) * 8)));
}
void le(Bytes& b, std::uint32_t n) {
    for (unsigned i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>(n >> (i * 8)));
}
std::uint32_t read_be(const std::uint8_t* p, unsigned n) {
    std::uint32_t x = 0;
    while (n--) x = (x << 8) | *p++;
    return x;
}
std::uint32_t read_le(const std::uint8_t* p) {
    return p[0] | std::uint32_t(p[1]) << 8 | std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}
void length(Bytes& b, std::size_t n) {
    b[2] = static_cast<std::uint8_t>(n >> 8);
    b[3] = static_cast<std::uint8_t>(n);
}
void attribute(Bytes& b, std::uint16_t type, const Bytes& value) {
    be(b, type, 2);
    be(b, value.size(), 2);
    b.insert(b.end(), value.begin(), value.end());
    while (b.size() % 4) b.push_back(0);
}
void number_attr(Bytes& b, std::uint16_t type, std::uint64_t value, unsigned size) {
    Bytes v;
    be(v, value, size);
    attribute(b, type, v);
}
bool authenticate(Bytes& b, const std::string& password) {
    length(b, b.size() + 24 - 20);
    mtproto::Sha1Digest mac{};
    if (!hmac_sha1(reinterpret_cast<const std::uint8_t*>(password.data()), password.size(),
                   b.data(), b.size(), mac))
        return false;
    attribute(b, 0x0008, Bytes(mac.begin(), mac.end()));
    length(b, b.size() + 8 - 20);
    const auto crc =
        static_cast<std::uint32_t>(crc32(0, b.data(), static_cast<uInt>(b.size()))) ^ 0x5354554eU;
    number_attr(b, 0x8028, crc, 4);
    return true;
}
Bytes header(const StunTransaction& transaction, bool response) {
    Bytes out;
    be(out, response ? 0x0101 : 0x0001, 2);
    be(out, 0, 2);
    be(out, 0x2112a442, 4);
    out.insert(out.end(), transaction.begin(), transaction.end());
    return out;
}
bool decimal(const std::string& s, std::uint32_t& n) {
    if (s.empty() || s.size() > 10) return false;
    std::uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + unsigned(c - '0');
        if (v > UINT32_MAX) return false;
    }
    n = static_cast<std::uint32_t>(v);
    return true;
}
}  // namespace
std::string relay_candidate(const RelayCandidate& c) {
    if (!c.server_id || !c.tag || !c.port) return {};
    // V0 NetworkManager creates P2PTransportChannel("transport", 0).
    return "candidate:" + std::to_string(c.server_id) + " 0 udp 16777215 reflector-" +
           std::to_string(c.server_id) + "-" + std::to_string(c.tag) + ".reflector " +
           std::to_string(c.port) + " typ relay generation 0";
}
bool parse_relay_candidate(const std::string& input, RelayCandidate& candidate) {
    if (input.size() > 1024 || input.find_first_of("\r\n\0", 0, 3) != std::string::npos)
        return false;
    std::istringstream stream(input);
    std::string foundation, component, proto, priority, host, port, typ, type;
    if (!(stream >> foundation >> component >> proto >> priority >> host >> port >> typ >> type) ||
        foundation.rfind("candidate:", 0) != 0 || component != "0" ||
        (proto != "udp" && proto != "UDP") || typ != "typ" || type != "relay")
        return false;
    const std::string prefix = "reflector-", suffix = ".reflector";
    if (host.rfind(prefix, 0) != 0 || host.size() < prefix.size() + suffix.size() + 3 ||
        host.compare(host.size() - suffix.size(), suffix.size(), suffix) != 0)
        return false;
    const auto dash = host.find('-', prefix.size());
    if (dash == std::string::npos) return false;
    std::uint32_t sid = 0, tag = 0, p = 0, prio = 0;
    if (!decimal(host.substr(prefix.size(), dash - prefix.size()), sid) || sid == 0 || sid > 255 ||
        !decimal(host.substr(dash + 1, host.size() - suffix.size() - dash - 1), tag) || !tag ||
        !decimal(port, p) || !p || p > 65535 || !decimal(priority, prio))
        return false;
    candidate = {static_cast<std::uint8_t>(sid), tag, static_cast<std::uint16_t>(p)};
    return true;
}
Bytes relay_hello(const RelayEndpoint& r, std::uint32_t local) {
    if (!local) return {};
    Bytes b(r.tag.begin(), r.tag.begin() + 12);
    le(b, local);
    b.insert(b.end(), 12, 255);
    b.insert(b.end(), {254, 255, 255, 255});
    be(b, 123, 8);
    return b;
}
Bytes relay_wrap(const RelayEndpoint& r, std::uint32_t local, std::uint32_t remote,
                 const Bytes& payload) {
    if (!local || !remote || payload.empty() || payload.size() > 1452) return {};
    Bytes b(r.tag.begin(), r.tag.begin() + 12);
    le(b, remote);
    le(b, local);
    be(b, payload.size(), 4);
    b.insert(b.end(), payload.begin(), payload.end());
    while (b.size() % 4) b.push_back(0);
    return b;
}
bool relay_unwrap(const RelayEndpoint& r, std::uint32_t local, const Bytes& b,
                  std::uint32_t& sender, Bytes& payload) {
    sender = 0;
    payload.clear();
    if (b.size() < 24 || b.size() > 1480 || !constant_equal(r.tag.data(), b.data(), 12) ||
        read_le(b.data() + 12) != local)
        return false;
    // Hello/pong service records never enter the encrypted media path.
    if (b.size() >= 28 &&
        std::all_of(b.begin() + 16, b.begin() + 28, [](std::uint8_t c) { return c == 255; }))
        return false;
    const auto size = read_be(b.data() + 20, 4), tag = read_le(b.data() + 16);
    if (!tag || !size || size > 1452 || size > b.size() - 24 || b.size() - 24 - size > 3)
        return false;
    sender = tag;
    payload.assign(b.begin() + 24, b.begin() + 24 + size);
    return true;
}
bool is_stun(const Bytes& p) {
    return p.size() >= 20 && (p[0] & 0xc0) == 0 && read_be(p.data() + 4, 4) == 0x2112a442;
}
Bytes stun_request(const StunTransaction& transaction, const IceParameters& local,
                   const IceParameters& remote, bool controlling, std::uint64_t tie,
                   bool nominate) {
    if (local.ufrag.empty() || remote.ufrag.empty() || remote.password.size() < 22) return {};
    Bytes b = header(transaction, false);
    const auto user = remote.ufrag + ":" + local.ufrag;
    attribute(b, 0x0006, Bytes(user.begin(), user.end()));
    number_attr(b, 0x0024, 16777215, 4);
    number_attr(b, controlling ? 0x802a : 0x8029, tie, 8);
    if (controlling && nominate) attribute(b, 0x0025, {});
    if (!authenticate(b, remote.password)) return {};
    return b;
}
Bytes stun_response(const StunTransaction& transaction, const std::string& password,
                    std::uint32_t ip, std::uint16_t port) {
    Bytes b = header(transaction, true), address{0, 1};
    be(address, port ^ 0x2112, 2);
    be(address, ip ^ 0x2112a442, 4);
    attribute(b, 0x0020, address);
    if (!authenticate(b, password)) return {};
    return b;
}
bool stun_authenticate(const Bytes& p, const std::string& password, StunBinding& binding) {
    if (!is_stun(p) || p.size() > 1024 || p.size() % 4 || read_be(p.data() + 2, 2) != p.size() - 20)
        return false;
    const auto type = read_be(p.data(), 2);
    if (type != 0x0001 && type != 0x0101) return false;
    StunBinding out;
    out.response = type == 0x0101;
    std::copy_n(p.data() + 8, 12, out.transaction.begin());
    bool integrity = false, fingerprint = false, username = false, role = false;
    for (std::size_t at = 20; at < p.size();) {
        if (p.size() - at < 4) return false;
        const auto attr = read_be(p.data() + at, 2), size = read_be(p.data() + at + 2, 2);
        if (size > p.size() - at - 4) return false;
        const auto padded = (size + 3U) & ~3U;
        if (padded > p.size() - at - 4) return false;
        const auto* value = p.data() + at + 4;
        if (integrity && attr != 0x8028) return false;
        if (attr == 0x0008) {
            if (integrity || size != 20) return false;
            Bytes prefix(p.begin(), p.begin() + at);
            length(prefix, at + 24 - 20);
            mtproto::Sha1Digest mac{};
            if (!hmac_sha1(reinterpret_cast<const std::uint8_t*>(password.data()), password.size(),
                           prefix.data(), prefix.size(), mac) ||
                !constant_equal(mac.data(), value, 20))
                return false;
            integrity = true;
        } else if (attr == 0x8028) {
            if (!integrity || fingerprint || size != 4 || at + 8 != p.size()) return false;
            const auto crc =
                static_cast<std::uint32_t>(crc32(0, p.data(), static_cast<uInt>(at))) ^ 0x5354554eU;
            if (crc != read_be(value, 4)) return false;
            fingerprint = true;
        } else if (attr == 0x0006) {
            if (username || size > 513) return false;
            out.username.assign(reinterpret_cast<const char*>(value), size);
            username = true;
        } else if (attr == 0x0025) {
            if (size || out.nominate) return false;
            out.nominate = true;
        } else if (attr == 0x802a || attr == 0x8029) {
            if (role || size != 8) return false;
            role = true;
            out.controlling = attr == 0x802a;
            for (unsigned i = 0; i < 8; ++i) out.tie_breaker = (out.tie_breaker << 8) | value[i];
        } else if (attr == 0x0024) {
            if (size != 4) return false;
        } else if (attr == 0x0020) {
            if (size != 8 && size != 20) return false;
        } else if (attr < 0x8000)
            return false;
        at += 4 + padded;
    }
    if (!integrity || !fingerprint || (!out.response && (!username || !role))) return false;
    binding = std::move(out);
    return true;
}
}  // namespace tg3ds::calls
