#include <3ds.h>
#include <atomic>
#include <mutex>
#include <cassert>
#include <cstring>
#include <iostream>
#include "tg3ds/platform/native_keyboard.hpp"

namespace tg3ds::ui {
unsigned audio_stops=0;
void stop_audio_player() { ++audio_stops; }
struct TelegramUi { unsigned checkpoints=0; void checkpoint_draft() { ++checkpoints; } };
}
namespace tg3ds::app {
struct AppController {
    unsigned suspends=0;
    unsigned sleep_notes=0, wake_notes=0;
    bool can_compose=true;
    void suspend_for_sleep() { ++suspends; can_compose=false; }
    void note_apt_sleep(bool sleeping) {
        if(sleeping) ++sleep_notes; else ++wake_notes;
    }
};
}
namespace tg3ds::platform {
unsigned notice_stops=0;
void suspend_notifications() { ++notice_stops; }
}

// The test compiles the production hook, not a copy of its decision tree.
#include TG3DS_LIFECYCLE_HOOK_PATH

namespace {
LifecycleSignals* current=nullptr;
SwkbdButton next_button=SWKBD_BUTTON_RIGHT;
SwkbdResult next_result=SWKBD_D2_CLICK2;
bool sleep_in_applet=false;
bool invoke_applet=true;
std::string returned_text="message from native keyboard";
}

void swkbdInit(SwkbdState* state, SwkbdType, int buttons, int length) {
    state->buttons=buttons; state->max_length=length;
}
void swkbdSetInitialText(SwkbdState*, const char*) {}
void swkbdSetValidation(SwkbdState*, int, int, int) {}
void swkbdSetFeatures(SwkbdState*, int) {}
void swkbdSetPasswordMode(SwkbdState*, int) {}
void swkbdSetHintText(SwkbdState*, const char*) {}
void swkbdSetButton(SwkbdState*, SwkbdButton, const char*, bool) {}
SwkbdResult swkbdGetResult(SwkbdState* state) { return state->result; }
SwkbdButton swkbdInputText(SwkbdState* state, char* text, std::size_t capacity) {
    assert(tg3ds::platform::native_keyboard_active());
    assert(capacity>returned_text.size());
    assert(state->max_length==4096 && state->buttons==3);
    if(invoke_applet) {
        lifecycle_hook(APTHOOK_ONSUSPEND,current);
        assert(!current->paused && current->controller->can_compose);
        if(sleep_in_applet) {
            lifecycle_hook(APTHOOK_ONSLEEP,current);
            lifecycle_hook(APTHOOK_ONSLEEP,current);
            assert(current->paused && !current->controller->can_compose);
            lifecycle_hook(APTHOOK_ONWAKEUP,current);
        }
        lifecycle_hook(APTHOOK_ONRESTORE,current);
    }
    state->result=next_result;
    std::memcpy(text,returned_text.c_str(),returned_text.size()+1);
    return next_button;
}

int main() {
    using namespace tg3ds;
    ui::TelegramUi ui;
    app::AppController controller;
    LifecycleSignals signals;
    signals.ui=&ui; signals.controller=&controller; current=&signals;
    assert(platform::native_keyboard_enabled() && !platform::native_keyboard_active());
    auto result=platform::input_native_text(platform::KeyboardPurpose::Message,"draft");
    assert(result.available && result.accepted && result.send && result.text==returned_text);
    assert(!platform::native_keyboard_active() && controller.can_compose);
    assert(!signals.paused && !signals.resumed && controller.suspends==0);
    assert(ui.checkpoints==1 && ui::audio_stops==1 && platform::notice_stops==1);
    assert(controller.sleep_notes==0 && controller.wake_notes==0);

    next_button=SWKBD_BUTTON_MIDDLE;
    result=platform::input_native_text(platform::KeyboardPurpose::Message,"draft");
    assert(result.accepted && !result.send && controller.can_compose && !signals.resumed);
    next_button=SWKBD_BUTTON_LEFT;
    result=platform::input_native_text(platform::KeyboardPurpose::Message,"draft");
    assert(!result.accepted && !result.send && !platform::native_keyboard_active());

    // HOME first returns from SWKBD; the next aptMainLoop performs the real
    // HOME suspend with the applet flag already cleared.
    next_button=SWKBD_BUTTON_NONE; next_result=SWKBD_HOMEPRESSED;
    result=platform::input_native_text(platform::KeyboardPurpose::Message,"draft");
    assert(!result.accepted && controller.can_compose && !signals.resumed);
    lifecycle_hook(APTHOOK_ONSUSPEND,&signals);
    lifecycle_hook(APTHOOK_ONSUSPEND,&signals);
    assert(signals.paused && controller.suspends==1 && !controller.can_compose);
    lifecycle_hook(APTHOOK_ONRESTORE,&signals);
    assert(!signals.paused && signals.resumed.exchange(false));
    lifecycle_hook(APTHOOK_ONRESTORE,&signals);
    assert(!signals.resumed);
    assert(controller.sleep_notes==0 && controller.wake_notes==0);

    // A genuine sleep hook during a library applet must retain real wakeup.
    controller.can_compose=true;
    sleep_in_applet=true; next_button=SWKBD_BUTTON_RIGHT; next_result=SWKBD_D2_CLICK2;
    result=platform::input_native_text(platform::KeyboardPurpose::Message,"draft");
    assert(result.send && controller.suspends==2 && signals.resumed.exchange(false));
    assert(!signals.paused && !platform::native_keyboard_active());
    assert(controller.sleep_notes==2 && controller.wake_notes==1);

    // A second sleep before the frame consumes wake cancels the stale wake.
    lifecycle_hook(APTHOOK_ONSLEEP,&signals);
    lifecycle_hook(APTHOOK_ONWAKEUP,&signals);
    assert(signals.resumed && !signals.paused);
    lifecycle_hook(APTHOOK_ONSLEEP,&signals);
    assert(signals.paused && !signals.resumed && controller.suspends==4);
    lifecycle_hook(APTHOOK_ONWAKEUP,&signals);
    assert(!signals.paused && signals.resumed.exchange(false));
    assert(controller.sleep_notes==4 && controller.wake_notes==3);

    // Failure before the applet enters must not leave the active flag stuck.
    invoke_applet=false; next_button=SWKBD_BUTTON_NONE; next_result=SWKBD_OUTOFMEM;
    result=platform::input_native_text(platform::KeyboardPurpose::Message,"draft");
    assert(!result.available && !result.accepted && !platform::native_keyboard_active());
    next_result=SWKBD_INVALID_INPUT;
    result=platform::input_native_text(platform::KeyboardPurpose::Message,"draft");
    assert(!result.available && !platform::native_keyboard_active());
    std::cout<<"native keyboard: shipping APT hook, Send/Done/Cancel, HOME, actual sleep, failure cleanup passed\n";
}
