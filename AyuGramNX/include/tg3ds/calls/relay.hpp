#pragma once
#include "tg3ds/calls/wire.hpp"

namespace tg3ds::calls {
struct RelayEndpoint {
    std::int64_t id = 0;
    std::string ip;
    std::uint16_t port = 0;
    std::array<std::uint8_t, 16> tag{};
    std::uint8_t server_id = 0;
    bool tcp = false;
};
struct RelayCandidate {
    std::uint8_t server_id = 0;
    std::uint32_t tag = 0;
    std::uint16_t port = 0;
};
std::string relay_candidate(const RelayCandidate& candidate);
bool parse_relay_candidate(const std::string& sdp, RelayCandidate& candidate);
Bytes relay_hello(const RelayEndpoint& relay, std::uint32_t local_tag);
Bytes relay_wrap(const RelayEndpoint& relay, std::uint32_t local_tag, std::uint32_t remote_tag,
                 const Bytes& payload);
bool relay_unwrap(const RelayEndpoint& relay, std::uint32_t local_tag, const Bytes& packet,
                  std::uint32_t& sender, Bytes& payload);

using StunTransaction = std::array<std::uint8_t, 12>;
struct StunBinding {
    StunTransaction transaction{};
    bool response = false, nominate = false, controlling = false;
    std::uint64_t tie_breaker = 0;
    std::string username;
};
Bytes stun_request(const StunTransaction& transaction, const IceParameters& local,
                   const IceParameters& remote, bool controlling, std::uint64_t tie_breaker,
                   bool nominate);
Bytes stun_response(const StunTransaction& transaction, const std::string& password,
                    std::uint32_t mapped_ipv4, std::uint16_t mapped_port);
bool stun_authenticate(const Bytes& packet, const std::string& password, StunBinding& binding);
bool is_stun(const Bytes& packet);
}  // namespace tg3ds::calls
