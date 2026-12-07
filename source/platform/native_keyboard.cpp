#include "tg3ds/platform/native_keyboard.hpp"
#include <vector>
#ifdef __3DS__
#include <3ds.h>
#endif

namespace tg3ds::platform {
namespace {
bool keyboard_active = false;
}

bool native_keyboard_active() { return keyboard_active; }

bool native_keyboard_enabled() {
#if defined(TG3DS_AUDIT_ACCEPTANCE)
    // Offline acceptance renders and exercises the shell without opening
    // the applet. input_native_text remains disabled in visual builds.
    return true;
#elif defined(__3DS__) && !defined(TG3DS_VISUAL_SMOKE)
    return true;
#else
    return false;
#endif
}

KeyboardResult input_native_text(KeyboardPurpose purpose,
                                 const std::string& initial) {
    KeyboardResult result;
#if defined(__3DS__) && !defined(TG3DS_VISUAL_SMOKE)
    const bool message = purpose == KeyboardPurpose::Message;
    const bool code = purpose == KeyboardPurpose::Code;
    SwkbdState keyboard;
    swkbdInit(&keyboard, code ? SWKBD_TYPE_NUMPAD : SWKBD_TYPE_NORMAL,
              message ? 3 : 2, message ? 4096 : 256);
    swkbdSetInitialText(&keyboard, initial.c_str());
    swkbdSetValidation(&keyboard, SWKBD_ANYTHING, 0, 0);
    swkbdSetFeatures(&keyboard, SWKBD_ALLOW_HOME | SWKBD_ALLOW_POWER |
        (message ? SWKBD_MULTILINE | SWKBD_PREDICTIVE_INPUT : 0));
    if (purpose == KeyboardPurpose::Password)
        swkbdSetPasswordMode(&keyboard, SWKBD_PASSWORD_HIDE);
    swkbdSetHintText(&keyboard, message ? "Write a message" :
        purpose == KeyboardPurpose::Search ? "Search" :
        purpose == KeyboardPurpose::Phone ? "Phone, including country code" :
        code ? "Telegram code" : "Two-step password");
    swkbdSetButton(&keyboard, SWKBD_BUTTON_LEFT, "Cancel", false);
    if (message) swkbdSetButton(&keyboard, SWKBD_BUTTON_MIDDLE, "Done", true);
    swkbdSetButton(&keyboard, SWKBD_BUTTON_RIGHT, message ? "Send" : "Done", true);
    std::vector<char> text(4096 * 4 + 1, 0);
    SwkbdButton button;
    {
        struct ActiveApplet {
            ActiveApplet() { keyboard_active = true; }
            ~ActiveApplet() { keyboard_active = false; }
        } active_applet;
        button = swkbdInputText(&keyboard, text.data(), text.size());
    }
    result.accepted = button == SWKBD_BUTTON_RIGHT ||
                      (message && button == SWKBD_BUTTON_MIDDLE);
    result.send = message && button == SWKBD_BUTTON_RIGHT;
    result.available = swkbdGetResult(&keyboard) != SWKBD_INVALID_INPUT &&
                       swkbdGetResult(&keyboard) != SWKBD_OUTOFMEM;
    if (result.accepted) result.text = text.data();
#else
    (void)purpose; (void)initial;
    result.available = false;
#endif
    return result;
}
}
