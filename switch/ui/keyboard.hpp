// Sporegram — text entry through the console's own keyboard.
//
// The 3DS client draws its own QWERTY grid because it has to. A Switch has
// swkbd: a system applet with prediction, every language the console is set up
// for, and emoji. Drawing a keyboard here would be both more work and worse.
//
// swkbdShow blocks until the user accepts or cancels — it is an applet, and the
// calling thread stops dead behind it. That is not merely a paused frame loop:
// the MTProto connection needs servicing, and without it the link dies. A
// cloud password took 111 seconds to type once, and the session was gone by the
// time it was submitted — errno 114, network unreachable, on the very next
// request.
//
// So `keep_alive` runs on a background thread for as long as the keyboard is
// up. Upstream does the same thing for the 3DS's native keyboard, for the same
// reason.

#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace sporegram::ui::keyboard {

struct Prompt {
    const char* header = "";     // what is being asked for
    const char* guide = "";      // placeholder shown in the empty field
    std::string initial;         // pre-filled, e.g. an unsent draft
    bool password = false;       // masks the text and disables prediction
    std::uint32_t max_length = 1024;
};

// Returns false when the user cancels, leaving `text` untouched. `keep_alive`
// is called every few milliseconds on another thread while the keyboard is
// open, and never after show() returns.
bool show(const Prompt& prompt, std::string& text,
          const std::function<void()>& keep_alive = {});

}  // namespace sporegram::ui::keyboard
