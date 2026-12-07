#include <arpa/inet.h>
#include <sys/socket.h>

#include <cerrno>

#include "tg3ds/calls/socket.hpp"
namespace tg3ds::calls {
UdpBindResult bind_call_udp(int fd, std::uint32_t seed) {
    UdpBindResult out;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    for (unsigned i = 0; i < 16; ++i) {
        out.port = static_cast<std::uint16_t>(49152 + ((seed + i) & 16383));
        out.attempts = i + 1;
        local.sin_port = htons(out.port);
        errno = 0;
        out.result = ::bind(fd, reinterpret_cast<const sockaddr*>(&local), sizeof(local));
        out.error = errno;
        if (out.result >= 0 || out.error != EADDRINUSE) break;
    }
    return out;
}
}  // namespace tg3ds::calls
