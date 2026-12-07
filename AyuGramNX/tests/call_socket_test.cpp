#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <iostream>
#include <vector>

#include "tg3ds/calls/socket.hpp"
using tg3ds::calls::bind_call_udp;
int main() {
    const int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0);
    assert(a >= 0 && b >= 0);
    const auto first = bind_call_udp(a, 0);
    assert(first.result == 0 && first.error == 0 && first.port >= 49152);
    sockaddr_in destination{};
    socklen_t size = sizeof(destination);
    assert(getsockname(a, reinterpret_cast<sockaddr*>(&destination), &size) == 0);
    assert(ntohs(destination.sin_port) == first.port);
    const auto second = bind_call_udp(b, first.port - 49152);
    assert(second.result == 0 && second.attempts >= 2 && second.port != first.port);
    destination.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const char payload[] = "UDP media port regression";
    assert(sendto(b, payload, sizeof(payload), 0, reinterpret_cast<sockaddr*>(&destination),
                  sizeof(destination)) == sizeof(payload));
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(a, &ready);
    timeval wait{};
    wait.tv_usec = 250000;
    assert(select(a + 1, &ready, nullptr, nullptr, &wait) == 1);
    char received[64]{};
    sockaddr_in from{};
    size = sizeof(from);
    assert(recvfrom(a, received, sizeof(received), 0, reinterpret_cast<sockaddr*>(&from), &size) ==
           sizeof(payload));
    assert(ntohs(from.sin_port) == second.port && std::string(received) == payload);
    close(a);
    const int reopened = socket(AF_INET, SOCK_DGRAM, 0);
    assert(reopened >= 0);
    const auto again = bind_call_udp(reopened, first.port - 49152);
    assert(again.result == 0 && again.port == first.port && again.attempts == 1);
    close(reopened);
    close(b);
    const auto invalid = bind_call_udp(-1, 0);
    assert(invalid.result < 0 && invalid.error == EBADF && invalid.attempts == 1);
    // Force all sixteen candidates occupied, including the top-of-range wrap.
    constexpr unsigned seed = 16383;
    std::vector<int> held;
    for (unsigned i = 0; i < 16; ++i) {
        const int fd = socket(AF_INET, SOCK_DGRAM, 0);
        assert(fd >= 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(49152 + ((seed + i) & 16383));
        const int result = bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        if (result == 0)
            held.push_back(fd);
        else {
            assert(errno == EADDRINUSE);
            close(fd);
        }
    }
    const int blocked = socket(AF_INET, SOCK_DGRAM, 0);
    assert(blocked >= 0);
    const auto exhausted = bind_call_udp(blocked, seed);
    assert(exhausted.result < 0 && exhausted.error == EADDRINUSE && exhausted.attempts == 16);
    close(blocked);
    for (int fd : held) close(fd);
    const int wrapped = socket(AF_INET, SOCK_DGRAM, 0);
    assert(wrapped >= 0);
    const auto high = bind_call_udp(wrapped, 0xffffffffU);
    assert(high.result == 0 && high.port >= 49152 && high.attempts <= 16);
    close(wrapped);
    std::cout << "CALL SOCKET PASS: nonzero random high port, real datagram/source port, collision "
                 "retry, release/rebind, bounded exhaustion/wrap, fatal error no retry\n";
}
