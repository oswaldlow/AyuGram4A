#include <cstdlib>
#include <iostream>
#include <string>

#include "tg3ds/mtproto/probe.hpp"
#include "tg3ds/session.hpp"

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        std::cerr << "usage: probe-history <session.tgs> [records 1..6]\n";
        return EXIT_FAILURE;
    }

    std::size_t requested_records = 1;
    if (argc == 3) {
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(argv[2], &end, 10);
        if (end == argv[2] || *end != '\0' || parsed == 0 || parsed > 6) {
            std::cerr << "records must be between 1 and 6\n";
            return EXIT_FAILURE;
        }
        requested_records = static_cast<std::size_t>(parsed);
    }

    tg3ds::SessionData session;
    std::string error;
    if (!tg3ds::load_session(argv[1], session, error)) {
        std::cerr << "session unavailable: " << error << '\n';
        return EXIT_FAILURE;
    }

    const tg3ds::mtproto::HistoryProbeResult result =
        tg3ds::mtproto::probe_saved_history(session, requested_records);
    if (!result.ok) {
        std::cerr << "history probe failed";
        if (result.error_code != 0) {
            std::cerr << " (" << result.error_code << ')';
        }
        std::cerr << ": " << result.status << '\n';
        return EXIT_FAILURE;
    }

    std::cout << result.status << " (" << result.message_count
              << " message decoded, " << result.latency_ms << " ms)\n";
    return EXIT_SUCCESS;
}
