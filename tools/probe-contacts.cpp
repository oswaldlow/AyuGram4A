#include <cstdlib>
#include <iostream>
#include <string>

#include "tg3ds/mtproto/probe.hpp"
#include "tg3ds/session.hpp"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: probe-contacts <session.tgs>\n";
        return EXIT_FAILURE;
    }

    tg3ds::SessionData session;
    std::string error;
    if (!tg3ds::load_session(argv[1], session, error)) {
        std::cerr << "session unavailable: " << error << '\n';
        return EXIT_FAILURE;
    }

    const tg3ds::mtproto::ContactsProbeResult result =
        tg3ds::mtproto::probe_contacts(session);
    if (!result.ok) {
        std::cerr << "contacts probe failed";
        if (result.error_code != 0) {
            std::cerr << " (" << result.error_code << ')';
        }
        std::cerr << ": " << result.status << '\n';
        return EXIT_FAILURE;
    }

    std::cout << result.status << " (" << result.contact_count
              << " usable contact(s), " << result.unavailable_count
              << " unavailable, " << result.latency_ms << " ms";
    if (result.direct_history_verified) {
        std::cout << ", direct history decoded: "
                  << result.direct_message_count << " message(s)";
    }
    std::cout << ")\n";
    return EXIT_SUCCESS;
}
