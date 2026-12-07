#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/voice_recorder.hpp"
namespace tg3ds::ui {
void TelegramUi::prepare_call_audio() {
    stop_audio_player();
    if (voice_recording_open_) finish_voice_recording();
    // Text drafts and the current chat remain open underneath the call.
    native_send_pending_ = false;
}
void TelegramUi::handle_call_input(u32 down, const touchPosition& touch) {
    const bool incoming = model_.call.phase == calls::CallPhase::Incoming;
    const bool ended = !model_.call.active();
    if (down & KEY_TOUCH && touch.px >= 12 && touch.px < 308) {
        if (touch.py >= 92 && touch.py < 130 && !ended) down |= incoming ? KEY_A : KEY_X;
        if (touch.py >= 144 && touch.py < 182) down |= KEY_B;
    }
    UiAction action;
    action.account_id = model_.account_id;
    if (incoming && down & KEY_A) {
        prepare_call_audio();
        action.type = UiActionType::AcceptCall;
    } else if (!incoming && !ended && down & KEY_X)
        action.type = UiActionType::MuteCall;
    else if (down & KEY_B)
        action.type = ended ? UiActionType::CloseCall : UiActionType::HangupCall;
    else if (down & KEY_START) {
        action.type = UiActionType::Exit;
    }
    if (action.type != UiActionType::None) queue(std::move(action));
}
}  // namespace tg3ds::ui
