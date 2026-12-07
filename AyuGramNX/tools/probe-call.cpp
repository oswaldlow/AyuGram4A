// Explicitly authorized live smoke only. Resolve first; --call requires the
// exact previously inspected user id. One attempt, automatic hangup, no retry.
// Uses production controller/worker. The live macOS build links the AudioQueue
// adapter; the default host build uses silent audio. No audio is stored.
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>

#include "tg3ds/app/controller.hpp"
#include "tg3ds/calls/device.hpp"
#include "tg3ds/platform/slow_trace.hpp"
int main(int argc, char** argv) {
    if(argc==2 && std::string(argv[1])=="--audio-test") {
        tg3ds::calls::CallDevice device;std::string error;
        if(!device.open(error)){std::cerr<<error<<std::endl;return 1;}
        const auto until=tg3ds::platform::monotonic_time_microseconds()+2500000;
        unsigned frames=0,played=0;int peak=0;tg3ds::calls::AudioFrame pcm{},silence{};
        while(tg3ds::platform::monotonic_time_microseconds()<until) {
            while(device.capture(pcm)){++frames;for(auto sample:pcm)peak=std::max(peak,std::abs(int(sample)));}
            while(device.playback_ready() && device.play(silence))++played;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        std::cout<<"Audio preflight capture_frames="<<frames<<" playback_frames="<<played<<" peak="<<peak<<std::endl;
        return frames>10 && played>10 ? 0:1;
    }
    if (argc != 4 && argc != 6) return 2;
    const bool call = argc == 6 && std::string(argv[4]) == "--call";
    if (argc == 6 && !call) return 2;
    const std::int64_t requested = call ? std::stoll(argv[5]) : 0;
    const std::string surname = argv[3];
    if (surname.empty() || (call && requested <= 0)) return 2;
    using namespace tg3ds;
    app::AppController c(argv[1], argv[2]);
    c.initialize();
    const auto clock = [] { return platform::monotonic_time_microseconds() / 1000; };
    const auto started = clock();
    std::int64_t dialed = 0, active_since = 0, stopping = 0;
    bool did_dial = false, connected = false, resolved = false;
    auto previous = calls::CallPhase::Idle;
    int result = 1;
    while (clock() - started < 150000) {
        c.pump();
        const auto& model = c.model();
        if (!resolved && model.phase == AppPhase::Ready && !model.dialogs.empty()) {
            std::vector<std::size_t> matches;
            for (std::size_t i = 0; i < model.dialogs.size(); ++i) {
                const auto& d = model.dialogs[i];
                if (d.kind == DialogKind::Direct && d.title.find(surname) != std::string::npos) {
                    std::cout << "MATCH " << d.id << " " << d.title << std::endl;
                    matches.push_back(i);
                }
            }
            resolved = true;
            if (!call) {
                result = matches.size() == 1 ? 0 : 3;
                break;
            }
            if (matches.size() != 1 || model.dialogs[matches[0]].id != requested) {
                std::cout << "Recipient not uniquely verified; no call" << std::endl;
                break;
            }
            ui::UiAction action(ui::UiActionType::StartCall, matches[0]);
            action.account_id = model.account_id;
            action.dialog_id = requested;
            c.dispatch(action);
            did_dial = true;
            dialed = clock();
            std::cout << "DIAL one authorized attempt" << std::endl;
        }
        if (did_dial) {
            const auto& view = model.call;
            if (view.phase != previous) {
                std::cout << clock() - dialed << "ms " << calls::call_phase_label(view.phase)
                          << " | " << view.detail << std::endl;
                previous = view.phase;
            }
            if (view.phase == calls::CallPhase::Active && !active_since) {
                connected = true;
                active_since = clock();
            }
            if (!stopping &&
                (view.phase == calls::CallPhase::Failed || view.phase == calls::CallPhase::Ended ||
                 (!active_since && clock() - dialed > 45000) || (active_since && clock() - active_since > 60000))) {
                ui::UiAction action(ui::UiActionType::HangupCall);
                action.account_id = model.account_id;
                c.dispatch(action);
                stopping = clock();
                std::cout << "HANGUP; connected=" << connected << std::endl;
            }
            if (stopping && clock() - stopping > 2500) {
                result = connected ? 0 : 1;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    c.shutdown();
#if defined(TG3DS_READ_LEDGER_TRACE)
    auto& trace = platform::performance_detail::state();
    std::lock_guard<std::mutex> guard(trace.mutex);
    platform::performance_detail::write(trace.data, "call-performance.log",
                                        "call-performance.log.tmp", "call-performance.log.prev");
#endif
    std::cout << "END connected=" << connected << " result=" << result << std::endl;
    return result;
}
