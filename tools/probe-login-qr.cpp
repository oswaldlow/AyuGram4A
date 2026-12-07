// Host repro for the QR sign-in path: builds an AppController with no
// session, starts it the way switch/main_sporegram.cpp does, pumps it like the
// frame loop and reports how long it takes to reach AuthQr with a QR url.
//
//   probe-login-qr <state-dir> [seconds] [proxy-link|direct] [--trace]
//
// Credentials come from TELEGRAM_API_ID / TELEGRAM_API_HASH. Only a login
// token is requested; nothing is ever signed in. Exit status 0 when the QR
// arrived, 2 when it did not within the budget.
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>

#include "tg3ds/app/controller.hpp"
#include "tg3ds/client_credentials.hpp"
#include "tg3ds/platform/proxy.hpp"

namespace {

const char* phase_name(tg3ds::AppPhase phase) {
    switch (phase) {
        case tg3ds::AppPhase::Starting: return "Starting";
        case tg3ds::AppPhase::SessionUnavailable: return "SessionUnavailable";
        case tg3ds::AppPhase::SessionRevoked: return "SessionRevoked";
        case tg3ds::AppPhase::NetworkUnavailable: return "NetworkUnavailable";
        case tg3ds::AppPhase::Connecting: return "Connecting";
        case tg3ds::AppPhase::Connected: return "Connected";
        case tg3ds::AppPhase::SyncingDialogs: return "SyncingDialogs";
        case tg3ds::AppPhase::Ready: return "Ready";
        case tg3ds::AppPhase::AuthConnecting: return "AuthConnecting";
        case tg3ds::AppPhase::AuthQrConfig: return "AuthQrConfig";
        case tg3ds::AppPhase::AuthQrLoading: return "AuthQrLoading";
        case tg3ds::AppPhase::AuthQr: return "AuthQr";
        case tg3ds::AppPhase::AuthQrExpired: return "AuthQrExpired";
        case tg3ds::AppPhase::AuthQrImporting: return "AuthQrImporting";
        case tg3ds::AppPhase::AuthPhone: return "AuthPhone";
        case tg3ds::AppPhase::AuthSendingCode: return "AuthSendingCode";
        case tg3ds::AppPhase::AuthCode: return "AuthCode";
        case tg3ds::AppPhase::AuthPasswordLoading: return "AuthPasswordLoading";
        case tg3ds::AppPhase::AuthPassword: return "AuthPassword";
        case tg3ds::AppPhase::AuthSigningIn: return "AuthSigningIn";
        case tg3ds::AppPhase::Error: return "Error";
    }
    return "?";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: probe-login-qr <state-dir> [seconds] [proxy-link|direct] [--trace]\n";
        return EXIT_FAILURE;
    }
    const std::string state_dir = argv[1];
    const int seconds = argc > 2 ? std::atoi(argv[2]) : 40;
    const std::string link = argc > 3 ? argv[3] : "direct";
    const bool trace = argc > 4 && std::string(argv[4]) == "--trace";
    const char* hold_text = std::getenv("QR_HOLD_SECONDS");
    const long hold_s = hold_text != nullptr ? std::atol(hold_text) : 0;
    long hold_until = 0;

    const char* id_text = std::getenv("TELEGRAM_API_ID");
    const char* hash_text = std::getenv("TELEGRAM_API_HASH");
    if (id_text == nullptr || hash_text == nullptr ||
        !tg3ds::client_config::set_runtime_credentials(
            static_cast<std::int32_t>(std::atol(id_text)), hash_text)) {
        std::cerr << "TELEGRAM_API_ID / TELEGRAM_API_HASH are not usable\n";
        return EXIT_FAILURE;
    }

    if (link != "direct") {
        tg3ds::platform::ProxyConfig proxy;
        std::string error;
        if (!tg3ds::platform::parse_proxy_link(link, proxy, error)) {
            std::cerr << "proxy link rejected: " << error << '\n';
            return EXIT_FAILURE;
        }
        tg3ds::platform::set_proxy(proxy);
        std::cout << "proxy: " << tg3ds::platform::proxy_summary(proxy) << '\n';
    } else {
        std::cout << "proxy: none\n";
    }

    const auto started = std::chrono::steady_clock::now();
    const auto elapsed_ms = [&started] {
        return static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - started)
                                     .count());
    };
    if (trace) {
        tg3ds::app::set_app_trace_sink([&elapsed_ms](const std::string& line) {
            std::cout << elapsed_ms() << "ms  trace: " << line << '\n';
        });
    }

    int result = 2;
    {
        tg3ds::app::AppController controller(state_dir + "/session.tgs",
                                             state_dir + "/cache/runtime-state.tgs");
        controller.initialize();
        controller.enable_background_work();
        controller.set_foreground(true);
        {
            tg3ds::ui::UiAction retention;
            retention.type = tg3ds::ui::UiActionType::SetHistoryRetention;
            retention.value = 0;
            controller.dispatch(retention);
        }
        controller.set_foreground(true);

        std::string last;
        while (true) {
            const long now = elapsed_ms();
            if (now > seconds * 1000L && result != 0) {
                const auto& model = controller.model();
                std::cout << "RESULT TIMEOUT after " << now << "ms in "
                          << phase_name(model.phase) << " | " << model.status
                          << " | " << model.detail << '\n';
                break;
            }
            controller.pump();
            const auto& model = controller.model();
            const std::string line = std::string(phase_name(model.phase)) + " | " +
                                     model.status + " | " + model.detail +
                                     (model.debug_detail.empty() ? "" : " | dbg: " + model.debug_detail) +
                                     (model.auth_qr_url.empty() ? "" : " | qr");
            if (line != last) {
                std::cout << now << "ms  " << line << '\n';
                last = line;
            }
            if (model.phase == tg3ds::AppPhase::AuthQr && !model.auth_qr_url.empty() &&
                result != 0) {
                std::cout << "RESULT OK " << now << "ms\n";
                result = 0;
                if (hold_s <= 0) break;
                hold_until = now + hold_s * 1000L;
            }
            if (result == 0 && hold_s > 0) {
                if (model.phase != tg3ds::AppPhase::AuthQr &&
                    model.phase != tg3ds::AppPhase::AuthQrLoading &&
                    model.phase != tg3ds::AppPhase::AuthQrExpired &&
                    model.phase != tg3ds::AppPhase::AuthQrConfig &&
                    model.phase != tg3ds::AppPhase::AuthConnecting) {
                    std::cout << "HOLD FAIL at " << now << "ms\n";
                    result = 3;
                    break;
                }
                if (now >= hold_until) {
                    std::cout << "HOLD OK " << hold_s << "s\n";
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    }
    std::cout.flush();
    return result;
}
