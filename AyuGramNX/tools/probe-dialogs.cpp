#include <cstdlib>
#include <iostream>
#include <string>

#include "tg3ds/mtproto/probe.hpp"
#include "tg3ds/session.hpp"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: probe-dialogs <session.tgs>\n";
        return EXIT_FAILURE;
    }

    tg3ds::SessionData session;
    std::string error;
    if (!tg3ds::load_session(argv[1], session, error)) {
        std::cerr << "session unavailable: " << error << '\n';
        return EXIT_FAILURE;
    }

    const tg3ds::mtproto::DialogsProbeResult result =
        tg3ds::mtproto::probe_dialogs(session);
    if (!result.ok) {
        std::cerr << "dialogs probe failed";
        if (result.error_code != 0) {
            std::cerr << " (" << result.error_code << ')';
        }
        std::cerr << ": " << result.status << '\n';
        return EXIT_FAILURE;
    }

    std::cout << result.status << " (" << result.direct_peer_count
              << " direct peer(s), " << result.latency_ms << " ms)\n";
    return EXIT_SUCCESS;
}
