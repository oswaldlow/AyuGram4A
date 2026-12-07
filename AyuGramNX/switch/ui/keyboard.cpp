// Sporegram — text entry through the console's own keyboard.

#include "keyboard.hpp"

#include <switch.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace sporegram::ui::keyboard {

bool show(const Prompt& prompt, std::string& text,
          const std::function<void()>& keep_alive) {
    SwkbdConfig config;
    if (R_FAILED(swkbdCreate(&config, 0))) return false;

    // The console's own password field — dots, an eye to reveal them, no
    // prediction and a blurred background — is a *preset*, not a flag bolted
    // onto the ordinary one. Setting `passwordFlag` over the default preset was
    // not enough: the default leaves the text draw type alone, and a
    // `stringLenMax` above 32 makes swkbd draw the boxed field instead of the
    // masked line. The password preset sets no length cap at all, which is why
    // this path does not either — the buffer below is the real ceiling.
    if (prompt.password) {
        swkbdConfigMakePresetPassword(&config);
    } else {
        swkbdConfigMakePresetDefault(&config);
    }

    // Both presets select SwkbdType_QWERTY, which libnx documents as "QWERTY
    // (and variants) keyboard only" — the globe key then cycles between Latin
    // layouts and nothing else, so Cyrillic, CJK and every other script are
    // simply unreachable. SwkbdType_All is the full set the console itself
    // offers, which is the point of using the system keyboard at all, and a
    // cloud password may well be written in a script that is not Latin.
    swkbdConfigSetType(&config, SwkbdType_All);

    swkbdConfigSetHeaderText(&config, prompt.header);
    swkbdConfigSetGuideText(&config, prompt.guide);
    if (!prompt.initial.empty()) {
        swkbdConfigSetInitialText(&config, prompt.initial.c_str());
    }
    if (!prompt.password) {
        swkbdConfigSetStringLenMax(&config, prompt.max_length);
    }

    // +1 for the terminator: swkbdShow writes a C string, not a counted one.
    std::vector<char> buffer(prompt.max_length + 1, '\0');

    // Keep the connection alive while the applet has the foreground. 50 ms is
    // far below any MTProto timeout and costs nothing next to a person typing.
    std::atomic<bool> keyboard_open{true};
    std::thread pump;
    if (keep_alive) {
        pump = std::thread([&] {
            while (keyboard_open.load(std::memory_order_acquire)) {
                keep_alive();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });
    }

    const Result result = swkbdShow(&config, buffer.data(), buffer.size());

    keyboard_open.store(false, std::memory_order_release);
    if (pump.joinable()) pump.join();
    swkbdClose(&config);

    if (R_FAILED(result)) return false;   // cancelled, or the applet refused
    text.assign(buffer.data());
    return true;
}

}  // namespace sporegram::ui::keyboard
