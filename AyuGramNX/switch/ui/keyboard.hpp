// AyuGram NX — text entry for single fields (cloud password, proxy fields).
//
// Sporegram used the console's keyboard applet (swkbd) here. AyuGram NX never
// opens the system keyboard: show() runs this client's own on-screen keyboard
// — the composer's grid with English, Russian, symbols, Chinese pinyin and
// Japanese rōmaji/kana-kanji input — as a modal loop.
//
// `keep_alive` is called every frame while the keyboard is up, so the MTProto
// connection is serviced however long the typing takes.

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
