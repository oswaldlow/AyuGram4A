// Host-side controller probe against the paired account. It exercises the
// real AppController end to end: contacts, dialogs, history paging, a live
// send from a second session, and the update that the first session receives
// for it. Output is limited to phases, statuses, counts and message ids; no
// message text or contact name is ever printed.
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#include "tg3ds/app/controller.hpp"

namespace {

const char* phase_name(tg3ds::AppPhase phase) {
    switch (phase) {
        case tg3ds::AppPhase::Starting: return "Starting";
        case tg3ds::AppPhase::SessionUnavailable: return "SessionUnavailable";
        case tg3ds::AppPhase::NetworkUnavailable: return "NetworkUnavailable";
        case tg3ds::AppPhase::Connecting: return "Connecting";
        case tg3ds::AppPhase::Connected: return "Connected";
        case tg3ds::AppPhase::SyncingDialogs: return "SyncingDialogs";
        case tg3ds::AppPhase::Ready: return "Ready";
        case tg3ds::AppPhase::Error: return "Error";
    }
    return "?";
}

std::string describe(const tg3ds::AppModel& model) {
    int unread_total = 0;
    int previews = 0;
    for (const tg3ds::Dialog& dialog : model.dialogs) {
        unread_total += dialog.unread;
        if (!dialog.preview.empty()) ++previews;
    }
    std::string line = std::string(phase_name(model.phase)) + " | " + model.status +
                       " | " + model.detail + " | dialogs=" +
                       std::to_string(model.dialogs.size()) + " previews=" +
                       std::to_string(previews) + " unread=" +
                       std::to_string(unread_total) + " messages=" +
                       std::to_string(model.messages.size());
    if (model.chat_open) line += " open";
    if (model.history_loading) line += " loading";
    if (model.history_complete) line += " complete";
    if (model.can_compose) line += " compose";
    return line;
}

void print_ids(const tg3ds::AppModel& model) {
    std::cout << "    ids:";
    for (const tg3ds::Message& message : model.messages) {
        std::cout << ' ' << message.id << (message.outgoing ? "out" : "in")
                  << '(' << message.text.size() << "b";
        if (!message.attachment.empty()) std::cout << ",media";
        if (message.state != tg3ds::MessageState::Confirmed) std::cout << ",local";
        std::cout << ')';
    }
    std::cout << '\n';
}

struct Instance {
    std::string name;
    std::unique_ptr<tg3ds::app::AppController> controller;
    std::string last_line;

    void pump(long elapsed_ms) {
        controller->pump();
        const std::string line = describe(controller->model());
        if (line != last_line) {
            std::cout << elapsed_ms << "ms  [" << name << "] " << line << '\n';
            last_line = line;
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: probe-controller <session.tgs> <state-dir> [seconds] [--send]\n";
        return EXIT_FAILURE;
    }
    const std::string session_path = argv[1];
    const std::string state_dir = argv[2];
    const int seconds = argc > 3 ? std::atoi(argv[3]) : 45;
    const bool send_probe = argc > 4 && std::string(argv[4]) == "--send";

    Instance listener{"A", std::make_unique<tg3ds::app::AppController>(
                               session_path, state_dir + "/probe-a-state.tgs"), {}};
    listener.controller->initialize();
    std::unique_ptr<Instance> sender;

    enum class Step { Boot, Opened, Older, Listening, Done };
    Step step = Step::Boot;
    const auto started = std::chrono::steady_clock::now();
    std::size_t older_pages = 0;
    bool sender_opened = false;
    bool sent = false;
    std::size_t messages_before_send = 0;
    while (true) {
        const long elapsed_ms = static_cast<long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count());
        if (elapsed_ms > seconds * 1000L) {
            std::cout << "time budget reached at step " << static_cast<int>(step) << '\n';
            break;
        }
        listener.pump(elapsed_ms);
        if (sender) sender->pump(elapsed_ms);
        const tg3ds::AppModel& model = listener.controller->model();

        if (step == Step::Boot && model.phase == tg3ds::AppPhase::Ready &&
            !model.dialogs.empty() && !model.chat_open) {
            std::cout << "  -> [A] OpenDialog(Saved Messages)\n";
            listener.controller->dispatch({tg3ds::ui::UiActionType::OpenDialog, 0, {}});
            step = Step::Opened;
        } else if (step == Step::Opened && model.chat_open && !model.history_loading &&
                   model.phase != tg3ds::AppPhase::SyncingDialogs) {
            print_ids(model);
            if (model.phase == tg3ds::AppPhase::Error || model.history_complete ||
                model.messages.empty()) {
                step = Step::Listening;
            } else {
                std::cout << "  -> [A] LoadOlderMessages\n";
                listener.controller->dispatch({tg3ds::ui::UiActionType::LoadOlderMessages, 0, {}});
                step = Step::Older;
            }
        } else if (step == Step::Older && !model.history_loading &&
                   model.phase != tg3ds::AppPhase::SyncingDialogs) {
            print_ids(model);
            ++older_pages;
            if (model.phase == tg3ds::AppPhase::Error || model.history_complete ||
                older_pages >= 1) {
                step = Step::Listening;
            } else {
                std::cout << "  -> [A] LoadOlderMessages\n";
                listener.controller->dispatch({tg3ds::ui::UiActionType::LoadOlderMessages, 0, {}});
            }
        } else if (step == Step::Listening) {
            if (!send_probe) {
                // Stay connected so a message sent from another device shows
                // up as a live update in the log.
            } else if (!sender) {
                std::cout << "  -> starting sender session B\n";
                sender = std::make_unique<Instance>(Instance{
                    "B", std::make_unique<tg3ds::app::AppController>(
                             session_path, state_dir + "/probe-b-state.tgs"), {}});
                sender->controller->initialize();
            } else {
                const tg3ds::AppModel& b = sender->controller->model();
                if (!sender_opened && b.phase == tg3ds::AppPhase::Ready &&
                    !b.dialogs.empty() && !b.chat_open) {
                    std::cout << "  -> [B] OpenDialog(Saved Messages)\n";
                    sender->controller->dispatch({tg3ds::ui::UiActionType::OpenDialog, 0, {}});
                    sender_opened = true;
                } else if (sender_opened && !sent && b.can_compose) {
                    messages_before_send = model.messages.size();
                    const std::string marker =
                        "telegram-3ds probe marker " + std::to_string(elapsed_ms);
                    std::cout << "  -> [B] Compose(" << marker.size() << " bytes)\n";
                    sender->controller->dispatch({tg3ds::ui::UiActionType::Compose, 0, marker});
                    sent = true;
                } else if (sent && model.messages.size() > messages_before_send) {
                    std::cout << "  <- [A] received the live update: messages "
                              << messages_before_send << " -> " << model.messages.size() << '\n';
                    print_ids(model);
                    std::cout << "  [B] view: ";
                    print_ids(b);
                    step = Step::Done;
                }
            }
        } else if (step == Step::Done) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    if (sender) sender->controller->dispatch({tg3ds::ui::UiActionType::Exit, 0, {}});
    listener.controller->dispatch({tg3ds::ui::UiActionType::Exit, 0, {}});
    return step == Step::Done || !send_probe ? EXIT_SUCCESS : EXIT_FAILURE;
}
