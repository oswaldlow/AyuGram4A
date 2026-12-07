#pragma once
#include <string>

namespace tg3ds::platform {
enum class KeyboardPurpose { Message, Search, Phone, Code, Password };
struct KeyboardResult {
    bool accepted = false;
    bool send = false;
    bool available = true;
    std::string text;
};
bool native_keyboard_enabled();
// True during the blocking library applet, including its synchronous APT hooks.
bool native_keyboard_active();
KeyboardResult input_native_text(KeyboardPurpose purpose,
                                 const std::string& initial);
}
