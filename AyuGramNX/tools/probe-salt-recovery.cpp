#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include "tg3ds/mtproto/connection.hpp"
#include "tg3ds/mtproto/session_state.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/session.hpp"

namespace {

constexpr auto kTimeout = std::chrono::seconds(10);

std::int64_t make_probe_session_id() {
    std::array<std::uint8_t, sizeof(std::int64_t)> bytes{};
    if (!tg3ds::platform::secure_random(bytes.data(), bytes.size())) {
        return 0;
    }

    std::uint64_t value = 0;
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8U);
    }
    value &= ~(std::uint64_t{1} << 63U);
    return value == 0 ? 1 : static_cast<std::int64_t>(value);
}

int fail(const std::string& detail) {
    std::cerr << "salt recovery probe failed: " << detail << '\n';
    return EXIT_FAILURE;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: probe-salt-recovery SESSION.tgs\n";
        return EXIT_FAILURE;
    }

    tg3ds::SessionData session;
    std::string error;
    if (!tg3ds::load_session(argv[1], session, error)) {
        return fail(error.empty() ? "session unavailable" : error);
    }

    tg3ds::platform::NetworkRuntime network;
    if (!network.initialize(error)) {
        return fail(error.empty() ? "network initialization failed" : error);
    }

    tg3ds::mtproto::SessionState state;
    const std::int64_t session_id = make_probe_session_id();
    if (session_id == 0) {
        return fail("secure random failed while creating probe session");
    }
    state.reset(session_id);

    // This is deliberately not persisted. A server salt of one cannot be a
    // valid MTProto salt, so the server must return bad_server_salt before the
    // ping can succeed.
    state.server_salt = 1;

    tg3ds::mtproto::Connection connection(session, state);
    if (!connection.start(error)) {
        return fail(error.empty() ? "connection could not start" : error);
    }

    bool salt_updated = false;
    bool message_retried = false;
    const auto started = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - started < kTimeout) {
        connection.pump();

        tg3ds::mtproto::ConnectionEvent event;
        while (connection.pop_event(event)) {
            switch (event.type) {
                case tg3ds::mtproto::ConnectionEventType::SocketConnected:
                    if (!connection.send_ping(error)) {
                        connection.close();
                        return fail(error.empty() ? "ping could not be sent" : error);
                    }
                    break;
                case tg3ds::mtproto::ConnectionEventType::ServerSaltUpdated:
                    if (event.error_code == 48) {
                        salt_updated = true;
                    }
                    break;
                case tg3ds::mtproto::ConnectionEventType::OutgoingMessageRetried:
                    if (event.error_code == 48 && event.value != 0 &&
                        event.replacement_message_id != 0 &&
                        event.value != event.replacement_message_id) {
                        message_retried = true;
                    }
                    break;
                case tg3ds::mtproto::ConnectionEventType::Pong:
                    connection.close();
                    if (salt_updated && message_retried) {
                        std::cout << "salt recovery probe passed\n";
                        return EXIT_SUCCESS;
                    }
                    return fail("ping completed without a verified salt retry");
                case tg3ds::mtproto::ConnectionEventType::Error:
                    connection.close();
                    return fail(event.detail.empty() ? "transport failed" : event.detail);
                case tg3ds::mtproto::ConnectionEventType::Closed:
                    return fail("connection closed");
                case tg3ds::mtproto::ConnectionEventType::RpcResult:
                case tg3ds::mtproto::ConnectionEventType::RpcError:
                case tg3ds::mtproto::ConnectionEventType::IncomingMessage:
                    break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    connection.close();
    return fail("timed out before pong");
}
