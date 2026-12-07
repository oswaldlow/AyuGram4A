#include <iostream>
#include <string>

#include "tg3ds/mtproto/probe.hpp"
#include "tg3ds/session.hpp"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: probe-session SESSION.tgs\n";
        return 2;
    }

    tg3ds::SessionData session;
    std::string error;
    if (!tg3ds::load_session(argv[1], session, error)) {
        std::cerr << error << '\n';
        return 1;
    }
    const tg3ds::mtproto::ProbeResult result =
        tg3ds::mtproto::probe_telegram(session);
    std::cout << result.status << '\n';
    return result.ok ? 0 : 1;
}
