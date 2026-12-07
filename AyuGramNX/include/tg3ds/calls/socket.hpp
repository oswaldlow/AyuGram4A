#pragma once
#include <cstdint>
namespace tg3ds::calls {
struct UdpBindResult {
    int result = -1, error = 0;
    std::uint16_t port = 0;
    unsigned attempts = 0;
};
// SOC rejects bind(INADDR_ANY, port0) on hardware. Use a random high port;
// retry only address collisions, with a strict bound and no shared fixed port.
UdpBindResult bind_call_udp(int fd, std::uint32_t seed);
}  // namespace tg3ds::calls
