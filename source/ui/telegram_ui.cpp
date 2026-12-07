#include "tg3ds/platform/slow_trace.hpp"
#include "tg3ds/ui/format_editor_view.hpp"
#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/avatar_cache.hpp"

#include <citro2d.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <string>
#include <sys/stat.h>
#include <utility>

#include "tg3ds/ui/draft_store.hpp"
#include "tg3ds/platform/native_keyboard.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/ui/edit_entities.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/ui/message_tools_view.hpp"
#include "tg3ds/ui/media_view.hpp"
#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/attachment_view.hpp"
#include "tg3ds/ui/editor_view.hpp"
#include "tg3ds/ui/forward_picker_view.hpp"
#include "tg3ds/ui/inbox_view.hpp"
#include "tg3ds/ui/link_view.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/message_actions_view.hpp"
#include "tg3ds/ui/message_links.hpp"
#include "tg3ds/ui/qr_view.hpp"
#include "tg3ds/ui/peer_profile_view.hpp"
#include "tg3ds/ui/call_view.hpp"
#include "tg3ds/ui/reaction_picker_view.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/sticker_view.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include "tg3ds/ui/voice_recording_view.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr std::size_t kNoMessage = static_cast<std::size_t>(-1);
constexpr float kScrollStep = r::metric::bubble_line;
constexpr float kPageScroll = r::metric::bubble_line * 7.0f;
constexpr float kScrollEpsilon = 0.5f;

bool is_login_qr_phase(AppPhase phase) {
    return phase == AppPhase::AuthQrConfig ||
           phase == AppPhase::AuthQrLoading || phase == AppPhase::AuthQr ||
           phase == AppPhase::AuthQrExpired ||
           phase == AppPhase::AuthQrImporting;
}

bool is_auth_phase(AppPhase phase) {
    return phase == AppPhase::AuthConnecting ||
           is_login_qr_phase(phase) ||
           phase == AppPhase::AuthPhone ||
           phase == AppPhase::AuthSendingCode ||
           phase == AppPhase::AuthCode ||
           phase == AppPhase::AuthPasswordLoading ||
           phase == AppPhase::AuthPassword ||
           phase == AppPhase::AuthSigningIn;
}

bool is_auth_input_phase(AppPhase phase) {
    return phase == AppPhase::AuthPhone || phase == AppPhase::AuthCode ||
           phase == AppPhase::AuthPassword;
}

std::string auth_title(AppPhase phase) {
    switch (phase) {
        case AppPhase::AuthPhone: return "Phone number";
        case AppPhase::AuthCode: return "Telegram code";
        case AppPhase::AuthPassword: return "Two-step password";
        default: return "Telegram login";
    }
}

std::string auth_hint(AppPhase phase) {
    switch (phase) {
        case AppPhase::AuthPhone: return "Country code included";
        case AppPhase::AuthCode: return "Digits from Telegram";
        case AppPhase::AuthPassword: return "Your account password";
        default: return "Continue";
    }
}

KeyboardLayout likely_layout(const std::string& text) {
    for (const unsigned char byte : text) {
        if (byte == 0xD0U || byte == 0xD1U) return KeyboardLayout::Cyrillic;
    }
    return KeyboardLayout::Latin;
}

StickerPickerTab previous_sticker_tab(StickerPickerTab tab) {
    switch (tab) {
        case StickerPickerTab::Recent: return StickerPickerTab::CustomEmoji;
        case StickerPickerTab::Favorites: return StickerPickerTab::Recent;
        case StickerPickerTab::Packs: return StickerPickerTab::Favorites;
        case StickerPickerTab::CustomEmoji: return StickerPickerTab::Packs;
    }
    return StickerPickerTab::Recent;
}

StickerPickerTab next_sticker_tab(StickerPickerTab tab) {
    switch (tab) {
        case StickerPickerTab::Recent: return StickerPickerTab::Favorites;
        case StickerPickerTab::Favorites: return StickerPickerTab::Packs;
        case StickerPickerTab::Packs: return StickerPickerTab::CustomEmoji;
        case StickerPickerTab::CustomEmoji: return StickerPickerTab::Recent;
    }
    return StickerPickerTab::Recent;
}

}  // namespace

TelegramUi::TelegramUi(const AppModel& model, std::string draft_path,
                       std::string preferences_path)
    : model_(model),
      draft_path_(std::move(draft_path)),
      preferences_path_(std::move(preferences_path)),
      last_account_id_(model.account_id) {
    if (!draft_path_.empty() && model_.account_id != 0) {
        if (load_drafts(draft_path_, drafts_, model_.account_id))
            (void)save_drafts(draft_path_, drafts_, model_.account_id);
    }
    (void)load_recent_emoji(recent_emoji_path(model_.account_id), recent_emoji_);
    refresh_settings_local_stats();
    (void)load_preferences(preferences_path_, preferences_);
    r::set_light_theme(preferences_.theme == ThemePreference::Light);
    r::set_text_size(static_cast<std::uint32_t>(preferences_.text_size));
}

TelegramUi::~TelegramUi() {
    persist_recent_emoji();
    close_media_view();
    cancel_voice_recording_flow();
    discard_voice_preview();
}

void TelegramUi::pump() {
    pump_avatar_cache();
    if (!model_.call.visible()) process_native_keyboard();
    const auto now = platform::monotonic_time_microseconds();
    const auto now_us = static_cast<std::uint64_t>(now);
    // A finished call must not park the whole app on "Call ended": return to
    // the chat after a moment. Failures stay until the user reads them.
    if (model_.call.phase == calls::CallPhase::Ended) {
        if (!call_ended_since_us_) call_ended_since_us_ = now_us;
        else if (now_us - call_ended_since_us_ > 3000000) {
            call_ended_since_us_ = 0;
            UiAction close;
            close.account_id = model_.account_id;
            close.type = UiActionType::CloseCall;
            queue(std::move(close));
        }
    } else call_ended_since_us_ = 0;
    if (editor_mode_ == EditorMode::Message && editing_message_id_ == 0 && !voice_recording_open_) {
        if (draft_changed_us_ && now_us - draft_changed_us_ > 1500000) {
            draft_changed_us_ = 0;
            if (editor_.has_text()) store_draft(editor_dialog_id_, composer_snapshot(), false);
        }
        // Cloud drafts are rate limited: publish at most every five seconds.
        if (draft_cloud_pending_ && !draft_changed_us_ && now_us - draft_cloud_us_ > 5000000 &&
            editor_.has_text())
            store_draft(editor_dialog_id_, composer_snapshot(), true);
    }
    if (!voice_recording_open_) return;
    if (now >= recording_activity_us_) { publish_activity(2); recording_activity_us_ = now + 1000000; }
    std::string error;
    if (!pump_voice_recorder(error)) {
        voice_recording_open_ = false;
        publish_activity(0);
        voice_error_ = error.empty() ? "Recording stopped" : error;
        return;
    }
    if (voice_recorder_elapsed_ms() >= 600000U) {
        finish_voice_recording();
    }
}

void TelegramUi::reconcile_model() {
    reconcile_sponsored();
    reconcile_playing_message();
    // A logout the controller refused never sets logout_pending: close the
    // confirmation so the settings row can show why ("Message still sending").
    if (settings_confirmation_ == SettingsConfirmation::Logout && !model_.logout_pending &&
        model_.status != logout_request_status_ &&
        (model_.status.rfind("Could not log out", 0) == 0 ||
         model_.status.rfind("Message still sending", 0) == 0)) {
        settings_confirmation_ = SettingsConfirmation::None;
        settings_confirmation_choice_ = 0;
    }
    if (last_edit_serial_!=model_.confirmed_edit_serial) {
        last_edit_serial_=model_.confirmed_edit_serial;
        if (editing_message_id_==model_.edited_message_id && editor_.text()==editing_submitted_text_ && editor_.entities()==editing_submitted_entities_)
            close_composer(false);
    }
    refresh_custom_emoji_picker();
    if (last_account_id_ != 0 && model_.account_id != last_account_id_) {
        peer_profile_open_=false;
        cancel_voice_recording_flow();
        discard_voice_preview();
        if (editor_mode_ == EditorMode::Message) editor_.close();
        editor_mode_ = EditorMode::None;
        drafts_.clear();
        cloud_seen_keys_.clear();cloud_recovery_keys_.clear();cloud_choice_open_=false;
        persist_drafts();
        settings_open_ = false;
        settings_confirmation_ = SettingsConfirmation::None;
        close_media_view();
        media_viewer_open_ = false;
        media_viewer_message_id_ = 0;
        pending_media_open_id_ = 0;
        close_attachment_picker();
        close_sticker_picker();
        custom_emoji_picker_media_.clear();
        custom_emoji_picker_revision_ = static_cast<std::uint64_t>(-1);
        clear_reply();
        close_message_actions();
        editing_message_id_ = 0;
    }
    if (last_account_id_ == 0 && model_.account_id != 0 && !draft_path_.empty()) {
        if (load_drafts(draft_path_, drafts_, model_.account_id))
            (void)save_drafts(draft_path_, drafts_, model_.account_id);
    }
    if(last_account_id_ != model_.account_id) {
        layout_.spoilers.clear();layout_.quotes.clear();
        persist_recent_emoji();
        (void)load_recent_emoji(recent_emoji_path(model_.account_id),recent_emoji_);
        recent_emoji_dirty_=false;
    }
    last_account_id_ = model_.account_id;
    if (cloud_seen_serial_ != model_.cloud_draft_serial) {
        cloud_seen_serial_ = model_.cloud_draft_serial;
        bool changed = false;
        for (const auto& record : model_.cloud_drafts) {
            const auto key = draft_storage_key(record.dialog_id, record.topic_id);
            if (record.editing || (editor_mode_ == EditorMode::Message && key == editor_dialog_id_) ||
                record.conflict || !record.local.supported) continue;
            auto found = drafts_.find(key);
            if (cloud_seen_keys_.insert(key).second && found != drafts_.end() &&
                !same_draft(CloudDraftValue{found->second,record.local.no_webpage,true},record.local))
                cloud_recovery_keys_.insert(key);
            if (cloud_recovery_keys_.count(key)) continue; // Preserve a divergent SD checkpoint after restart.
            if (record.local.state.text.empty()) { changed = drafts_.erase(key) != 0 || changed; }
            else if (found == drafts_.end() || found->second.text != record.local.state.text ||
                     found->second.entities != record.local.state.entities ||
                     found->second.reply_to_message_id != record.local.state.reply_to_message_id) {
                drafts_[key] = record.local.state; changed = true;
            }
        }
        if (changed) persist_drafts();
    }
    if (cloud_choice_open_ && (!model_.chat_open || last_dialog_id_ != selected_dialog_id() ||
        last_topic_id_ != model_.active_topic_id)) cloud_choice_open_ = false;
    if (is_auth_phase(model_.phase)) {
        peer_profile_open_=false;
        cancel_voice_recording_flow();
        discard_voice_preview();
        settings_open_ = false;
        settings_confirmation_ = SettingsConfirmation::None;
        close_media_view();
        media_viewer_open_ = false;
        media_viewer_message_id_ = 0;
        pending_media_open_id_ = 0;
        close_attachment_picker();
        close_sticker_picker();
        close_message_actions();
        if (is_auth_input_phase(model_.phase)) {
            if (editor_mode_ != EditorMode::Auth ||
                last_auth_phase_ != model_.phase) {
                if (editor_mode_ == EditorMode::Message) close_composer(true);
                if (editor_mode_ == EditorMode::Search) {
                    editor_.close();
                    editor_mode_ = EditorMode::None;
                }
                DraftState draft;
                if (model_.phase == AppPhase::AuthPhone) {
                    draft.text = model_.auth_phone;
                    draft.cursor = utf8_codepoint_count(draft.text);
                }
                draft.layout = model_.phase == AppPhase::AuthPassword
                                    ? KeyboardLayout::Latin
                                    : KeyboardLayout::Symbols;
                editor_.open(draft);
                editor_mode_ = EditorMode::Auth;
                native_keyboard_requested_ = platform::native_keyboard_enabled() && !native_keyboard_failed_;
                last_auth_phase_ = model_.phase;
            }
        } else if (editor_mode_ == EditorMode::Auth) {
            editor_.close();
            editor_mode_ = EditorMode::None;
            last_auth_phase_ = model_.phase;
        }
        editing_message_id_ = 0;
        return;
    }
    if (editor_mode_ == EditorMode::Auth) {
        editor_.close();
        editor_mode_ = EditorMode::None;
    }
    last_auth_phase_ = AppPhase::Starting;
    if (!model_.chat_open) {
        peer_profile_open_=false;message_search_open_=false;return_message_id_=0;return_to_search_=false;
        if(editor_mode_==EditorMode::MessageSearch){editor_.close();editor_mode_=EditorMode::None;}
        cancel_voice_recording_flow();
        discard_voice_preview();
        if (last_chat_open_) {
            if (editor_mode_ == EditorMode::Message) close_composer(true);
            recovery_open_ = false;
        }
        close_media_view();
        media_viewer_open_ = false;
        media_viewer_message_id_ = 0;
        pending_media_open_id_ = 0;
        close_attachment_picker();
        close_sticker_picker();
        clear_reply();
        close_message_actions();
        editing_message_id_ = 0;
        last_chat_open_ = false;
        last_topic_id_ = 0;
        last_message_count_ = 0;
        focused_message_id_ = 0;
        last_message_id_ = 0;
        conversation_scroll_ = 0.0f;
        focused_content_offset_ = 0.0f;
        follow_latest_ = true;
        unseen_below_ = 0;
        layout_.clear();
        return;
    }

    const bool changed_dialog =
        !last_chat_open_ || last_dialog_id_ != selected_dialog_id() ||
        last_topic_id_ != model_.active_topic_id;
    const std::size_t count = model_.messages.size();
    const std::size_t previous_focused_message = focused_message_;
    const float previous_focused_offset = focused_content_offset_;
    const bool was_following_latest = follow_latest_;
    if (changed_dialog) {
        sponsored_scroll_open_ = false;
        peer_profile_open_=false;message_search_open_=false;return_message_id_=0;return_to_search_=false;
        if(editor_mode_==EditorMode::MessageSearch){editor_.close();editor_mode_=EditorMode::None;}
        close_media_view();
        cancel_voice_recording_flow();
        discard_voice_preview();
        stop_audio_player();
        voice_error_.clear();
        recovery_open_ = false;
        media_viewer_open_ = false;
        media_viewer_message_id_ = 0;
        pending_media_open_id_ = 0;
        close_attachment_picker();
        close_sticker_picker();
        if (editor_mode_ == EditorMode::Message) close_composer(true);
        clear_reply();
        close_message_actions();
        editing_message_id_ = 0;
        if (editor_mode_ == EditorMode::Search) {
            editor_.close();
            editor_mode_ = EditorMode::None;
        }
        layout_.clear();
    }

    if (count == 0) {
        focused_message_ = 0;
        focused_message_id_ = 0;
        unseen_below_ = 0;
        conversation_scroll_ = 0.0f;
        focused_content_offset_ = 0.0f;
        follow_latest_ = true;
    } else if (changed_dialog) {
        focused_message_ = sponsored_scroll_open_ ? count - 1 : latest_regular_message(model_.messages);
        unseen_below_ = 0;
        conversation_scroll_ = 0.0f;
        focused_content_offset_ = 0.0f;
        follow_latest_ = true;
        // Telegram opens a chat at the first unread message under an
        // "Unread messages" divider instead of at the newest one. The count
        // covers the last N incoming messages; the divider stays for this visit.
        layout_.set_unread_divider(0);
        const int unread = model_.selected_dialog < model_.dialogs.size()
                               ? model_.dialogs[model_.selected_dialog].unread
                               : 0;
        if (unread > 0 && model_.active_topic_id == 0) {
            int remaining = unread;
            std::size_t first_unread = kNoMessage;
            for (std::size_t i = count; i-- > 0;) {
                const Message& m = model_.messages[i];
                if (m.outgoing || m.id <= 0) continue;
                first_unread = i;
                if (--remaining == 0) break;
            }
            if (first_unread != kNoMessage && first_unread + 1 < count) {
                layout_.set_unread_divider(model_.messages[first_unread].id);
                focused_message_ = first_unread;
                follow_latest_ = false;
                // Scroll so the divider (and a date row above it) is at the top.
                const ConversationMetrics& metrics = measure_conversation(model_, layout_);
                if (first_unread < metrics.offsets.size())
                    conversation_scroll_ = std::max(0.0f, metrics.offsets[first_unread] - 42.0f);
            }
        }
    } else if (count != last_message_count_ || focused_message_ >= count ||
               model_.messages[focused_message_].id != focused_message_id_) {
        // The history changed under the cursor: a page was prepended, a
        // send was confirmed, or a refresh landed. A viewport following the
        // newest message stays at the bottom; a reader in older history keeps
        // its message anchor instead of jumping.
        const bool was_at_end = last_message_count_ == 0 ||
                                was_following_latest;
        std::size_t next = kNoMessage;
        if (!was_at_end && focused_message_id_ != 0) {
            for (std::size_t i = 0; i < count; ++i) {
                if (model_.messages[i].id == focused_message_id_) {
                    next = i;
                    break;
                }
            }
        }
        if (next != kNoMessage) {
            focused_message_ = next;
            const std::size_t prepended =
                next > previous_focused_message
                    ? next - previous_focused_message
                    : 0;
            // Compensate for content inserted above the anchor. The next
            // metrics pass sees the new document, so the same message stays
            // at the same screen position.
            if (!was_following_latest && prepended > 0) {
                const ConversationMetrics& metrics =
                    measure_conversation(model_, layout_);
                if (next < metrics.offsets.size()) {
                    conversation_scroll_ +=
                        metrics.offsets[next] - previous_focused_offset;
                }
            }
            // Messages appended below the reader stay out of the way and are
            // announced instead; older pages prepended above do not count.
            if (count > last_message_count_) {
                // Sponsored cards remain at the tail when a real post arrives
                // immediately before them. Compare server IDs rather than
                // counting the last N vector entries (which may all be ads).
                std::size_t incoming = 0;
                for (const auto& message : model_.messages)
                    if (!message.outgoing && !message.sponsored && message.id > last_message_id_)
                        ++incoming;
                unseen_below_ += incoming;
            }
        } else if (was_at_end) {
            focused_message_ = sponsored_scroll_open_ ? count - 1 : latest_regular_message(model_.messages);
        } else {
            focused_message_ = std::min(focused_message_, count - 1);
        }
        if (recovery_open_ && !selected_message_actionable()) {
            recovery_open_ = false;
        }
    }
    if (count > 0) {
        focused_message_id_ = model_.messages[focused_message_].id;
        const ConversationMetrics& metrics =
            measure_conversation(model_, layout_);
        const float max_scroll =
            std::max(0.0f, metrics.total - metrics.viewport);
        if (follow_latest_) {
            conversation_scroll_ = sponsored_scroll_open_ ? max_scroll : latest_regular_scroll(model_.messages, metrics);
            unseen_below_ = 0;
        } else {
            conversation_scroll_ =
                std::clamp(conversation_scroll_, 0.0f, max_scroll);
        }
        if (focused_message_ < metrics.offsets.size()) {
            focused_content_offset_ = metrics.offsets[focused_message_];
        }
    }
    apply_history_navigation();
    last_message_id_ = 0;
    for (auto it = model_.messages.rbegin(); it != model_.messages.rend(); ++it)
        if (!it->sponsored && it->id > 0) { last_message_id_ = it->id; break; }

    const auto* currently_viewed = media_viewer_message();
    if (media_viewer_open_ && (currently_viewed == nullptr ||
        currently_viewed->media.ttl_seconds != 0 ||
        (currently_viewed->media.spoiler && (!media_viewer_spoiler_authorized_ ||
         currently_viewed->media.id != media_viewer_authorized_media_id_)))) {
        close_media_view();
        media_viewer_open_ = false;
        media_viewer_message_id_ = 0;
    }
    if (pending_media_open_id_ != 0) {
        const auto pending = std::find_if(
            model_.messages.begin(), model_.messages.end(),
            [this](const Message& message) {
                return message.id == pending_media_open_id_;
            });
        if (pending == model_.messages.end() ||
            pending->media.ttl_seconds != 0 ||
            (pending->media.spoiler && (!pending_media_spoiler_authorized_ ||
             pending->media.id != pending_media_authorized_media_id_)) ||
            pending->media.transfer_state == MediaTransferState::Failed) {
            pending_media_open_id_ = 0;
        } else if (pending->media.transfer_state == MediaTransferState::Ready &&
                   media_file_available(pending->media.local_path)) {
            media_viewer_open_ = true;
            media_viewer_message_id_ = pending->id;
            media_viewer_spoiler_authorized_ = pending_media_spoiler_authorized_;
            media_viewer_authorized_media_id_ = pending->media.id;
            photo_viewport_.reset();
            photo_viewport_.set_image_size(pending->media.width, pending->media.height);
            photo_dragging_ = false;
            pending_media_open_id_ = 0;
        }
    }

    last_chat_open_ = true;
    last_dialog_id_ = selected_dialog_id();
    last_topic_id_ = model_.active_topic_id;
    last_message_count_ = count;
    if (reaction_picker_open_ && !selected_message_reactable()) {
        close_message_actions();
    } else if (link_viewer_open_) {
        if (!selected_message()) close_message_actions();
    } else if (message_actions_open_ && message_action_count(message_actions())==0) {
        close_message_actions();
    } else if (forward_picker_open_) {
        const Message* source = selected_message();
        if (source == nullptr ||
            forward_source_dialog_index_ != model_.selected_dialog ||
            source->id != forward_source_message_id_ ||
            forward_targets().empty()) {
            close_message_actions();
        }
    }
}

bool TelegramUi::repeated(u32 down, u32 held, u32 mask) {
    const std::uint64_t now = osGetTime();
    if (down & mask) {
        repeat_mask_ = mask;
        next_repeat_ms_ = now + 280;
        return true;
    }
    if ((held & mask) && repeat_mask_ == mask && now >= next_repeat_ms_) {
        next_repeat_ms_ = now + 95;
        return true;
    }
    if (!(held & mask) && repeat_mask_ == mask) repeat_mask_ = 0;
    return false;
}

void TelegramUi::handle_input(u32 down, u32 held, const touchPosition& touch) {
    const bool composing = editor_mode_ == EditorMode::Message;
    const auto before = composing ? editor_.text() : std::string{};
    handle_input_impl(down, held, touch);
    if (editor_mode_ == EditorMode::Message && !voice_recording_open_ &&
        editor_.text() != before) {
        publish_activity(1);
        // Typed text is checkpointed after a short pause (see pump), so a
        // crash or battery pull no longer loses the message being written.
        draft_changed_us_ = static_cast<std::uint64_t>(platform::monotonic_time_microseconds());
    }
    else if (composing && (editor_mode_ != EditorMode::Message || attachment_picker_open_ ||
             sticker_picker_open_ || voice_preview_open_)) publish_activity(0);
}

UiAction TelegramUi::activity_action(int kind) const {
    UiAction a{UiActionType::UserActivity}; a.value = kind;
    a.account_id = model_.account_id; a.dialog_index = model_.selected_dialog;
    if (a.dialog_index < model_.dialogs.size()) a.dialog_id = model_.dialogs[a.dialog_index].id;
    a.topic_id = model_.active_topic_id; return a;
}
void TelegramUi::publish_activity(int kind) {
    const auto a = activity_action(kind);
    if (activity_sink_) activity_sink_(a);
}
void TelegramUi::report_playback(const Message& message) {
    if (message.outgoing || message.id <= 0 || message.media.kind != MediaKind::Voice ||
        !audio_player_is_playing(message.media.local_path)) return;
    auto a = activity_action(0); a.type = UiActionType::ReadMediaContents;
    a.value = message.id; a.path = message.media.local_path; queue(std::move(a));
}
platform::KeyboardResult TelegramUi::native_text(platform::KeyboardPurpose purpose,
                                                const std::string& initial, bool typing) {
    const auto a = activity_action(typing ? 1 : 0);
    if (keyboard_service_) keyboard_service_(true, a);
    const auto result = platform::input_native_text(purpose, initial);
    if (keyboard_service_) keyboard_service_(false, a);
    return result;
}

void TelegramUi::handle_input_impl(u32 down, u32 held,
                              const touchPosition& raw_touch) {
    auto touch=raw_touch;
    if (down != 0) native_send_pending_ = false;
    reconcile_model();
    if (model_.call.visible()) { handle_call_input(down,touch); return; }
    if (cloud_choice_open_) {
        if (down & KEY_START) { cloud_choice_open_=false;exit_requested_=true;queue({UiActionType::Exit});return; }
        const auto* record = current_cloud_draft();
        if (!record || down & KEY_B) { cloud_choice_open_ = false; return; }
        if (record->revision != cloud_choice_revision_) {
            cloud_choice_revision_ = record->revision; cloud_choice_ = 0;
            return; // The version changed while the user was reviewing it.
        }
        if (record->remote.supported && (down & (KEY_DUP | KEY_DDOWN))) cloud_choice_ = 1 - cloud_choice_;
        bool accept = (down & KEY_A) != 0;
        if (down & KEY_TOUCH && touch.px >= 12 && touch.px < 308) {
            if (touch.py >= 96 && touch.py < 136) { cloud_choice_ = 0; accept = true; }
            if (touch.py >= 144 && touch.py < 184 && record->remote.supported) { cloud_choice_ = 1; accept = true; }
        }
        if (accept) {
            if (!record->remote.supported) cloud_choice_ = 0;
            if (record->remote.supported) {
                UiAction action{UiActionType::ResolveDraft};
                action.account_id=model_.account_id;action.dialog_id=record->dialog_id;action.topic_id=record->topic_id;
                action.draft_revision=record->revision;action.value=static_cast<int>(cloud_choice_);queue(std::move(action));
                drafts_[draft_storage_key(record->dialog_id,record->topic_id)]=cloud_choice_?record->remote.state:record->local.state;
            }
            if(!record->remote.supported && record->local.supported)
                drafts_[draft_storage_key(record->dialog_id,record->topic_id)]=record->local.state;
            cloud_choice_open_=false;cloud_choice_bypass_=true;open_composer();cloud_choice_bypass_=false;
        }
        return;
    }
    if (sponsored_panel_ != SponsoredPanel::None && !(down & KEY_START)) {
        handle_sponsored_input(down, held, touch); return;
    }
    if(handle_touch_scroll(down,held,touch))return;
    if (down & KEY_START) {
        exit_requested_ = true;
        cancel_voice_recording_flow();
        discard_voice_preview();
        if (editor_mode_ == EditorMode::Message) close_composer(true);
        queue({UiActionType::Exit, 0, {}});
        return;
    }

    if (voice_recording_open_ || voice_preview_open_) {
        handle_voice_input(down, touch);
        return;
    }

    // L/R are real emoji-picker navigation while a composer is open.  Debug
    // must never steal that input just because the two shoulders overlap for
    // a frame.
    const bool debug_chord = editor_mode_ == EditorMode::None &&
                             (held & KEY_L) && (held & KEY_R);
    if (debug_chord && !debug_chord_latched_) {
        debug_open_ = !debug_open_;
        debug_chord_latched_ = true;
        return;
    }
    if (!debug_chord) debug_chord_latched_ = false;
    if (debug_open_) {
        if (down & KEY_B) debug_open_ = false;
        return;
    }

    if (media_viewer_open_) {
        handle_media_viewer_input(down, held, touch);
        return;
    }

    if (attachment_picker_open_) {
        handle_attachment_input(down, held, touch);
        return;
    }

    if (sticker_picker_open_) {
        handle_sticker_input(down, held, touch);
        return;
    }

    if (model_.phase == AppPhase::SessionRevoked &&
        !model_.cached_read_only) {
        handle_session_revoked_input(down, touch);
        return;
    }

    if (is_login_qr_phase(model_.phase)) {
        handle_login_qr_input(down, touch);
        return;
    }

    if(peer_profile_open_){handle_peer_profile_input(down,held,touch);}
    else if (message_search_open_) {
        handle_message_search_input(down,held,touch);
    } else if (settings_open_) {
        handle_settings_input(down, held, touch);
    } else if (editor_mode_ != EditorMode::None) {
        if (editor_mode_ == EditorMode::Auth)
            handle_auth_editor_input(down, held, touch);
        else
            handle_editor_input(down, held, touch);
    } else if (link_viewer_open_) {
        handle_link_viewer_input(down, held, touch);
    } else if (message_details_open_) {
        handle_message_details_input(down,held,touch);
    } else if (reaction_picker_open_) {
        handle_reaction_picker_input(down, held, touch);
    } else if (forward_picker_open_) {
        handle_forward_picker_input(down, held, touch);
    } else if (message_actions_open_) {
        handle_message_actions_input(down, held, touch);
    } else if (recovery_open_) {
        handle_recovery_input(down, held, touch);
    } else if (model_.chat_open) {
        handle_history_input(down, held, touch);
    } else if (model_.forum_open) {
        handle_forum_input(down, held, touch);
    } else {
        handle_dialog_input(down, held, touch);
    }
}

void TelegramUi::handle_session_revoked_input(
    u32 down, const touchPosition& touch) {
    if (down & KEY_A) {
        queue({UiActionType::StartLogin, 0, {}});
        return;
    }
    if ((down & KEY_B) && !model_.dialogs.empty()) {
        queue({UiActionType::ReadCachedChats, 0, {}});
        return;
    }
    if (!(down & KEY_TOUCH)) return;
    if (touch.py >= 101 && touch.py < 141) {
        queue({UiActionType::StartLogin, 0, {}});
    } else if (touch.py >= 151 && touch.py < 191 &&
               !model_.dialogs.empty()) {
        queue({UiActionType::ReadCachedChats, 0, {}});
    }
}

void TelegramUi::handle_login_qr_input(u32 down,
                                        const touchPosition& touch) {
    if (down & KEY_B) {
        queue({UiActionType::CancelLogin, 0, {}});
        return;
    }
    const bool waiting = model_.phase == AppPhase::AuthQrConfig ||
                         model_.phase == AppPhase::AuthQrLoading ||
                         model_.phase == AppPhase::AuthQrImporting;
    if (waiting) return;
    if (down & KEY_X) {
        queue({UiActionType::UsePhoneLogin, 0, {}});
        return;
    }
    if (model_.phase == AppPhase::AuthQrExpired &&
        (down & (KEY_A | KEY_Y))) {
        queue({UiActionType::RefreshLoginQr, 0, {}});
        return;
    }
    if (!(down & KEY_TOUCH)) return;
    if (model_.phase == AppPhase::AuthQrExpired && touch.py >= 126 &&
        touch.py < 162) {
        queue({UiActionType::RefreshLoginQr, 0, {}});
    } else if (touch.py >= 168 && touch.py < 204) {
        queue({UiActionType::UsePhoneLogin, 0, {}});
    }
}

void TelegramUi::handle_auth_editor_input(u32 down, u32 held,
                                           const touchPosition& touch) {
    if (platform::native_keyboard_enabled() && !native_keyboard_failed_ &&
        ((down & KEY_A) || ((down & KEY_TOUCH) && touch.py < 207))) {
        native_keyboard_requested_ = true; return;
    }
    if (down & KEY_B) {
        editor_.close();
        editor_mode_ = EditorMode::None;
        queue({UiActionType::CancelLogin, 0, {}});
    } else if (down & KEY_Y) {
        queue({UiActionType::SubmitLogin, 0, editor_.text()});
    } else if (down & KEY_X) {
        if (model_.phase == AppPhase::AuthPassword)
            editor_.cycle_password_layout();
        else
            editor_.cycle_layout();
    } else if ((down & KEY_SELECT) &&
               (editor_.layout() == KeyboardLayout::Latin ||
                editor_.layout() == KeyboardLayout::Cyrillic)) {
        editor_.toggle_case();
    } else if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        editor_.move_focus(-1, 0);
    } else if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        editor_.move_focus(1, 0);
    } else if (repeated(down, held, KEY_LEFT | KEY_CPAD_LEFT)) {
        editor_.move_focus(0, -1);
    } else if (repeated(down, held, KEY_RIGHT | KEY_CPAD_RIGHT)) {
        editor_.move_focus(0, 1);
    } else if (down & KEY_A) {
        (void)editor_.activate_focused();
    } else if (down & KEY_TOUCH) {
        handle_editor_touch(touch);
    }
}

void TelegramUi::open_format_editor() {
    if(editor_mode_!=EditorMode::Message||submission_waiting_)return;
    native_keyboard_requested_=native_send_pending_=false;
    format_open_=true;format_styles_=format_dragging_=false;format_choice_=0;format_status_.clear();
    editor_.select_range(0,editor_.character_count());format_first_=0;
}
void TelegramUi::accept_format_link() {
    const auto& url=format_link_editor_.text();
    if(url.empty()||url.find_first_of(" \n\r\t")!=std::string::npos||url.find(':')==std::string::npos || url.find_first_not_of('/',url.find(':')+1)==std::string::npos) {
        format_status_="Enter a complete link address";return;
    }
    const auto before=editor_.snapshot();const auto start=editor_.selection_start(),end=editor_.selection_end();
    // Editing an existing URL updates the target rather than toggling it off.
    if(editor_.selection_has_format(MessageEntityKind::TextUrl))editor_.apply_format(MessageEntityKind::TextUrl,url);
    if(editor_.apply_format(MessageEntityKind::TextUrl,url)) {
        format_link_open_=false;format_status_="Link applied";checkpoint_draft();
    } else {editor_.open(before);editor_.select_range(start,end);format_status_="Select text; the link could not be applied";}
}
void TelegramUi::apply_format_choice() {
    format_status_.clear();
    if(format_choice_==11){editor_.select_range(0,editor_.character_count());format_first_=0;format_styles_=false;return;}
    if(editor_.selection_start()==editor_.selection_end()){format_status_="Select text first";return;}
    if(format_choice_==9) {
        DraftState d;d.text="https://";
        {
            // Prefill the link under the selection, not the first link in the draft.
            const auto at=editor_.utf16_position(editor_.selection_start());
            const DraftEntity* chosen=nullptr;
            for(const auto& e:editor_.entities())if(e.kind==MessageEntityKind::TextUrl){
                if(!chosen)chosen=&e;
                if(at>=e.offset&&at<e.offset+e.length){chosen=&e;break;}
            }
            if(chosen)d.text=chosen->alt;
        }
        d.cursor=utf8_codepoint_count(d.text);format_link_editor_.open(d);format_link_open_=true;
        format_link_requested_=platform::native_keyboard_enabled()&&!native_keyboard_failed_;return;
    }
    const bool ok=format_choice_==10?editor_.clear_format():
        editor_.apply_format(format_choice_kind(format_choice_),{},format_choice_==8);
    format_status_=ok?"Formatting updated":"Could not apply: selection or style limit";
    if(ok)checkpoint_draft();
}
void TelegramUi::handle_format_input(u32 down,u32 held,const touchPosition& touch) {
    if(format_link_open_) {
        if(down&KEY_B){format_link_open_=format_link_requested_=false;return;}
        if(down&KEY_Y){accept_format_link();return;}
        if(down&KEY_X)format_link_editor_.cycle_layout();
        else if(down&KEY_L)format_link_editor_.move_cursor(-1);
        else if(down&KEY_R)format_link_editor_.move_cursor(1);
        else if(repeated(down,held,KEY_DUP))format_link_editor_.move_focus(-1,0);
        else if(repeated(down,held,KEY_DDOWN))format_link_editor_.move_focus(1,0);
        else if(repeated(down,held,KEY_DLEFT))format_link_editor_.move_focus(0,-1);
        else if(repeated(down,held,KEY_DRIGHT))format_link_editor_.move_focus(0,1);
        else if(down&KEY_A)format_link_editor_.activate_focused();
        else if(down&KEY_TOUCH) {
            if(touch.py>=207) {if(touch.px>=160)accept_format_link();else format_link_open_=false;}
            else {std::size_t row=0,col=0;if(keyboard_hit(format_link_editor_,false,touch.px,touch.py,row,col)) {
                format_link_editor_.set_focus(row,col);format_link_editor_.activate_focused();
            }}
        }
        return;
    }
    if(down&(KEY_B|KEY_Y)) {format_open_=format_dragging_=false;editor_.select_range(editor_.cursor(),editor_.cursor());checkpoint_draft();return;}
    if(down&KEY_X){editor_.select_range(0,editor_.character_count());format_first_=0;return;}
    if(down&KEY_SELECT){format_styles_=!format_styles_;return;}
    if(down&KEY_A) {
        if(format_styles_)apply_format_choice();
        else editor_.select_range(editor_.cursor(),editor_.cursor());
        return;
    }
    int delta=0;
    if(repeated(down,held,KEY_DLEFT|KEY_CPAD_LEFT))delta=-1;
    else if(repeated(down,held,KEY_DRIGHT|KEY_CPAD_RIGHT))delta=1;
    else if(repeated(down,held,KEY_DUP|KEY_CPAD_UP))delta=format_styles_?-3:-12;
    else if(repeated(down,held,KEY_DDOWN|KEY_CPAD_DOWN))delta=format_styles_?3:12;
    if(delta) {
        if(format_styles_)format_choice_=std::clamp<int>(static_cast<int>(format_choice_)+delta,0,11);
        else {for(int i=0;i<std::abs(delta);++i)editor_.move_selection(delta<0?-1:1,true);format_first_=format_page_start(editor_);}
        return;
    }
    if(down&KEY_TOUCH) {
        if(touch.py>=28&&touch.py<104) {
            format_anchor_=format_text_hit(editor_,touch.px,touch.py,format_first_);editor_.select_range(format_anchor_,format_anchor_);
            format_dragging_=true;format_styles_=false;
        } else {
            format_choice_=format_choice_hit(touch.px,touch.py);
            if(format_choice_<kFormatChoices){format_styles_=true;apply_format_choice();}
            else format_choice_=0;
        }
    } else if(format_dragging_&&(held&KEY_TOUCH)) {
        if((touch.py<28||touch.py>=104)&&repeated(down,held,KEY_TOUCH)) {
            if(touch.py<28&&format_first_>0)--format_first_;
            else if(touch.py>=104)++format_first_;
        }
        editor_.select_range(format_anchor_,format_text_hit(editor_,touch.px,touch.py,format_first_));
    } else if(!(held&KEY_TOUCH))format_dragging_=false;
}

void TelegramUi::handle_editor_input(u32 down, u32 held,
                                     const touchPosition& touch) {
    if(editor_mode_==EditorMode::Message && format_open_) {handle_format_input(down,held,touch);return;}
    if(editor_mode_==EditorMode::Message && (down&KEY_R) && !editor_.emoji_picker_active() &&
       ((platform::native_keyboard_enabled()&&!native_keyboard_failed_)||(held&KEY_L))) {open_format_editor();return;}
    if(editor_mode_==EditorMode::Message && (down&KEY_TOUCH) && touch.py<13 && touch.px>=230) {
        open_format_editor();return;
    }

    if (editor_mode_ == EditorMode::Search) {
        if (down & KEY_B) close_search();
        else if (down & KEY_X) {
            if (platform::native_keyboard_enabled() && !native_keyboard_failed_)
                native_keyboard_requested_ = true;
            else editor_.cycle_layout();
        } else if (down & KEY_SELECT) {
            editor_.clear();
            publish_search();
        } else if (down & KEY_A) {
            if (!model_.dialogs.empty()) {
                // The filter stays applied; only the keyboard goes away.
                editor_.close();
                editor_mode_ = EditorMode::None;
                queue({UiActionType::OpenDialog, 0, {}});
            }
        } else if (down & KEY_L) {
            queue({UiActionType::SelectPagePrevious, 0, {}});
        } else if (down & KEY_R) {
            queue({UiActionType::SelectPageNext, 0, {}});
        } else if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
            queue({UiActionType::SelectPrevious, 0, {}});
        } else if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
            queue({UiActionType::SelectNext, 0, {}});
        } else if (down & KEY_TOUCH) {
            handle_editor_touch(touch);
        }
        return;
    }

    if (platform::native_keyboard_enabled() && !native_keyboard_failed_ &&
        !editor_.emoji_picker_active()) {
        if (down & KEY_B) close_composer(true);
        else if (down & KEY_Y) send_composer();
        else if (down & KEY_SELECT) open_attachment_picker();
        else if (down & KEY_X) {
            while (!editor_.emoji_picker_active()) editor_.cycle_layout();
        } else if (down & KEY_A) native_keyboard_requested_ = true;
        else if (down & KEY_TOUCH) {
            if (touch.py >= 207) {
                if (touch.px < 160) close_composer(true); else send_composer();
            } else if (touch.py >= 171 && touch.py < 202 && touch.px >= 6 && touch.px < 314) {
                const std::size_t index=(touch.px-6)/39;
                if((touch.px-6)%39<35 && index<recent_emoji_.size()) {
                    const std::string emoji=recent_emoji_[index];
                    if(editor_.insert(emoji)) recent_emoji_dirty_|=remember_emoji(recent_emoji_,emoji);
                }
            } else if (touch.py >=124 && touch.py <154) {
                if(touch.px<160) open_attachment_picker();
                else while(!editor_.emoji_picker_active()) editor_.cycle_layout();
            } else if(touch.py>=80&&touch.py<118&&touch.px>=160) open_format_editor();
            else if(touch.py<118) native_keyboard_requested_=true;
        }
        return;
    }
    if ((down & KEY_B) && editor_.emoji_picker_active() && platform::native_keyboard_enabled() &&
        !native_keyboard_failed_) {
        // The native-keyboard panel labels this button "B Back": leave the
        // emoji picker instead of discarding the whole composer.
        while (editor_.emoji_picker_active()) editor_.cycle_layout();
        return;
    }
    if (down & KEY_B) close_composer(true);
    else if (down & KEY_Y) send_composer();
    else if (down & KEY_SELECT) {
        if (editor_.emoji_picker_active())
            (void)editor_.cycle_emoji_page(1);
        else
            open_attachment_picker();
    }
    else if (down & KEY_X) editor_.cycle_layout();
    else if (editor_.emoji_picker_active() && (down & KEY_L))
        (void)editor_.cycle_emoji_category(-1);
    else if (editor_.emoji_picker_active() && (down & KEY_R))
        (void)editor_.cycle_emoji_category(1);
    else if (repeated(down, held, KEY_L)) (void)editor_.move_cursor(-1);
    else if (repeated(down, held, KEY_R)) (void)editor_.move_cursor(1);
    else if (repeated(down, held, KEY_UP | KEY_CPAD_UP))
        editor_.move_focus(-1, 0);
    else if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN))
        editor_.move_focus(1, 0);
    else if (repeated(down, held, KEY_LEFT | KEY_CPAD_LEFT))
        editor_.move_focus(0, -1);
    else if (repeated(down, held, KEY_RIGHT | KEY_CPAD_RIGHT))
        editor_.move_focus(0, 1);
    else if (down & KEY_A)
        activate_editor_key();
    else if (down & KEY_TOUCH)
        handle_editor_touch(touch);
}

void TelegramUi::request_older_messages() {
    if (model_.history_complete || model_.history_loading) return;
    queue({UiActionType::LoadOlderMessages, 0, {}});
}

float TelegramUi::effective_conversation_scroll() const {
    const float max_scroll = conversation_scroll_max(model_, layout_);
    if (follow_latest_) return sponsored_scroll_open_ ? max_scroll :
        latest_regular_scroll(model_.messages, measure_conversation(model_, layout_));
    return std::clamp(conversation_scroll_, 0.0f, max_scroll);
}

void TelegramUi::sync_focus_to_scroll() {
    if (model_.messages.empty()) {
        focused_message_ = 0;
        focused_message_id_ = 0;
        focused_content_offset_ = 0.0f;
        return;
    }

    const ConversationMetrics& metrics =
        measure_conversation(model_, layout_);
    if (metrics.offsets.empty()) return;

    const float max_scroll =
        std::max(0.0f, metrics.total - metrics.viewport);
    conversation_scroll_ =
        std::clamp(conversation_scroll_, 0.0f, max_scroll);
    const float reading_point =
        conversation_scroll_ + metrics.viewport * 0.52f;

    std::size_t low = 0, high = metrics.offsets.size();
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        if (metrics.offsets[middle] + metrics.heights[middle] <= reading_point) low = middle + 1;
        else high = middle;
    }
    const auto candidate = std::min(low, sponsored_scroll_open_ ? metrics.offsets.size() - 1 : latest_regular_message(model_.messages));
    focused_message_ = candidate;
    focused_message_id_ = model_.messages[candidate].id;
    focused_content_offset_ = metrics.offsets[candidate];
}

void TelegramUi::scroll_conversation(float delta) {
    if (model_.messages.empty()) return;

    const float max_scroll = conversation_scroll_max(model_, layout_);
    const float current = effective_conversation_scroll();
    if (delta > 0 && current + delta > latest_regular_scroll(model_.messages, measure_conversation(model_, layout_)))
        sponsored_scroll_open_ = true;
    const float next = std::clamp(current + delta, 0.0f, max_scroll);
    conversation_scroll_ = next;
    follow_latest_ = next >= max_scroll - kScrollEpsilon;
    if (follow_latest_) {
        conversation_scroll_ = max_scroll;
        unseen_below_ = 0;
    }
    sync_focus_to_scroll();
    UiAction anchor{UiActionType::SetHistoryAnchor,model_.selected_dialog};
    anchor.value=follow_latest_ || focused_message_id_ <= 0 ? 0 : static_cast<std::int32_t>(focused_message_id_);
    anchor.topic_id=model_.active_topic_id;anchor.dialog_id=selected_dialog_id();
    queue(std::move(anchor));
}

void TelegramUi::select_message(int direction) {
    if (model_.messages.empty()) return;
    const auto previous = focused_message_;
    if (direction < 0) {
        if (focused_message_ == 0) { request_older_messages(); return; }
        --focused_message_;
    } else if (focused_message_ + 1 < model_.messages.size()) {
        ++focused_message_;
    }
    if (previous == focused_message_) return;
    if (model_.messages[focused_message_].sponsored) sponsored_scroll_open_ = true;
    focused_message_id_ = model_.messages[focused_message_].id;
    const auto& metrics = measure_conversation(model_, layout_);
    if (focused_message_ >= metrics.offsets.size()) return;
    float scroll = effective_conversation_scroll();
    const float top = metrics.offsets[focused_message_];
    const float bottom = top + metrics.heights[focused_message_];
    if (top < scroll) scroll = top;
    else if (bottom > scroll + metrics.viewport)
        scroll = metrics.heights[focused_message_] > metrics.viewport
                     ? top : bottom - metrics.viewport;
    conversation_scroll_ = std::clamp(scroll, 0.0f,
                                      std::max(0.0f, metrics.total-metrics.viewport));
    focused_content_offset_ = top;
    follow_latest_ = focused_message_ + 1 == model_.messages.size() &&
        conversation_scroll_ >= metrics.total-metrics.viewport-kScrollEpsilon;
    UiAction anchor{UiActionType::SetHistoryAnchor, model_.selected_dialog};
    anchor.value = follow_latest_ || focused_message_id_ <= 0 ? 0 : static_cast<std::int32_t>(focused_message_id_);
    anchor.topic_id = model_.active_topic_id; anchor.dialog_id = selected_dialog_id();
    queue(std::move(anchor));
}

void TelegramUi::jump_to_latest() {
    sponsored_scroll_open_ = false;
    if (!model_.messages.empty()) {
        focused_message_ = latest_regular_message(model_.messages);
        focused_message_id_ = model_.messages[focused_message_].id;
    }
    follow_latest_ = true; unseen_below_ = 0;
    conversation_scroll_ = latest_regular_scroll(model_.messages, measure_conversation(model_,layout_));
    UiAction anchor{UiActionType::SetHistoryAnchor,model_.selected_dialog};
    anchor.topic_id=model_.active_topic_id;anchor.dialog_id=selected_dialog_id();
    queue(std::move(anchor));
    UiAction latest{UiActionType::LoadLatestMessages,model_.selected_dialog};
    latest.topic_id=model_.active_topic_id;latest.dialog_id=selected_dialog_id();
    queue(std::move(latest));
}

void TelegramUi::handle_history_input(u32 down, u32 held,
                                      const touchPosition& touch) {
    if((down&KEY_TOUCH)&&touch.py<24&&touch.px<95){open_peer_profile();return;}
    if ((down & KEY_DLEFT) || ((down & KEY_TOUCH) && touch.py < 24 && touch.px >= 220)) { open_message_search(false); return; }
    if (down & KEY_B) {
        if (return_to_search_) {return_to_search_=false;return_message_id_=0;open_message_search(false);return;}
        if (return_message_id_>0) {const auto id=return_message_id_;jump_to_message(static_cast<std::int32_t>(id));return_message_id_=0;return;}
    }
    if (down & KEY_DRIGHT) { jump_to_latest(); return; }
    if (down & KEY_B) {
        stop_audio_player();
        queue({model_.forum_open ? UiActionType::BackToForumTopics
                                 : UiActionType::BackToDialogs,
               0, {}});
        return;
    }
    if (handle_sponsored_history(down, touch)) return;
    if (down & KEY_X) {
        if (message_action_count(message_actions())>0) {
            open_message_actions();
            return;
        }
        sponsored_scroll_open_ = false;
        if (!model_.messages.empty()) {
            focused_message_ = latest_regular_message(model_.messages);
            const auto& metrics = measure_conversation(model_, layout_);
            conversation_scroll_ = latest_regular_scroll(model_.messages, metrics);
            follow_latest_ = true;
            focused_content_offset_ = metrics.offsets[focused_message_];
            focused_message_id_ = model_.messages[focused_message_].id;
            unseen_below_ = 0;
        }
        return;
    }
    if (down & KEY_Y) {
        queue({model_.phase == AppPhase::SessionRevoked
                   ? UiActionType::StartLogin
                   : (r::can_retry_connection(model_) ? UiActionType::Reconnect
                                                      : UiActionType::Refresh),
               0, {}});
        return;
    }
    if (down & KEY_SELECT) {
        start_reply();
        return;
    }
    if (down & KEY_A) {
        if (selected_message_actionable()) {
            recovery_open_ = true;
            recovery_choice_ = 0;
        } else if (const Message* message = selected_message();
                   message != nullptr) {
            if (message->media.ttl_seconds != 0) {
                voice_error_ = "Self-destructing media — open on your phone";
                return;
            }
            if (message->media.kind == MediaKind::Photo && message->id > 0) {
                if (message->media.transfer_state ==
                        MediaTransferState::Ready &&
                    media_file_available(message->media.local_path)) {
                    media_viewer_open_ = true;
                    media_viewer_message_id_ = message->id;
                    media_viewer_spoiler_authorized_ = message->media.spoiler;
                    media_viewer_authorized_media_id_ = message->media.id;
            photo_viewport_.reset();
            photo_viewport_.set_image_size(message->media.width, message->media.height);
            photo_dragging_ = false;
                    pending_media_open_id_ = 0;
                } else if (message->media.transfer_state !=
                               MediaTransferState::Downloading &&
                           message->media.transfer_state !=
                               MediaTransferState::Queued) {
                    pending_media_open_id_ = message->id;
                    pending_media_spoiler_authorized_ = message->media.spoiler;
                    pending_media_authorized_media_id_ = message->media.id;
                    queue({UiActionType::DownloadMedia, focused_message_, {}});
                }
            } else if (message->media.kind == MediaKind::Voice) {
                if (audio_file_available(message->media.local_path)) {
                    if (toggle_audio_player(message->media.local_path)) {
                        voice_error_.clear();
                        remember_playing_message(*message);
                        report_playback(*message);
                    } else {
                        voice_error_ = audio_player_last_error();
                        // A final cache path created by an older build may
                        // exist even though its bytes are truncated or not a
                        // playable Ogg/Opus stream. Do not trap A in an
                        // endless attempt to open the same bad file: only
                        // content/read failures discard it and request a
                        // fresh Telegram copy. A missing DSP setup remains a
                        // local playback error and preserves valid media.
                        if (voice_error_ ==
                                "Voice message could not be decoded" ||
                            voice_error_ ==
                                "Voice message could not be read" ||
                            voice_error_ == "Voice message is empty" ||
                            voice_error_ ==
                                "Voice message could not be played") {
                            queue({UiActionType::DownloadMedia,
                                   focused_message_, {}, 1});
                        }
                    }
                } else if (message->media.transfer_state !=
                               MediaTransferState::Downloading &&
                           message->media.transfer_state !=
                               MediaTransferState::Queued) {
                    voice_error_.clear();
                    queue({UiActionType::DownloadMedia, focused_message_, {}});
                }
            } else if (message->media.kind == MediaKind::Sticker) {
                // A static sticker paints from its inline preview first. A
                // press on the bubble fetches the complete WebP only when it
                // is not already in the local cache; it must not accidentally
                // open the composer like an ordinary text message.
                if (message->id > 0 &&
                    message->media.transfer_state !=
                        MediaTransferState::Downloading &&
                    message->media.transfer_state !=
                        MediaTransferState::Queued &&
                    message->media.transfer_state != MediaTransferState::Ready) {
                    queue({UiActionType::DownloadMedia, focused_message_, {}});
                }
            } else if (message->media.kind != MediaKind::None) {
                media_viewer_open_=true;media_viewer_message_id_=message->id;
                media_viewer_spoiler_authorized_ = message->media.spoiler;
                media_viewer_authorized_media_id_ = message->media.id;
                media_view_line_=0;pending_media_open_id_=0;voice_error_.clear();
            } else if (message_actions().details) {
                open_message_actions();open_message_details();
            } else if (selected_message_manageable()) {
                open_message_actions();
            } else if (model_.can_compose) {
                clear_reply();open_composer();
            }
        } else if (model_.can_compose) {
            clear_reply();
            open_composer();
        }
        return;
    }
    if (!model_.messages.empty()) {
        if (repeated(down, held, KEY_DDOWN)) { select_message(1); return; }
        if (repeated(down, held, KEY_DUP)) { select_message(-1); return; }
        if (repeated(down, held, KEY_CPAD_DOWN)) {
            scroll_conversation(kScrollStep);
            return;
        }
        if (repeated(down, held, KEY_CPAD_UP)) {
            if (effective_conversation_scroll() <= kScrollEpsilon) {
                request_older_messages();
            } else {
                scroll_conversation(-kScrollStep);
            }
            return;
        }
        if (down & KEY_L) {
            if (effective_conversation_scroll() <= kScrollEpsilon) {
                request_older_messages();
            } else {
                scroll_conversation(-kPageScroll);
            }
            return;
        }
        if (down & KEY_R) {
            scroll_conversation(kPageScroll);
            return;
        }
    } else if (repeated(down, held, KEY_DUP | KEY_CPAD_UP) ||
               (down & KEY_L)) {
        request_older_messages();
        return;
    }
    if (!(down & KEY_TOUCH) || touch.py>=214) return;
    if (touch.py >= static_cast<int>(r::metric::compose_bar_y)) {
        if (model_.can_compose) {
            clear_reply();
            open_composer();
        }
        return;
    }
    // A forum thread owns the whole bottom screen. It must never reuse the
    // parent chat switcher hit boxes and accidentally open another dialog.
    if (model_.forum_open) return;
    if (touch.py < static_cast<int>(r::metric::switcher_top) ||
        touch.py >= static_cast<int>(r::metric::switcher_top +
                                     r::metric::switcher_rows *
                                         r::metric::switcher_row)) return;
    const std::size_t first = r::page_first(
        model_.selected_dialog, model_.dialogs.size(),
        r::metric::switcher_rows);
    const std::size_t row = static_cast<std::size_t>(
        (touch.py - static_cast<int>(r::metric::switcher_top)) /
        static_cast<int>(r::metric::switcher_row));
    const std::size_t index = first + row;
    if (index < model_.dialogs.size() && index != model_.selected_dialog)
        queue({UiActionType::OpenDialogAt, index, {}});
}

void TelegramUi::handle_forum_input(u32 down, u32 held,
                                    const touchPosition& touch) {
    if (down & KEY_B) {
        queue({UiActionType::BackToDialogs, 0, {}});
        return;
    }
    if (down & KEY_Y) {
        queue({model_.phase == AppPhase::SessionRevoked
                   ? UiActionType::StartLogin
                   : (r::can_retry_connection(model_) ? UiActionType::Reconnect
                                                      : UiActionType::Refresh),
               0, {}});
        return;
    }
    if (model_.forum_topics.empty()) return;
    if (down & KEY_L) {
        queue({UiActionType::SelectForumTopicPagePrevious, 0, {}});
    } else if (down & KEY_R) {
        queue({UiActionType::SelectForumTopicPageNext, 0, {}});
    } else if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        queue({UiActionType::SelectForumTopicPrevious, 0, {}});
    } else if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        queue({UiActionType::SelectForumTopicNext, 0, {}});
    } else if (down & KEY_A) {
        queue({UiActionType::OpenForumTopic, 0, {}});
    } else if ((down & KEY_TOUCH) && touch.py >= 52 && touch.py < 218) {
        queue({UiActionType::OpenForumTopic, 0, {}});
    }
}

void TelegramUi::handle_media_viewer_input(u32 down, u32 held,
                                            const touchPosition& touch) {
    const auto* document=media_viewer_message();
    if (document && document->media.kind!=MediaKind::Photo) {
        if(down & KEY_B) {close_media_view();media_viewer_open_=false;media_viewer_message_id_=0;return;}
        const auto lines=media_view_line_count(*document);
        const auto maximum=lines>kMediaViewVisibleLines?lines-kMediaViewVisibleLines:0;
        if(repeated(down,held,KEY_UP|KEY_CPAD_UP)) {if(media_view_line_)--media_view_line_;return;}
        if(repeated(down,held,KEY_DOWN|KEY_CPAD_DOWN)) {media_view_line_=std::min(media_view_line_+1,maximum);return;}
        if((down&KEY_TOUCH) && touch.px>=292 && touch.py>=35 && touch.py<167) {
            media_view_line_=touch.py<101?(media_view_line_>5?media_view_line_-5:0):std::min(media_view_line_+5,maximum);return;
        }
        if((down&KEY_A) || ((down&KEY_TOUCH) && touch.px>=12 && touch.px<308 && touch.py>=176 && touch.py<212)) {
            switch(media_view_primary_action(*document)) {
                case MediaViewAction::Download: {
                    const auto it=std::find_if(model_.messages.begin(),model_.messages.end(),[&](const auto& m){return m.id==document->id;});
                    if(it!=model_.messages.end()) queue({UiActionType::DownloadMedia,static_cast<std::size_t>(it-model_.messages.begin()),{}});
                    break;
                }
                case MediaViewAction::PlayAudio:
                    if(!toggle_audio_player(document->media.local_path))voice_error_=audio_player_last_error();
                    else { voice_error_.clear(); remember_playing_message(*document); }
                    break;
                case MediaViewAction::RestartAnimation: restart_media_document_preview();break;
                case MediaViewAction::None: break;
            }
        }
        return;
    }

    if (down & KEY_B) {
        close_media_view();
        media_viewer_open_ = false;
        media_viewer_message_id_ = 0;
    } else if (down & KEY_Y) {
        const auto found = std::find_if(
            model_.messages.begin(), model_.messages.end(),
            [this](const Message& message) {
                return message.id == media_viewer_message_id_;
            });
        if (found == model_.messages.end()) return;
        const std::size_t index = static_cast<std::size_t>(
            std::distance(model_.messages.begin(), found));
        pending_media_open_id_ = media_viewer_message_id_;
        pending_media_spoiler_authorized_ = found->media.spoiler;
        pending_media_authorized_media_id_ = found->media.id;
        close_media_view();
        media_viewer_open_ = false;
        media_viewer_message_id_ = 0;
        shutdown_media_renderer();
        queue({UiActionType::DownloadMedia, index, {}, 1});
    }
    if (!media_viewer_open_) { photo_dragging_ = false; return; }
    if (down & KEY_R) photo_viewport_.zoom_by(1.5f);
    if (down & KEY_L) photo_viewport_.zoom_by(1.0f / 1.5f);
    if (down & KEY_X) photo_viewport_.reset();
    const u32 movement = down | held;
    float dx = 0, dy = 0;
    if (movement & (KEY_LEFT | KEY_CPAD_LEFT)) dx += 6;
    if (movement & (KEY_RIGHT | KEY_CPAD_RIGHT)) dx -= 6;
    if (movement & (KEY_UP | KEY_CPAD_UP)) dy += 6;
    if (movement & (KEY_DOWN | KEY_CPAD_DOWN)) dy -= 6;
    photo_viewport_.pan_by(dx, dy);
    if (down & KEY_TOUCH) {
        // Bands follow draw_photo_viewer_bottom: L/X/R buttons 170..210,
        // drag surface 68..162.
        if (touch.py >= 170 && touch.py < 210) {
            if (touch.px < 112) photo_viewport_.zoom_by(1.0f / 1.5f);
            else if (touch.px < 214) photo_viewport_.reset();
            else photo_viewport_.zoom_by(1.5f);
        }
        photo_dragging_ = touch.px >= 12 && touch.px < 308 &&
                          touch.py >= 68 && touch.py < 162;
        photo_last_touch_ = touch;
    } else if ((held & KEY_TOUCH) && photo_dragging_) {
        photo_viewport_.pan_by((static_cast<int>(touch.px) - photo_last_touch_.px) * 1.5f,
                               (static_cast<int>(touch.py) - photo_last_touch_.py) * 1.5f);
        photo_last_touch_ = touch;
    } else if (!(held & KEY_TOUCH)) {
        photo_dragging_ = false;
    }

}

void TelegramUi::handle_dialog_input(u32 down, u32 held,
                                     const touchPosition& touch) {
    if (model_.phase == AppPhase::SessionUnavailable &&
        (down & (KEY_A | KEY_Y))) {
        queue({UiActionType::StartLogin, 0, {}});
        return;
    }
    if ((down & KEY_B) && model_.archive_open) {
        queue({UiActionType::BackToInbox, 0, {}});
        return;
    }
    const bool pin_chord =
        (held & (KEY_X | KEY_A)) == (KEY_X | KEY_A) &&
        (down & (KEY_X | KEY_A)) != 0;
    if (pin_chord && model_.contact_filter.empty() &&
        model_.selected_dialog < model_.dialogs.size()) {
        const DialogKind kind =
            model_.dialogs[model_.selected_dialog].kind;
        if (kind == DialogKind::Direct || kind == DialogKind::Group ||
            kind == DialogKind::Channel) {
            queue({UiActionType::ToggleDialogPin,
                   model_.selected_dialog, {}});
            return;
        }
    }
    if (down & KEY_X) {
        open_search();
        return;
    }
    if (down & KEY_Y) {
        queue({model_.phase == AppPhase::SessionRevoked
                   ? UiActionType::StartLogin
                   : (r::can_retry_connection(model_) ? UiActionType::Reconnect
                                                      : UiActionType::Refresh),
               0, {}});
        return;
    }
    if (down & KEY_SELECT) {
        if (!model_.contact_filter.empty()) {
            queue({UiActionType::ClearContactFilter, 0, {}});
        } else if (model_.account_id != 0 &&
                   model_.phase != AppPhase::SessionRevoked) {
            open_settings();
        }
        return;
    }
    if (down & (KEY_DLEFT | KEY_DRIGHT)) {
        UiAction action;
        action.type = UiActionType::SetDialogSection;
        action.value = (static_cast<int>(model_.dialog_section) +
                        ((down & KEY_DRIGHT) ? 1 : 3)) % 4;
        queue(std::move(action));
        return;
    }
    if (down & KEY_TOUCH) {
        if (touch.py < 45) { open_search(); return; }
        if (touch.px >= 10 && touch.px < 310 &&
            touch.py >= 48 && touch.py < 78) {
            UiAction action;
            action.type = UiActionType::SetDialogSection;
            action.value = (touch.px - 10) / 75;
            queue(std::move(action));
            return;
        }
    }
    if (model_.dialogs.empty()) return;
    if (down & KEY_L)
        queue({UiActionType::SelectPagePrevious, 0, {}});
    else if (down & KEY_R)
        queue({UiActionType::SelectPageNext, 0, {}});
    else if (repeated(down, held, KEY_UP | KEY_CPAD_UP))
        queue({UiActionType::SelectPrevious, 0, {}});
    else if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN))
        queue({UiActionType::SelectNext, 0, {}});
    else if (down & KEY_A)
        queue({UiActionType::OpenDialog, 0, {}});
    else if (down & KEY_TOUCH) {
        if (touch.py >= 82 && touch.py < 218)
            queue({UiActionType::OpenDialog, 0, {}});
    }
}

void TelegramUi::open_settings() {
    pending_media_open_id_ = 0;
    if (editor_mode_ != EditorMode::None || model_.account_id == 0) return;
    refresh_settings_local_stats();
    settings_open_ = true;
    settings_confirmation_ = SettingsConfirmation::None;
    settings_confirmation_choice_ = 0;
}

void TelegramUi::close_settings() {
    if (model_.logout_pending) return;
    settings_open_ = false;
    settings_confirmation_ = SettingsConfirmation::None;
    settings_confirmation_choice_ = 0;
}

void TelegramUi::change_setting(int direction) {
    if (!settings_item_cycles(settings_item_)) return;
    cycle_setting(preferences_, settings_item_, direction);
    if (settings_item_ == SettingsItem::Theme) {
        r::set_light_theme(preferences_.theme == ThemePreference::Light);
    } else if (settings_item_ == SettingsItem::TextSize) {
        r::set_text_size(static_cast<std::uint32_t>(preferences_.text_size));
        layout_.clear();
    } else if (settings_item_ == SettingsItem::KeepHistory) {
        UiAction action;
        action.type = UiActionType::SetHistoryRetention;
        action.value = ui::history_retention_days(preferences_);
        queue(std::move(action));
    }
    persist_preferences();
}

void TelegramUi::handle_settings_input(u32 down, u32 held,
                                       const touchPosition& touch) {
    if (settings_confirmation_ != SettingsConfirmation::None) {
        if (model_.logout_pending) return;
        if (down & KEY_B) {
            settings_confirmation_ = SettingsConfirmation::None;
            settings_confirmation_choice_ = 0;
            return;
        }
        if (repeated(down, held, KEY_LEFT | KEY_CPAD_LEFT | KEY_UP |
                                      KEY_CPAD_UP)) {
            settings_confirmation_choice_ = 0;
            return;
        }
        if (repeated(down, held, KEY_RIGHT | KEY_CPAD_RIGHT | KEY_DOWN |
                                      KEY_CPAD_DOWN)) {
            settings_confirmation_choice_ = 1;
            return;
        }
        if (down & KEY_TOUCH) {
            if (touch.py < 169 || touch.py >= 209) return;
            settings_confirmation_choice_ = touch.px < 160 ? 0 : 1;
        } else if (!(down & KEY_A)) {
            return;
        }
        if (settings_confirmation_choice_ == 0) {
            settings_confirmation_ = SettingsConfirmation::None;
            return;
        }
        if (settings_confirmation_ == SettingsConfirmation::Logout) {
            logout_request_status_ = model_.status;
            queue({UiActionType::Logout, 0, {}});
        } else {
            queue({UiActionType::ClearCachedHistory, 0, {}});
            settings_confirmation_ = SettingsConfirmation::None;
            settings_confirmation_choice_ = 0;
        }
        return;
    }

    if (down & (KEY_B | KEY_SELECT)) {
        close_settings();
        return;
    }
    const std::size_t count = static_cast<std::size_t>(SettingsItem::Count);
    const std::size_t selected = static_cast<std::size_t>(settings_item_);
    if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        settings_item_ =
            static_cast<SettingsItem>((selected + count - 1) % count);
        return;
    }
    if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        settings_item_ = static_cast<SettingsItem>((selected + 1) % count);
        return;
    }
    if (repeated(down, held, KEY_LEFT | KEY_CPAD_LEFT | KEY_L)) {
        change_setting(-1);
        return;
    }
    if (repeated(down, held, KEY_RIGHT | KEY_CPAD_RIGHT | KEY_R)) {
        change_setting(1);
        return;
    }
    if (down & KEY_TOUCH) {
        if (touch.py < 169 || touch.py >= 209) return;
        if (settings_item_cycles(settings_item_)) {
            // Tap selects that chip; stepping towards it never passes a
            // shorter history window than the one chosen.
            const std::size_t target = setting_choice_at(settings_item_, touch.px);
            if (target >= setting_choices(settings_item_).size()) return;
            for (unsigned guard = 0; guard < 8; ++guard) {
                const std::size_t current = setting_choice_index(preferences_, settings_item_);
                if (current == target) break;
                change_setting(target > current ? 1 : -1);
            }
            return;
        }
    } else if (!(down & KEY_A)) {
        return;
    }
    if (settings_item_cycles(settings_item_)) {
        change_setting(1);
    } else if (settings_item_ == SettingsItem::Account) {
        settings_confirmation_ = SettingsConfirmation::Logout;
        settings_confirmation_choice_ = 0;
    } else if (settings_item_ == SettingsItem::ClearCachedHistory) {
        settings_confirmation_ = SettingsConfirmation::ClearHistory;
        settings_confirmation_choice_ = 0;
    }
}

void TelegramUi::handle_recovery_input(u32 down, u32 held,
                                       const touchPosition& touch) {
    const Message* current = selected_message();
    const bool attachment = current != nullptr &&
        (current->media.kind == MediaKind::Photo ||
         current->media.kind == MediaKind::File ||
         current->media.kind == MediaKind::Voice);
    // A failed forward must be retried as the same native Telegram forward,
    // never edited into a copied text message.
    const bool forwarding = current != nullptr && current->forwarded;
    const std::size_t last_choice = (attachment || forwarding) ? 1 : 2;
    if (down & KEY_B) {
        recovery_open_ = false;
        return;
    }
    if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        if (recovery_choice_ > 0) --recovery_choice_;
        return;
    }
    if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        recovery_choice_ =
            std::min<std::size_t>(recovery_choice_ + 1, last_choice);
        return;
    }
    if (down & KEY_TOUCH) {
        if (touch.py >= 34 && touch.py < 172)
            recovery_choice_ = std::min<std::size_t>(
                static_cast<std::size_t>((touch.py - 34) / 46), last_choice);
        else
            return;
    } else if (!(down & KEY_A)) {
        return;
    }

    const Message* message = selected_message();
    if (!message) {
        recovery_open_ = false;
        return;
    }
    if (recovery_choice_ == 0 && attachment && current != nullptr &&
        (current->media.transfer_state == MediaTransferState::Preparing ||
         current->media.transfer_state == MediaTransferState::Uploading)) {
        recovery_open_ = false;
    } else if (recovery_choice_ == 0) {
        queue({UiActionType::RetryMessage, focused_message_, {}});
        recovery_open_ = false;
    } else if (attachment || forwarding) {
        queue({UiActionType::DeleteMessage, focused_message_, {}});
        recovery_open_ = false;
    } else if (recovery_choice_ == 1) {
        DraftState replacement;
        replacement.text = message->text;
        replacement.cursor = utf8_codepoint_count(replacement.text);
        replacement.layout = likely_layout(replacement.text);
        queue({UiActionType::EditMessage, focused_message_, {}});
        recovery_open_ = false;
        clear_reply();
        open_composer(&replacement);
    } else {
        queue({UiActionType::DeleteMessage, focused_message_, {}});
        recovery_open_ = false;
    }
}

void TelegramUi::handle_message_actions_input(u32 down, u32 held,
                                              const touchPosition& touch) {
    const auto actions=message_actions();
    const auto action_count=message_action_count(actions);
    if (action_count == 0) {
        close_message_actions();
        return;
    }
    if (delete_confirmation_open_) {
        if (!actions.remove) {
            delete_confirmation_open_ = false;
            message_action_choice_ = 0;
            return;
        }
        if (down & KEY_B) {
            delete_confirmation_open_ = false;
            message_action_choice_ = message_action_index(actions,MessageAction::Delete);
            return;
        }
        if (repeated(down, held, KEY_UP | KEY_CPAD_UP) ||
            repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
            message_action_choice_ = message_action_choice_ == 0 ? 1 : 0;
            return;
        }
        if (down & KEY_TOUCH) {
            if (touch.py >= 128 && touch.py < 168) {
                message_action_choice_ = 0;
            } else if (touch.py >= 174 && touch.py < 214) {
                message_action_choice_ = 1;
            } else {
                return;
            }
        } else if (!(down & KEY_A)) {
            return;
        }
        if (message_action_choice_ == 0) {
            delete_confirmation_open_ = false;
            message_action_choice_ = 1;
            return;
        }
        const Message* message = selected_message();
        if (message != nullptr) {
            UiAction action;
            action.type = UiActionType::DeleteConfirmedMessage;
            action.dialog_index = model_.selected_dialog;
            action.value = static_cast<std::int32_t>(message->id);
            queue(std::move(action));
        }
        close_message_actions();
        return;
    }

    message_action_choice_ = std::min(message_action_choice_, action_count - 1);

    if (down & KEY_B) {
        close_message_actions();
        return;
    }
    if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        if (message_action_choice_ > 0) --message_action_choice_;
        return;
    }
    if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        message_action_choice_ = std::min<std::size_t>(
            action_count - 1, message_action_choice_ + 1);
        return;
    }
    if (down & KEY_TOUCH) {
        const std::size_t choice = message_action_touch_choice(touch.py,actions,message_action_choice_);
        if (choice >= action_count) {
            return;
        }
        message_action_choice_ = choice;
    } else if (!(down & KEY_A)) {
        return;
    }

    const MessageAction action = message_action_at(actions,message_action_choice_);
    switch (action) {
        case MessageAction::ToggleQuote:
            if (const auto* message = selected_message()) layout_.quotes.toggle(*message);
            follow_latest_ = false;
            close_message_actions();
            return;
        case MessageAction::ToggleSpoiler:
            if (const auto* message = selected_message()) layout_.spoilers.toggle(*message);
            close_message_actions();
            return;
        case MessageAction::Details: open_message_details(); return;
        case MessageAction::JumpToReply: {
            const auto* source=selected_message();
            if(source) jump_to_message(source->reply_to_message_id);
            return;
        }
        case MessageAction::OpenLink:
            open_link_viewer();
            return;
        case MessageAction::React:
            open_reaction_picker();
            return;
        case MessageAction::Forward:
            open_forward_picker();
            return;
        case MessageAction::Edit:
            start_confirmed_edit();
            return;
        case MessageAction::Delete:
            delete_confirmation_open_ = true;
            message_action_choice_ = 0;
            return;
    }
}

void TelegramUi::handle_link_viewer_input(u32 down, u32 held,
                                          const touchPosition& touch) {
    if ((!message_actions_open_ && !sponsored_link_viewer_) || !selected_message() || link_targets_.empty()) {
        close_message_actions();
        return;
    }
    link_target_choice_ =
        std::min(link_target_choice_, link_targets_.size() - 1);
    if (down & KEY_B) {
        close_link_viewer();
        return;
    }
    const auto lines = link_target_line_count(link_targets_[link_target_choice_]);
    if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        if (link_scroll_line_ > 0) --link_scroll_line_;
        return;
    }
    if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        if (link_scroll_line_ + 8 < lines) ++link_scroll_line_;
        return;
    }
    if ((down & KEY_TOUCH) && touch.px >= 292 && touch.py >= 40 && touch.py < 180) {
        if (touch.py < 110) link_scroll_line_ = link_scroll_line_ > 5 ? link_scroll_line_-5 : 0;
        else link_scroll_line_ = std::min(link_scroll_line_+5, lines > 8 ? lines-8 : 0);
        return;
    }
    if (link_targets_.size() <= 1) return;
    if (repeated(down, held, KEY_LEFT | KEY_CPAD_LEFT | KEY_L)) {
        if (link_target_choice_ > 0) --link_target_choice_;
        link_scroll_line_ = 0;
        return;
    }
    if (repeated(down, held, KEY_RIGHT | KEY_CPAD_RIGHT | KEY_R)) {
        link_scroll_line_ = 0;
        link_target_choice_ = std::min(link_target_choice_ + 1,
                                       link_targets_.size() - 1);
        return;
    }
    if ((down & KEY_TOUCH) == 0) return;
    link_scroll_line_ = 0;
    if (touch.px < 160 && link_target_choice_ > 0) {
        --link_target_choice_;
    } else if (touch.px >= 160 &&
               link_target_choice_ + 1 < link_targets_.size()) {
        ++link_target_choice_;
    }
}

void TelegramUi::handle_reaction_picker_input(u32 down, u32 held,
                                              const touchPosition& touch) {
    if (!message_actions_open_ || !selected_message_reactable()) {
        close_message_actions();
        return;
    }
    const bool can_remove = selected_message_has_chosen_reaction();
    const std::size_t standard_count = standard_reaction_count();
    const std::size_t option_count = standard_count + (can_remove ? 1U : 0U);
    if (option_count == 0) {
        close_reaction_picker();
        return;
    }
    reaction_choice_ = std::min(reaction_choice_, option_count - 1);
    if (down & KEY_B) {
        close_reaction_picker();
        return;
    }
    if (repeated(down, held, KEY_LEFT | KEY_CPAD_LEFT)) {
        if (reaction_choice_ < standard_count && reaction_choice_ % 3 > 0) {
            --reaction_choice_;
        }
        return;
    }
    if (repeated(down, held, KEY_RIGHT | KEY_CPAD_RIGHT)) {
        if (reaction_choice_ < standard_count && reaction_choice_ % 3 < 2 &&
            reaction_choice_ + 1 < standard_count) {
            ++reaction_choice_;
        }
        return;
    }
    if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        if (reaction_choice_ == standard_count && can_remove) {
            reaction_choice_ = standard_count - 3;
        } else if (reaction_choice_ >= 3 && reaction_choice_ < standard_count) {
            reaction_choice_ -= 3;
        }
        return;
    }
    if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        if (reaction_choice_ < 3 && reaction_choice_ + 3 < standard_count) {
            reaction_choice_ += 3;
        } else if (can_remove && reaction_choice_ >= 3) {
            reaction_choice_ = standard_count;
        }
        return;
    }
    if (down & KEY_TOUCH) {
        if (touch.py >= 71 && touch.py < 154) {
            const std::size_t row =
                static_cast<std::size_t>((touch.py - 71) / 45);
            const int touch_x = static_cast<int>(touch.px);
            const std::size_t column = touch_x <= 12
                                           ? 0
                                           : static_cast<std::size_t>(
                                                 (touch_x - 12) / 101);
            const std::size_t candidate =
                row * 3 + std::min<std::size_t>(2, column);
            if (candidate >= standard_count) return;
            reaction_choice_ = candidate;
        } else if (can_remove && touch.py >= 168 && touch.py < 206) {
            reaction_choice_ = standard_count;
        } else {
            return;
        }
    } else if (!(down & KEY_A)) {
        return;
    }

    const Message* message = selected_message();
    if (message == nullptr || message->sponsored || message->id <= 0 ||
        message->id > std::numeric_limits<std::int32_t>::max()) {
        close_message_actions();
        return;
    }
    UiAction action;
    action.type = UiActionType::ReactToMessage;
    action.dialog_index = model_.selected_dialog;
    action.value = static_cast<std::int32_t>(message->id);
    if (reaction_choice_ < standard_count) {
        action.draft = standard_reaction_at(reaction_choice_).emoji;
    }
    close_message_actions();
    queue(std::move(action));
}

void TelegramUi::handle_forward_picker_input(u32 down, u32 held,
                                             const touchPosition& touch) {
    const Message* source = selected_message();
    if (!message_actions_open_ || source == nullptr ||
        forward_source_dialog_index_ != model_.selected_dialog ||
        source->id != forward_source_message_id_ ||
        !selected_message_forwardable()) {
        close_message_actions();
        return;
    }
    const std::vector<std::size_t> targets = forward_targets();
    if (targets.empty()) {
        close_message_actions();
        return;
    }
    if (down & KEY_B) {
        close_forward_picker();
        return;
    }
    if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
        if (forward_target_choice_ > 0) --forward_target_choice_;
        return;
    }
    if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
        forward_target_choice_ = std::min<std::size_t>(
            forward_target_choice_ + 1, targets.size() - 1);
        return;
    }
    if (down & KEY_TOUCH) {
        const std::size_t safe_choice =
            std::min(forward_target_choice_, targets.size() - 1);
        const std::size_t first = r::page_first(safe_choice, targets.size(), 3);
        if (touch.py < 64 || touch.py >= 64 + 3 * 43) return;
        const std::size_t row =
            static_cast<std::size_t>((touch.py - 64) / 43);
        if (first + row >= targets.size()) return;
        forward_target_choice_ = first + row;
    } else if (!(down & KEY_A)) {
        return;
    }

    const std::size_t target_position =
        std::min(forward_target_choice_, targets.size() - 1);
    UiAction action;
    action.type = UiActionType::ForwardConfirmedMessage;
    action.dialog_index = forward_source_dialog_index_;
    action.target_dialog_index = targets[target_position];
    action.target_dialog_id = model_.dialogs[action.target_dialog_index].id;
    action.value = static_cast<std::int32_t>(forward_source_message_id_);
    queue(std::move(action));
    close_message_actions();
}

void TelegramUi::handle_editor_touch(const touchPosition& touch) {
    if (editor_mode_ == EditorMode::Auth) {
        std::size_t row = 0;
        std::size_t column = 0;
        if (keyboard_hit(editor_, false, touch.px, touch.py, row, column)) {
            if (row == DraftEditor::kEmojiCategoryRow) {
                if (column == editor_.emoji_category())
                    (void)editor_.cycle_emoji_page(1);
                else
                    (void)editor_.select_emoji_category(column);
                return;
            }
            editor_.set_focus(row, column);
            if (row < DraftEditor::kTextRows) {
                (void)editor_.insert_key(row, column);
            } else if (column == 0) {
                editor_.cycle_layout();
            } else if (column == 1) {
                editor_.toggle_case();
            } else if (column == 2) {
                (void)editor_.insert_space();
            } else if (column == 3) {
                (void)editor_.backspace();
            }
            return;
        }
        if (touch.py >= 207 && touch.py < 236) {
            if (touch.px < 160) {
                editor_.close();
                editor_mode_ = EditorMode::None;
                queue({UiActionType::CancelLogin, 0, {}});
            } else if (editor_.has_text()) {
                queue({UiActionType::SubmitLogin, 0, editor_.text()});
            }
        }
        return;
    }
    const bool search = editor_mode_ == EditorMode::Search;
    std::size_t row = 0;
    std::size_t column = 0;
    if (keyboard_hit(editor_, search, touch.px, touch.py, row, column)) {
        if (row == DraftEditor::kEmojiCategoryRow) {
            if (column == editor_.emoji_category())
                (void)editor_.cycle_emoji_page(1);
            else
                (void)editor_.select_emoji_category(column);
        } else if (row == DraftEditor::kTextRows) {
            if (search && column == 4) {
                // The return key opens the highlighted result.
                if (!model_.dialogs.empty()) {
                    editor_.close();
                    editor_mode_ = EditorMode::None;
                    queue({UiActionType::OpenDialog, 0, {}});
                }
                return;
            }
            editor_.set_focus(row, column);
            activate_editor_key();
        } else {
            editor_.set_focus(row, column);
            activate_editor_key();
        }
        if (search) publish_search();
        return;
    }
    if (search) {
        // Clear button inside the search field.
        if (touch.py >= 15 && touch.py < 33 && touch.px >= 280 && touch.px < 298 &&
            editor_.has_text()) {
            editor_.clear();
            publish_search();
        }
        return;
    }
    if (touch.py >= 207 && touch.py < 236) {
        if (touch.px < 160) close_composer(true);
        else send_composer();
    }
}

void TelegramUi::open_search() {
    pending_media_open_id_ = 0;
    DraftState draft;
    draft.text = model_.contact_filter;
    draft.cursor = utf8_codepoint_count(draft.text);
    draft.layout = likely_layout(draft.text);
    editor_.open(draft);
    editor_mode_ = EditorMode::Search;
    native_keyboard_requested_ = platform::native_keyboard_enabled() && !native_keyboard_failed_;
}

void TelegramUi::close_search() {
    editor_.close();
    editor_mode_ = EditorMode::None;
    if (!model_.contact_filter.empty())
        queue({UiActionType::ClearContactFilter, 0, {}});
}

void TelegramUi::open_composer(const DraftState* replacement) {
    format_open_=format_link_open_=format_link_requested_=false;
    const auto* cloud = current_cloud_draft();
    if (!replacement && !cloud_choice_bypass_ && cloud && cloud->conflict) {
        cloud_choice_open_=true;cloud_choice_=0;cloud_choice_revision_=cloud->revision;return;
    }
    editor_peer_id_=selected_dialog_id();editor_topic_id_=model_.active_topic_id;editor_account_id_=model_.account_id;
    pending_media_open_id_ = 0;
    editing_message_id_ = 0;
    editor_dialog_id_ = draft_storage_key(selected_dialog_id(),
                                           model_.active_topic_id);
    DraftState draft;
    if (replacement) {
        draft = *replacement;
    } else {
        const auto found = drafts_.find(editor_dialog_id_);
        if (found != drafts_.end()) {
            draft = found->second;
        } else {
            draft.text = model_.compose_draft;
            draft.cursor = utf8_codepoint_count(draft.text);
            draft.layout = likely_layout(draft.text);
        }
    }
    const bool legacy = !replacement && cloud && drafts_.count(editor_dialog_id_) != 0 &&
        (cloud_recovery_keys_.count(editor_dialog_id_) || (!cloud->registered &&
         !same_draft(CloudDraftValue{draft,cloud->local.no_webpage,true}, cloud->local)));
    const int recovery = legacy ? (cloud->registered ? 2 : 1) : 0;
    if (!replacement && !legacy && !cloud_choice_bypass_ && cloud && cloud->local.supported && (cloud->registered || drafts_.count(editor_dialog_id_) == 0)) {
        const auto local_ui=draft;draft=cloud->local.state;
        if(drafts_.count(editor_dialog_id_) && local_ui.text==draft.text && local_ui.entities==draft.entities) {
            draft.cursor=local_ui.cursor;draft.layout=local_ui.layout;
        } else {draft.cursor=utf8_codepoint_count(draft.text);draft.layout=likely_layout(draft.text);}
    }
    if (reply_to_message_id_ <= 0) reply_to_message_id_ = draft.reply_to_message_id;
    draft.reply_to_message_id = reply_to_message_id_;
    editor_.open(draft);
    editor_mode_ = EditorMode::Message;
    if (!replacement) publish_cloud_draft(UiActionType::BeginDraft, draft, recovery);
    cloud_recovery_keys_.erase(editor_dialog_id_);
    native_keyboard_requested_ = platform::native_keyboard_enabled() && !native_keyboard_failed_;
}

DraftState TelegramUi::composer_snapshot() const {
    DraftState result = editor_.snapshot();
    result.reply_to_message_id = reply_to_message_id_;
    return result;
}

void TelegramUi::process_native_keyboard() {
    if(editor_mode_!=EditorMode::Message || editor_account_id_!=model_.account_id ||
       editor_peer_id_!=selected_dialog_id()||editor_topic_id_!=model_.active_topic_id) {
        format_open_=format_link_open_=format_link_requested_=false;
    }
    if(format_link_requested_) {
        format_link_requested_=false;checkpoint_draft();
        const auto account = model_.account_id; const auto peer = selected_dialog_id(); const auto topic = model_.active_topic_id;
        const auto result=native_text(platform::KeyboardPurpose::Search,format_link_editor_.text(),false);
        if (account != model_.account_id || peer != selected_dialog_id() || topic != model_.active_topic_id) return;
        if(result.available) {
            if(result.accepted&&format_link_editor_.replace_text(result.text))accept_format_link();
            else format_link_open_=false;
        }
        return;
    }
    if (native_send_pending_) {
        const bool same = editor_mode_ == EditorMode::Message &&
            native_send_account_ == model_.account_id &&
            native_send_dialog_ == draft_storage_key(selected_dialog_id(), model_.active_topic_id) &&
            native_send_edit_id_ == editing_message_id_ && native_send_text_ == editor_.text();
        if (!same) native_send_pending_ = false;
        else if (model_.can_compose) { native_send_pending_ = false; send_composer(); }
    }
    if (!native_keyboard_requested_) return;
    native_keyboard_requested_ = false;
    if (editor_mode_ == EditorMode::None || !platform::native_keyboard_enabled() ||
        native_keyboard_failed_) return;
    const EditorMode mode = editor_mode_;
    checkpoint_draft();
    using Purpose = platform::KeyboardPurpose;
    const Purpose purpose = mode == EditorMode::Message ? Purpose::Message :
        (mode == EditorMode::Search || mode == EditorMode::MessageSearch) ? Purpose::Search :
        model_.phase == AppPhase::AuthPassword ? Purpose::Password :
        model_.phase == AppPhase::AuthCode ? Purpose::Code : Purpose::Phone;
    const auto input_account = model_.account_id;
    const auto input_dialog = editor_dialog_id_;
    const auto input_peer = selected_dialog_id(); const auto input_topic = model_.active_topic_id;
    const auto input_phase = model_.phase;
    const auto result = native_text(purpose,editor_.text(),mode==EditorMode::Message);
    if (model_.account_id != input_account || editor_dialog_id_ != input_dialog ||
        (mode == EditorMode::Message && (selected_dialog_id() != input_peer || model_.active_topic_id != input_topic)) ||
        (mode == EditorMode::Auth && model_.phase != input_phase)) return;
    if (!result.available) { native_keyboard_failed_ = true; return; }
    if (!result.accepted) {
        if(mode==EditorMode::MessageSearch){editor_.close();editor_mode_=EditorMode::None;}
        return;
    }
    if (!editor_.replace_text(result.text)) return;
    if (mode == EditorMode::Message) {
        checkpoint_draft();
        if (result.send && (editor_.has_text() || editing_message_id_>0)) {
            // Dispatch after APT restore has been processed by the next main
            // iteration. Any new input or changed account/context cancels it.
            native_send_pending_ = true;
            native_send_account_ = model_.account_id;
            native_send_dialog_ = editor_dialog_id_;
            native_send_edit_id_ = editing_message_id_;
            native_send_text_ = editor_.text();
        }
    } else if(mode==EditorMode::MessageSearch) {
        submit_message_search();
    } else if (mode == EditorMode::Search) {
        publish_search();
    } else {
        queue({UiActionType::SubmitLogin,0,editor_.text()});
    }
}

void TelegramUi::close_composer(bool keep_draft) {
    publish_activity(0);
    format_open_=format_link_open_=format_link_requested_=false;
    editor_.select_range(editor_.cursor(),editor_.cursor());
    persist_recent_emoji();
    const bool editing = editing_message_id_ > 0;
    if (!editing) {
        // A chosen reply target is part of the draft even before any text.
        if (keep_draft && (editor_.has_text() || reply_to_message_id_ > 0))
            store_draft(editor_dialog_id_, composer_snapshot());
        else
            forget_draft(editor_dialog_id_);
        publish_cloud_draft(UiActionType::EndDraft, keep_draft ? composer_snapshot() : DraftState{});
    }
    editor_.close();
    editor_mode_ = EditorMode::None;
    clear_reply();
    editing_message_id_ = 0;
}

const Message* TelegramUi::reply_target() const {
    if (reply_to_message_id_ <= 0) return nullptr;
    const auto found = std::find_if(
        model_.messages.begin(), model_.messages.end(),
        [this](const Message& message) {
            return message.id == reply_to_message_id_;
        });
    return found == model_.messages.end() ? nullptr : &*found;
}

void TelegramUi::clear_reply() { reply_to_message_id_ = 0; }

void TelegramUi::open_message_actions() {
    pending_media_open_id_ = 0;
    if (message_action_count(message_actions())==0) {
        return;
    }
    recovery_open_ = false;
    const Message* source = selected_message();
    if (source == nullptr) return;
    // Freeze the visible reader anchor while an action targets this message.
    conversation_scroll_ = effective_conversation_scroll();
    follow_latest_ = false;
    action_message_id_ = source->id;
    action_dialog_id_ = selected_dialog_id();
    action_topic_id_ = model_.active_topic_id;
    message_actions_open_ = true;
    delete_confirmation_open_ = false;
    close_link_viewer();
    reaction_picker_open_ = false;
    message_action_choice_ = 0;
}

void TelegramUi::close_message_actions() {
    message_details_open_=false;
    action_message_id_ = 0;
    action_dialog_id_ = 0;
    action_topic_id_ = 0;
    close_link_viewer();
    close_reaction_picker();
    close_forward_picker();
    message_actions_open_ = false;
    delete_confirmation_open_ = false;
    message_action_choice_ = 0;
}

void TelegramUi::open_link_viewer() {
    const Message* message = selected_message();
    if (!message_actions_open_ || message == nullptr) return;
    std::vector<MessageLink> links = message_links(*message, layout_.spoilers.revealed(*message));
    if (links.empty()) return;
    link_targets_ = std::move(links);
    link_target_choice_ = 0;
    link_scroll_line_ = 0;
    delete_confirmation_open_ = false;
    close_reaction_picker();
    close_forward_picker();
    link_viewer_open_ = true;
}

void TelegramUi::close_link_viewer() {
    sponsored_link_viewer_ = false;
    link_viewer_open_ = false;
    link_targets_.clear();
    link_target_choice_ = 0;
    link_scroll_line_ = 0;
}

void TelegramUi::open_reaction_picker() {
    if (!message_actions_open_ || !selected_message_reactable()) return;
    delete_confirmation_open_ = false;
    close_link_viewer();
    forward_picker_open_ = false;
    reaction_picker_open_ = true;
    reaction_choice_ = 0;
}

void TelegramUi::close_reaction_picker() {
    reaction_picker_open_ = false;
    reaction_choice_ = 0;
}

void TelegramUi::open_forward_picker() {
    const Message* message = selected_message();
    if (!selected_message_forwardable() || message == nullptr) return;
    const std::vector<std::size_t> targets = forward_targets();
    if (targets.empty()) {
        close_message_actions();
        return;
    }
    forward_picker_open_ = true;
    forward_source_dialog_index_ = model_.selected_dialog;
    forward_source_message_id_ = message->id;
    forward_target_choice_ = 0;
    delete_confirmation_open_ = false;
    close_link_viewer();
}

void TelegramUi::close_forward_picker() {
    forward_picker_open_ = false;
    forward_source_dialog_index_ = 0;
    forward_source_message_id_ = 0;
    forward_target_choice_ = 0;
}

void TelegramUi::start_confirmed_edit() {
    const Message* message = selected_message();
    if (!selected_message_editable() || message == nullptr) return;
    DraftState replacement;
    replacement.text = message->text;
    replacement.cursor = utf8_codepoint_count(replacement.text);
    replacement.layout = likely_layout(replacement.text);
    editing_original_=*message;
    for(const auto& entity:message->entities) {
        // The UTF-16 range is validated by DraftEditor; recover the exact alt.
        std::size_t offset=0;std::int32_t units=0;std::string alt;
        while(offset<message->text.size() && units<entity.offset+entity.length) {
            const auto cp=utf8_decode(message->text,offset);
            if(!cp.valid || !cp.width) break;
            if(units>=entity.offset) alt.append(message->text,offset,cp.width);
            units+=cp.value>0xffff?2:1;offset+=cp.width;
        }
        replacement.entities.push_back({entity.offset,entity.length,entity.related_id,
            entity.kind==MessageEntityKind::CustomEmoji?alt:entity.data,entity.kind,entity.collapsed});
    }
    if(!DraftEditor::valid_state(replacement)){voice_error_="This message formatting cannot be edited";return;}
    close_message_actions();
    clear_reply();
    open_composer(&replacement);
    editing_message_id_ = static_cast<std::int32_t>(message->id);
}

void TelegramUi::start_reply() {
    if (!model_.can_compose) return;
    const Message* message = selected_message();
    if (message == nullptr || message->id <= 0 ||
        message->id > std::numeric_limits<std::int32_t>::max()) {
        return;
    }
    reply_to_message_id_ = static_cast<std::int32_t>(message->id);
    open_composer();
}

void TelegramUi::send_composer() {
    if (!model_.can_compose || submission_waiting_) return;
    if (editing_message_id_ > 0) {
        if ((!editor_.has_text() && editing_original_.media.kind==MediaKind::None) ||
            model_.confirmed_edit_pending) return;
        UiAction action;
        action.type = UiActionType::EditConfirmedMessage;
        action.dialog_index = model_.selected_dialog;
        action.value = editing_message_id_;
        action.draft = editor_.text();
        action.topic_id=model_.active_topic_id;
        action.dialog_id=selected_dialog_id();
        action.message_entities=editor_.message_entities();
        editing_submitted_text_=action.draft;editing_submitted_entities_=editor_.entities();
        queue(std::move(action));
        return;
    }
    if (!editor_.has_text()) {
        start_voice_recording();
        return;
    }
    const DraftState composed = composer_snapshot();
    const std::string text = composed.text;
    store_draft(editor_dialog_id_, composed);
    // The input survives rejection; complete_action clears it after SD commit.
    submission_waiting_ = true;
    UiAction action;
    action.type = UiActionType::Compose;
    action.draft = text;
    action.entities = composed.entities;
    action.reply_to_message_id = reply_to_message_id_;
    action.topic_id = model_.active_topic_id;
    queue(std::move(action));
}

void TelegramUi::start_voice_recording() {
    if (editor_mode_ != EditorMode::Message || editing_message_id_ > 0 ||
        editor_.has_text() ||
        !model_.can_compose || voice_recording_open_ || voice_preview_open_) {
        return;
    }
    stop_audio_player();
    voice_error_.clear();
    static std::uint32_t sequence = 0;
    ++sequence;
    const std::string path =
        "sdmc:/3ds/telegram-3ds/voice/voice-" +
        std::to_string(model_.account_id) + "-" +
        std::to_string(selected_dialog_id()) + "-" +
        std::to_string(osGetTime()) + "-" + std::to_string(sequence) +
        ".ogg";
    std::string error;
    if (!start_voice_recorder(path, error)) {
        voice_error_ = error.empty() ? "The microphone is unavailable" : error;
        return;
    }
    voice_recording_open_ = true;
    recording_activity_us_ = 0; publish_activity(2);
}

void TelegramUi::finish_voice_recording() {
    if (!voice_recording_open_) return;
    publish_activity(0);
    VoiceRecordingResult result;
    std::string error;
    voice_recording_open_ = false;
    if (!finish_voice_recorder(result, error)) {
        voice_error_ = error.empty() ? "Recording could not be saved" : error;
        return;
    }
    voice_preview_ = std::move(result);
    voice_preview_open_ = true;
    voice_error_.clear();
}

void TelegramUi::cancel_voice_recording_flow() {
    if (voice_recording_open_) publish_activity(0);
    if (voice_recording_open_ || voice_recorder_is_active()) {
        cancel_voice_recorder();
    }
    voice_recording_open_ = false;
}

void TelegramUi::discard_voice_preview() {
    if (!voice_preview_.path.empty()) {
        if (audio_player_is_playing(voice_preview_.path)) stop_audio_player();
        discard_voice_recording(voice_preview_.path);
    }
    voice_preview_ = {};
    voice_preview_open_ = false;
}

void TelegramUi::send_voice_preview() {
    if (submission_waiting_ || !voice_preview_open_ || voice_preview_.path.empty() ||
        !model_.can_compose) {
        return;
    }
    if (audio_player_is_playing(voice_preview_.path)) stop_audio_player();
    UiAction action;
    action.type = UiActionType::ComposeVoice;
    action.path = voice_preview_.path;
    action.media_duration = voice_preview_.duration;
    action.media_waveform = voice_preview_.waveform;
    action.media_checksum = voice_preview_.md5_checksum;
    action.reply_to_message_id = reply_to_message_id_;
    action.topic_id = model_.active_topic_id;
    submission_waiting_ = true;
    voice_error_.clear();
    queue(std::move(action));
}

void TelegramUi::handle_voice_input(u32 down,
                                    const touchPosition& touch) {
    if (voice_recording_open_) {
        if (down & KEY_B) {
            cancel_voice_recording_flow();
            voice_error_.clear();
        } else if (down & (KEY_A | KEY_Y)) {
            finish_voice_recording();
        } else if (down & KEY_TOUCH && touch.py >= 190 && touch.py < 228) {
            if (touch.px < 160) {
                cancel_voice_recording_flow();
                voice_error_.clear();
            } else {
                finish_voice_recording();
            }
        }
        return;
    }
    if (!voice_preview_open_) return;
    if (down & KEY_B) {
        discard_voice_preview();
    } else if (down & KEY_A) {
        if (toggle_audio_player(voice_preview_.path)) {
            voice_error_.clear();
        } else {
            voice_error_ = audio_player_last_error();
        }
    } else if (down & KEY_X) {
        discard_voice_preview();
        start_voice_recording();
    } else if (down & KEY_Y) {
        send_voice_preview();
    } else if (down & KEY_TOUCH) {
        // Bands follow draw_voice_preview_bottom: waveform card 44..130,
        // A/X row 138..172, B/Y row 190..228.
        if (touch.py >= 190 && touch.py < 228) {
            if (touch.px < 160)
                discard_voice_preview();
            else
                send_voice_preview();
        } else if (touch.py >= 138 && touch.py < 172 && touch.px >= 164) {
            discard_voice_preview();
            start_voice_recording();
        } else if ((touch.py >= 44 && touch.py < 130) ||
                   (touch.py >= 138 && touch.py < 172)) {
            if (toggle_audio_player(voice_preview_.path)) {
                voice_error_.clear();
            } else {
                voice_error_ = audio_player_last_error();
            }
        }
    }
}

void TelegramUi::open_attachment_picker() {
    if (editor_mode_ != EditorMode::Message || editing_message_id_ > 0 ||
        !model_.can_compose) {
        return;
    }
    close_sticker_picker();
    attachment_sources_ = app::upload::scan(
        {"sdmc:/DCIM", "sdmc:/3ds/telegram-3ds/uploads"});

    // A downloaded photo in the current retained history is a legitimate
    // "recent media" source even when it did not originate in Nintendo's
    // camera folder.
    for (const Message& message : model_.messages) {
        if (message.media.kind != MediaKind::Photo ||
            message.media.transfer_state != MediaTransferState::Ready ||
            message.media.local_path.empty()) {
            continue;
        }
        const auto duplicate = std::find_if(
            attachment_sources_.begin(), attachment_sources_.end(),
            [&message](const app::upload::SourceFile& source) {
                return source.path == message.media.local_path;
            });
        if (duplicate != attachment_sources_.end()) continue;
        app::upload::SourceFile source;
        std::string ignored;
        if (!app::upload::inspect(message.media.local_path, source, ignored) ||
            !source.photo) {
            continue;
        }
        source.name = !message.media.file_name.empty()
                          ? message.media.file_name
                          : "Telegram photo " + std::to_string(message.id) +
                                (source.mime_type == "image/png" ? ".png"
                                                                  : ".jpg");
        attachment_sources_.push_back(std::move(source));
    }
    attachment_picker_open_ = true;
    attachment_preview_open_ = false;
    attachment_photos_ = true;
    attachment_selected_ = 0;
    attachment_error_.clear();
    rebuild_attachment_filter();
}

void TelegramUi::close_attachment_picker() {
    attachment_picker_open_ = false;
    attachment_preview_open_ = false;
    attachment_sources_.clear();
    attachment_visible_.clear();
    attachment_selected_ = 0;
    attachment_error_.clear();
}

void TelegramUi::open_sticker_picker() {
    if (editor_mode_ != EditorMode::Message || editing_message_id_ > 0 ||
        !model_.can_compose) {
        return;
    }
    close_attachment_picker();
    sticker_picker_open_ = true;
    sticker_tab_ = StickerPickerTab::Recent;
    sticker_pack_open_ = false;
    if (model_.recent_stickers.empty()) {
        sticker_selected_ = 0;
    } else {
        sticker_selected_ =
            std::min(sticker_selected_, model_.recent_stickers.size() - 1);
    }
    // A cached result is drawn immediately; the controller refreshes it in
    // the background and keeps the cache when Telegram reports not-modified.
    queue({UiActionType::LoadRecentStickers, 0, {}});
}

void TelegramUi::close_sticker_picker() {
    sticker_picker_open_ = false;
    sticker_tab_ = StickerPickerTab::Recent;
    sticker_selected_ = 0;
    sticker_pack_open_ = false;
    sticker_pack_selected_ = 0;
}

void TelegramUi::open_selected_sticker_pack() {
    if (sticker_tab_ == StickerPickerTab::CustomEmoji) {
        if (sticker_pack_selected_ >= custom_emoji_pack_row_count()) return;
        sticker_pack_open_ = true;
        sticker_selected_ = 0;
        if (selected_custom_emoji_pack_is_chat()) return;
        const std::size_t pack_index =
            sticker_pack_selected_ -
            (custom_emoji_chat_pack_present() ? 1U : 0U);
        UiAction action{UiActionType::OpenStickerPack, pack_index, {}};
        action.value = static_cast<std::int32_t>(
            StickerPickerTab::CustomEmoji);
        queue(std::move(action));
        return;
    }
    if (sticker_tab_ != StickerPickerTab::Packs ||
        sticker_pack_selected_ >= model_.installed_sticker_packs.size()) {
        return;
    }
    sticker_pack_open_ = true;
    sticker_selected_ = 0;
    UiAction action{UiActionType::OpenStickerPack, sticker_pack_selected_, {}};
    action.value = static_cast<std::int32_t>(StickerPickerTab::Packs);
    queue(std::move(action));
}

void TelegramUi::close_sticker_pack() {
    sticker_pack_open_ = false;
    sticker_selected_ = 0;
}

const std::vector<MessageMedia>& TelegramUi::picker_stickers() const {
    static const std::vector<MessageMedia> kEmpty;
    if (sticker_tab_ == StickerPickerTab::CustomEmoji) {
        if (!sticker_pack_open_) return kEmpty;
        if (selected_custom_emoji_pack_is_chat()) {
            return custom_emoji_picker_media_;
        }
        const std::size_t leading =
            custom_emoji_chat_pack_present() ? 1U : 0U;
        if (sticker_pack_selected_ < leading) return kEmpty;
        const std::size_t pack_index = sticker_pack_selected_ - leading;
        if (pack_index >= model_.installed_custom_emoji_packs.size()) {
            return kEmpty;
        }
        const StickerPack& selected =
            model_.installed_custom_emoji_packs[pack_index];
        return model_.opened_sticker_pack_id == selected.id
                   ? model_.opened_sticker_pack
                   : kEmpty;
    }
    if (sticker_tab_ == StickerPickerTab::Favorites) {
        return model_.favorite_stickers;
    }
    if (sticker_tab_ == StickerPickerTab::Packs) {
        if (!sticker_pack_open_ ||
            sticker_pack_selected_ >= model_.installed_sticker_packs.size()) {
            return kEmpty;
        }
        const StickerPack& selected =
            model_.installed_sticker_packs[sticker_pack_selected_];
        return model_.opened_sticker_pack_id == selected.id
                   ? model_.opened_sticker_pack
                   : kEmpty;
    }
    return model_.recent_stickers;
}

bool TelegramUi::picker_stickers_loading() const {
    if (sticker_tab_ == StickerPickerTab::CustomEmoji) {
        if (!sticker_pack_open_) return model_.custom_emoji_packs_loading;
        if (selected_custom_emoji_pack_is_chat()) {
            return model_.custom_emoji_loading;
        }
        const std::size_t leading =
            custom_emoji_chat_pack_present() ? 1U : 0U;
        if (sticker_pack_selected_ < leading) return false;
        const std::size_t pack_index = sticker_pack_selected_ - leading;
        if (pack_index >= model_.installed_custom_emoji_packs.size()) {
            return true;
        }
        return model_.opened_sticker_pack_loading ||
               model_.opened_sticker_pack_id !=
                   model_.installed_custom_emoji_packs[pack_index].id;
    }
    if (sticker_tab_ == StickerPickerTab::Favorites) {
        return model_.favorite_stickers_loading;
    }
    if (sticker_tab_ == StickerPickerTab::Packs) {
        if (!sticker_pack_open_) return model_.sticker_packs_loading;
        if (sticker_pack_selected_ >= model_.installed_sticker_packs.size()) {
            return true;
        }
        return model_.opened_sticker_pack_loading ||
               model_.opened_sticker_pack_id !=
                   model_.installed_sticker_packs[sticker_pack_selected_].id;
    }
    return model_.stickers_loading;
}

void TelegramUi::select_sticker_tab(StickerPickerTab tab) {
    if (sticker_tab_ == tab) return;
    sticker_tab_ = tab;
    sticker_pack_open_ = false;
    if (tab == StickerPickerTab::Packs ||
        tab == StickerPickerTab::CustomEmoji) {
        const std::size_t count = tab == StickerPickerTab::Packs
                                      ? model_.installed_sticker_packs.size()
                                      : custom_emoji_pack_row_count();
        sticker_pack_selected_ = count == 0
                                     ? 0
                                     : std::min(sticker_pack_selected_,
                                                count - 1);
        queue({tab == StickerPickerTab::Packs
                   ? UiActionType::LoadStickerPacks
                   : UiActionType::LoadCustomEmojiPacks,
               0, {}});
        return;
    }
    const std::vector<MessageMedia>& stickers = picker_stickers();
    sticker_selected_ = stickers.empty()
                            ? 0
                            : std::min(sticker_selected_, stickers.size() - 1);
    queue({tab == StickerPickerTab::Favorites
               ? UiActionType::LoadFavedStickers
               : UiActionType::LoadRecentStickers,
           0, {}});
}

void TelegramUi::send_sticker() {
    if (submission_waiting_) return;
    if (sticker_tab_ == StickerPickerTab::CustomEmoji) {
        insert_custom_emoji();
        return;
    }
    const std::vector<MessageMedia>& stickers = picker_stickers();
    if (!model_.can_compose || sticker_selected_ >= stickers.size()) {
        return;
    }
    UiAction action;
    action.type = UiActionType::ComposeSticker;
    action.dialog_index = sticker_selected_;
    action.value = static_cast<std::int32_t>(sticker_tab_);
    action.reply_to_message_id = reply_to_message_id_;
    action.topic_id = model_.active_topic_id;
    submission_waiting_ = true;
    queue(std::move(action));
}

void TelegramUi::insert_custom_emoji() {
    const std::vector<MessageMedia>& emoji_documents = picker_stickers();
    if (!model_.can_compose || sticker_selected_ >= emoji_documents.size()) {
        return;
    }
    const MessageMedia& emoji = emoji_documents[sticker_selected_];
    if (emoji.id == 0 || emoji.alt.empty() ||
        !editor_.insert_custom_emoji(emoji.alt, emoji.id)) {
        return;
    }
    store_draft(editor_dialog_id_, composer_snapshot());
    close_sticker_picker();
}

bool TelegramUi::custom_emoji_chat_pack_present() const {
    return !custom_emoji_picker_media_.empty();
}

std::size_t TelegramUi::custom_emoji_pack_row_count() const {
    return model_.installed_custom_emoji_packs.size() +
           (custom_emoji_chat_pack_present() ? 1U : 0U);
}

bool TelegramUi::selected_custom_emoji_pack_is_chat() const {
    return sticker_tab_ == StickerPickerTab::CustomEmoji &&
           custom_emoji_chat_pack_present() && sticker_pack_selected_ == 0;
}

void TelegramUi::refresh_custom_emoji_picker() {
    if (custom_emoji_picker_revision_ == model_.custom_emoji_revision) {
        if (sticker_tab_ == StickerPickerTab::CustomEmoji &&
            !sticker_pack_open_) {
            const std::size_t rows = custom_emoji_pack_row_count();
            sticker_pack_selected_ =
                rows == 0 ? 0 : std::min(sticker_pack_selected_, rows - 1);
        }
        return;
    }
    custom_emoji_picker_revision_ = model_.custom_emoji_revision;
    custom_emoji_picker_media_.clear();
    custom_emoji_picker_media_.reserve(model_.custom_emoji_documents.size());
    for (const CustomEmojiAsset& asset : model_.custom_emoji_documents) {
        if (asset.document_id == 0 || asset.media.alt.empty()) continue;
        MessageMedia media = asset.media;
        // The entity references the document id, not an access hash or the
        // synthetic preview-message id used by the grid renderer.
        media.id = asset.document_id;
        custom_emoji_picker_media_.push_back(std::move(media));
    }
    if (sticker_tab_ == StickerPickerTab::CustomEmoji) {
        const std::size_t rows = custom_emoji_pack_row_count();
        sticker_pack_selected_ = rows == 0
                                     ? 0
                                     : std::min(sticker_pack_selected_, rows - 1);
        if (sticker_pack_open_) {
            const std::vector<MessageMedia>& documents = picker_stickers();
            sticker_selected_ = documents.empty()
                                    ? 0
                                    : std::min(sticker_selected_,
                                               documents.size() - 1);
        }
    }
}

void TelegramUi::toggle_sticker_favorite() {
    if (sticker_tab_ == StickerPickerTab::CustomEmoji) return;
    const std::vector<MessageMedia>& stickers = picker_stickers();
    if (sticker_selected_ >= stickers.size()) return;
    queue({UiActionType::ToggleStickerFavorite, sticker_selected_, {},
           static_cast<std::int32_t>(sticker_tab_)});
}

void TelegramUi::rebuild_attachment_filter() {
    attachment_visible_.clear();
    for (std::size_t index = 0; index < attachment_sources_.size(); ++index) {
        if (!attachment_photos_ || attachment_sources_[index].photo) {
            attachment_visible_.push_back(index);
        }
    }
    if (attachment_visible_.empty()) {
        attachment_selected_ = 0;
    } else {
        attachment_selected_ =
            std::min(attachment_selected_, attachment_visible_.size() - 1);
    }
}

const app::upload::SourceFile* TelegramUi::selected_attachment() const {
    if (!attachment_picker_open_ ||
        attachment_selected_ >= attachment_visible_.size()) {
        return nullptr;
    }
    const std::size_t source_index =
        attachment_visible_[attachment_selected_];
    return source_index < attachment_sources_.size()
               ? &attachment_sources_[source_index]
               : nullptr;
}

void TelegramUi::preview_attachment() {
    const app::upload::SourceFile* source = selected_attachment();
    if (source == nullptr) return;
    app::upload::SourceFile refreshed;
    if (!app::upload::inspect(source->path, refreshed, attachment_error_)) {
        attachment_preview_open_ = false;
        return;
    }
    // Keep the human-facing recent-media name when the managed cache path
    // itself ends in .bin.
    refreshed.name = source->name;
    attachment_sources_[attachment_visible_[attachment_selected_]] =
        std::move(refreshed);
    attachment_preview_open_ = true;
    attachment_error_.clear();
}

void TelegramUi::send_attachment() {
    const app::upload::SourceFile* source = selected_attachment();
    if (source == nullptr || !attachment_preview_open_) return;
    UiAction action;
    action.type = UiActionType::ComposeAttachment;
    action.draft = editor_.text();
    action.entities = editor_.entities();
    action.path = source->path;
    action.value = static_cast<std::int32_t>(
        attachment_photos_ ? MediaKind::Photo : MediaKind::File);
    action.reply_to_message_id = reply_to_message_id_;
    action.topic_id = model_.active_topic_id;
    store_draft(editor_dialog_id_, composer_snapshot());
    submission_waiting_ = true;
    close_attachment_picker();
    queue(std::move(action));
}

void TelegramUi::handle_attachment_input(u32 down, u32 held,
                                         const touchPosition& touch) {
    if (attachment_preview_open_) {
        if (down & KEY_B) {
            attachment_preview_open_ = false;
        } else if (down & KEY_Y) {
            send_attachment();
        } else if (down & KEY_TOUCH && touch.py >= 182 && touch.py < 214) {
            if (touch.px < 160)
                attachment_preview_open_ = false;
            else
                send_attachment();
        }
        return;
    }
    if (down & KEY_B) {
        close_attachment_picker();
        return;
    }
    if (down & KEY_X) {
        if (attachment_photos_) {
            attachment_photos_ = false;
            attachment_selected_ = 0;
            attachment_error_.clear();
            rebuild_attachment_filter();
        } else {
            close_attachment_picker();
            open_sticker_picker();
        }
        return;
    }
    if ((down & (KEY_A | KEY_Y)) != 0) {
        preview_attachment();
        return;
    }
    if (!attachment_visible_.empty()) {
        if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
            if (attachment_selected_ > 0) --attachment_selected_;
            return;
        }
        if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
            attachment_selected_ = std::min(
                attachment_selected_ + 1, attachment_visible_.size() - 1);
            return;
        }
        if (down & KEY_L) {
            attachment_selected_ = attachment_selected_ > 5
                                       ? attachment_selected_ - 5
                                       : 0;
            return;
        }
        if (down & KEY_R) {
            attachment_selected_ = std::min(
                attachment_selected_ + 5, attachment_visible_.size() - 1);
            return;
        }
    }
    if (!(down & KEY_TOUCH)) return;
    if (touch.py >= 8 && touch.py < 36) {
        const bool photos = touch.px < 160;
        if (photos != attachment_photos_) {
            attachment_photos_ = photos;
            attachment_selected_ = 0;
            attachment_error_.clear();
            rebuild_attachment_filter();
        }
        return;
    }
    if (touch.py < 43 || touch.py >= 198 || attachment_visible_.empty()) {
        return;
    }
    const std::size_t first = attachment_selected_ < 5
                                  ? 0
                                  : attachment_selected_ - 4;
    const std::size_t row = static_cast<std::size_t>((touch.py - 43) / 31);
    const std::size_t item = first + row;
    if (item < attachment_visible_.size()) {
        if (item == attachment_selected_)
            preview_attachment();
        else
            attachment_selected_ = item;
    }
}

void TelegramUi::handle_sticker_input(u32 down, u32 held,
                                      const touchPosition& touch) {
    if (down & KEY_B) {
        if ((sticker_tab_ == StickerPickerTab::Packs ||
             sticker_tab_ == StickerPickerTab::CustomEmoji) &&
            sticker_pack_open_) {
            close_sticker_pack();
            return;
        }
        close_sticker_picker();
        return;
    }
    if (down & KEY_X) {
        close_sticker_picker();
        open_attachment_picker();
        return;
    }
    if (down & KEY_L) {
        select_sticker_tab(previous_sticker_tab(sticker_tab_));
        return;
    }
    if (down & KEY_R) {
        select_sticker_tab(next_sticker_tab(sticker_tab_));
        return;
    }

    const bool browsing_packs =
        (sticker_tab_ == StickerPickerTab::Packs ||
         sticker_tab_ == StickerPickerTab::CustomEmoji) &&
        !sticker_pack_open_;
    if (browsing_packs) {
        const std::size_t total =
            sticker_tab_ == StickerPickerTab::CustomEmoji
                ? custom_emoji_pack_row_count()
                : model_.installed_sticker_packs.size();
        if (total == 0) {
            sticker_pack_selected_ = 0;
        } else if (sticker_pack_selected_ >= total) {
            sticker_pack_selected_ = total - 1;
        }
        if (down & (KEY_A | KEY_Y)) {
            open_selected_sticker_pack();
            return;
        }
        if (total != 0) {
            if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
                if (sticker_pack_selected_ > 0) --sticker_pack_selected_;
                return;
            }
            if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
                sticker_pack_selected_ = std::min(sticker_pack_selected_ + 1,
                                                  total - 1);
                return;
            }
        }
        if (!(down & KEY_TOUCH)) return;
        if (touch.py >= 24 && touch.py < 50) {
            const std::size_t tab = std::min<std::size_t>(
                static_cast<std::size_t>(touch.px / 80), 3);
            select_sticker_tab(static_cast<StickerPickerTab>(tab));
            return;
        }
        if (touch.py < 55 || touch.py >= 191 || total == 0) return;
        const std::size_t first = r::page_first(sticker_pack_selected_, total, 4);
        const std::size_t row = static_cast<std::size_t>((touch.py - 55) / 34);
        const std::size_t index = first + row;
        if (index >= total) return;
        if (index == sticker_pack_selected_)
            open_selected_sticker_pack();
        else
            sticker_pack_selected_ = index;
        return;
    }

    const std::vector<MessageMedia>& stickers = picker_stickers();
    const std::size_t total = stickers.size();
    if (total == 0) {
        sticker_selected_ = 0;
    } else if (sticker_selected_ >= total) {
        sticker_selected_ = total - 1;
    }
    if (down & (KEY_A | KEY_Y)) {
        send_sticker();
        return;
    }
    if (down & KEY_SELECT &&
        sticker_tab_ != StickerPickerTab::CustomEmoji) {
        toggle_sticker_favorite();
        return;
    }
    if (total != 0) {
        if (repeated(down, held, KEY_UP | KEY_CPAD_UP)) {
            sticker_selected_ = sticker_selected_ >= 4
                                    ? sticker_selected_ - 4
                                    : sticker_selected_;
            return;
        }
        if (repeated(down, held, KEY_DOWN | KEY_CPAD_DOWN)) {
            sticker_selected_ = std::min(sticker_selected_ + 4, total - 1);
            return;
        }
        if (repeated(down, held, KEY_LEFT | KEY_CPAD_LEFT)) {
            if (sticker_selected_ > 0) --sticker_selected_;
            return;
        }
        if (repeated(down, held, KEY_RIGHT | KEY_CPAD_RIGHT)) {
            sticker_selected_ =
                std::min(sticker_selected_ + 1, total - 1);
            return;
        }
    }
    if (!(down & KEY_TOUCH)) return;
    if (touch.py >= 24 && touch.py < 50) {
        const std::size_t tab = std::min<std::size_t>(
            static_cast<std::size_t>(touch.px / 80), 3);
        select_sticker_tab(static_cast<StickerPickerTab>(tab));
        return;
    }
    if (total == 0) return;
    const std::size_t first = r::page_first(sticker_selected_, total, 12);
    constexpr int kGridLeft = 10;
    constexpr int kGridTop = 54;
    constexpr int kGridWidth = 75;
    constexpr int kGridHeight = 48;
    if (touch.px < kGridLeft || touch.px >= kGridLeft + 4 * kGridWidth ||
        touch.py < kGridTop || touch.py >= kGridTop + 3 * kGridHeight) {
        return;
    }
    const std::size_t column =
        static_cast<std::size_t>((touch.px - kGridLeft) / kGridWidth);
    const std::size_t row =
        static_cast<std::size_t>((touch.py - kGridTop) / kGridHeight);
    const std::size_t index = first + row * 4 + column;
    if (index >= total) return;
    if (index == sticker_selected_)
        send_sticker();
    else
        sticker_selected_ = index;
}

void TelegramUi::publish_search() {
    queue({UiActionType::FilterContacts, 0, editor_.text()});
}

void TelegramUi::store_draft(std::int64_t dialog_id, const DraftState& draft, bool cloud) {
    if (cloud && editor_mode_ == EditorMode::Message && editing_message_id_ == 0 && dialog_id == editor_dialog_id_) {
        publish_cloud_draft(UiActionType::UpdateDraft, draft);
        draft_cloud_pending_ = false;
        draft_cloud_us_ = static_cast<std::uint64_t>(platform::monotonic_time_microseconds());
    } else if (!cloud) draft_cloud_pending_ = true;
    const auto found = drafts_.find(dialog_id);
    if (found != drafts_.end() && found->second.text == draft.text &&
        found->second.cursor == draft.cursor &&
        found->second.layout == draft.layout &&
        found->second.entities == draft.entities &&
        found->second.reply_to_message_id == draft.reply_to_message_id) {
        return;
    }
    drafts_[dialog_id] = draft;
    persist_drafts();
}

void TelegramUi::forget_draft(std::int64_t dialog_id) {
    if (drafts_.erase(dialog_id) != 0) persist_drafts();
}

void TelegramUi::persist_drafts() {
    const auto account = model_.account_id != 0 ? model_.account_id : last_account_id_;
    if (!draft_path_.empty() && account != 0) (void)save_drafts(draft_path_, drafts_, account);
    refresh_settings_local_stats();
}

std::string TelegramUi::recent_emoji_path(std::int64_t account) const {
    return preferences_path_.empty()||account==0 ? std::string{} :
        preferences_path_+".emoji-"+std::to_string(account);
}

void TelegramUi::persist_recent_emoji() {
    if(recent_emoji_dirty_ && save_recent_emoji(recent_emoji_path(last_account_id_),recent_emoji_))
        recent_emoji_dirty_=false;
}

void TelegramUi::activate_editor_key() {
    const bool emoji=editor_mode_==EditorMode::Message && editor_.emoji_picker_active() &&
                     editor_.focus_row()<DraftEditor::kEmojiRows;
    const std::string value=emoji ? editor_.key_label(editor_.focus_row(),editor_.focus_column()) : "";
    if(editor_.activate_focused() && emoji)
        recent_emoji_dirty_|=remember_emoji(recent_emoji_,value);
}

void TelegramUi::persist_preferences() {
    if (!preferences_path_.empty()) {
        (void)save_preferences(preferences_path_, preferences_);
    }
}

void TelegramUi::refresh_settings_local_stats() {
    settings_stats_ = {};
    settings_stats_.draft_count = drafts_.size();
    if (!draft_path_.empty()) {
        struct stat file_status {};
        if (stat(draft_path_.c_str(), &file_status) == 0) {
            settings_stats_.draft_bytes =
                static_cast<std::int64_t>(file_status.st_size);
        }
    }
}

SettingsLocalStats TelegramUi::settings_local_stats() const {
    return settings_stats_;
}

void TelegramUi::shutdown() {
    cancel_voice_recording_flow();
    discard_voice_preview();
    if (editor_mode_ == EditorMode::Message) close_composer(true);
    persist_preferences();
}

void TelegramUi::checkpoint_draft() {
    persist_recent_emoji();
    if (voice_recording_open_) {
        cancel_voice_recording_flow();
        voice_error_ = "Recording stopped while the console was closed";
    }
    if (editor_mode_ == EditorMode::Message && editing_message_id_ == 0) {
        if (editor_.has_text()) store_draft(editor_dialog_id_, composer_snapshot());
        else { forget_draft(editor_dialog_id_); publish_cloud_draft(UiActionType::UpdateDraft, {}); }
    }
    persist_preferences();
}

std::int32_t TelegramUi::history_retention_days() const {
    return ui::history_retention_days(preferences_);
}

bool TelegramUi::selected_message_actionable() const {
    const Message* message = selected_message();
    if (!message || message->sponsored || !message->outgoing) return false;
    const bool cancellable_upload =
        (message->media.kind == MediaKind::Photo ||
         message->media.kind == MediaKind::File ||
         message->media.kind == MediaKind::Voice) &&
        (message->media.transfer_state == MediaTransferState::Preparing ||
         message->media.transfer_state == MediaTransferState::Uploading);
    return cancellable_upload || message->state == MessageState::Queued ||
           message->state == MessageState::Failed ||
           message->state == MessageState::Unknown;
}

bool TelegramUi::selected_message_manageable() const {
    const Message* message = selected_message();
    return model_.can_compose && message != nullptr && message->outgoing &&
           message->state == MessageState::Confirmed && !message->service && !message->sponsored &&
           message->id > 0 &&
           message->id <= std::numeric_limits<std::int32_t>::max();
}

bool TelegramUi::selected_message_editable() const {
    const auto* message=selected_message();
    if(!selected_message_manageable() || !message) return false;
    return message->media.kind==MediaKind::None ? (!message->text.empty() && !message->poll.id &&
        !message->contact.present && !message->location.present) :
        message->media.kind!=MediaKind::Sticker && message->media.kind!=MediaKind::VideoNote;
}
MessageActions TelegramUi::message_actions() const {
    const auto* message=selected_message();
    if (message && message->sponsored) return {};
    return {selected_message_has_link(),selected_message_reactable(),selected_message_forwardable(),
        selected_message_editable(),selected_message_manageable(),
        message && message->reply_to_message_id>0,
        message && (message->poll.id || message->contact.present || message->location.present ||
                    !message->reply_markup.rows.empty()),
        message && message_has_spoiler(*message), message && layout_.spoilers.revealed(*message),
        message && message_has_collapsed_quote(*message), message && layout_.quotes.revealed(*message)};
}

bool TelegramUi::selected_message_forwardable() const {
    const Message* message = selected_message();
    return model_.can_forward && message != nullptr &&
           message->state == MessageState::Confirmed && !message->service && !message->sponsored &&
           !message->no_forwards && message->id > 0 &&
           message->id <= std::numeric_limits<std::int32_t>::max() &&
           !forward_targets().empty();
}

bool TelegramUi::selected_message_reactable() const {
    const Message* message = selected_message();
    return model_.can_react && message != nullptr &&
           message->state == MessageState::Confirmed && !message->service && !message->sponsored &&
           message->id > 0 &&
           message->id <= std::numeric_limits<std::int32_t>::max();
}

bool TelegramUi::selected_message_has_link() const {
    const Message* message = selected_message();
    return message != nullptr && !message->sponsored && !message_links(*message, layout_.spoilers.revealed(*message)).empty();
}

bool TelegramUi::selected_message_has_chosen_reaction() const {
    const Message* message = selected_message();
    if (message == nullptr) return false;
    return std::any_of(message->reactions.begin(), message->reactions.end(),
                       [](const MessageReaction& reaction) {
                           return reaction.chosen;
                       });
}

std::vector<std::size_t> TelegramUi::forward_targets() const {
    std::vector<std::size_t> targets;
    if (!model_.chat_open || model_.selected_dialog >= model_.dialogs.size()) {
        return targets;
    }
    for (std::size_t index = 0; index < model_.dialogs.size(); ++index) {
        if (index == model_.selected_dialog || !model_.dialogs[index].writable) {
            continue;
        }
        targets.push_back(index);
    }
    return targets;
}

const Message* TelegramUi::selected_message() const {
    if (message_actions_open_ && action_message_id_ != 0) {
        if (selected_dialog_id() != action_dialog_id_ ||
            model_.active_topic_id != action_topic_id_) return nullptr;
        const auto found = std::find_if(model_.messages.begin(), model_.messages.end(),
            [this](const Message& message) { return message.id == action_message_id_; });
        return found == model_.messages.end() ? nullptr : &*found;
    }
    return focused_message_ < model_.messages.size()
               ? &model_.messages[focused_message_]
               : nullptr;
}

const Message* TelegramUi::media_viewer_message() const {
    if (!media_viewer_open_ || media_viewer_message_id_ == 0) return nullptr;
    const auto found = std::find_if(
        model_.messages.begin(), model_.messages.end(),
        [this](const Message& message) {
            return message.id == media_viewer_message_id_;
        });
    return found == model_.messages.end() ? nullptr : &*found;
}

std::int64_t TelegramUi::selected_dialog_id() const {
    return model_.selected_dialog < model_.dialogs.size()
               ? model_.dialogs[model_.selected_dialog].id
               : 0;
}

bool TelegramUi::take_action(UiAction& action) {
    if (action_queue_.empty()) return false;
    action = std::move(action_queue_.front());
    action_queue_.pop_front();
    return true;
}

void TelegramUi::complete_action(const UiAction& action, bool accepted) {
    const bool text = action.type == UiActionType::Compose ||
                      action.type == UiActionType::ComposeAttachment;
    const bool voice = action.type == UiActionType::ComposeVoice;
    const bool sticker = action.type == UiActionType::ComposeSticker;
    if (!text && !voice && !sticker) return;
    submission_waiting_ = false;
    if (!accepted) return;
    publish_activity(0);
    if (text) {
        publish_cloud_draft(UiActionType::EndDraft, {});
        forget_draft(editor_dialog_id_);
        editor_.clear();
        publish_cloud_draft(UiActionType::BeginDraft, {});
        // Clearing the field is not enough: the composer covers the screen, so
        // leaving it open after a send hides the very message that was just
        // sent. Close it and return to the newest message, which is what
        // sending one means - the reader wants to see it land.
        editor_.close();
        editor_mode_ = EditorMode::None;
        follow_latest_ = true;
        unseen_below_ = 0;
    }
    if (voice) { voice_preview_ = {}; voice_preview_open_ = false; }
    clear_reply();
}

void TelegramUi::publish_media_viewport(const ConversationMetrics* metrics, float scroll) {
    std::array<std::int64_t, 12> ids{};
    std::size_t count = 0;
    if (metrics) {
        const auto visible = conversation_visible_range(*metrics, scroll);
        const auto first = visible.first > 2 ? visible.first - 2 : 0;
        const auto last = std::min(model_.messages.size(), visible.second + 2);
        // Visible bubbles have priority over prefetch, even with a short-row
        // fixture that fits more than the usual number on one screen.
        for (auto i = visible.first; i < visible.second && count < ids.size(); ++i)
            if (model_.messages[i].id > 0) ids[count++] = model_.messages[i].id;
        for (auto i = first; i < visible.first && count < ids.size(); ++i)
            if (model_.messages[i].id > 0) ids[count++] = model_.messages[i].id;
        for (auto i = visible.second; i < last && count < ids.size(); ++i)
            if (model_.messages[i].id > 0) ids[count++] = model_.messages[i].id;
    }
    const auto dialog = selected_dialog_id();
    if (media_viewport_account_ == model_.account_id && media_viewport_dialog_ == dialog &&
        media_viewport_topic_ == model_.active_topic_id && media_viewport_count_ == count &&
        std::equal(ids.begin(), ids.begin() + count, media_viewport_ids_.begin())) return;
    media_viewport_ids_ = ids; media_viewport_count_ = count;
    media_viewport_account_ = model_.account_id; media_viewport_dialog_ = dialog;
    media_viewport_topic_ = model_.active_topic_id;
    UiAction action{UiActionType::SetMediaViewport, model_.selected_dialog};
    action.account_id = model_.account_id; action.dialog_id = dialog; action.topic_id = model_.active_topic_id;
    action.message_ids.assign(ids.begin(), ids.begin() + count);
    queue(std::move(action));
}

void TelegramUi::after_draw() {
    if(model_.call.visible()) {
        if(preview_sticker_id_!=0) {
            preview_sticker_id_=0;UiAction action{UiActionType::PreviewSticker};action.account_id=model_.account_id;queue(std::move(action));
        }
        publish_media_viewport(nullptr,0);
        return;
    }
    AvatarDownloadRequest avatar;
    if(take_avatar_download_request(avatar)) {
        UiAction action{UiActionType::LoadAvatar};action.account_id=avatar.key.account;
        action.dialog_id=avatar.key.dialog;action.document_id=avatar.key.photo;
        action.avatar_ticket=avatar.ticket;queue(std::move(action));
    }
    if (settings_open_ && (!storage_settings_open_ || storage_settings_account_ != model_.account_id)) {
        UiAction action{UiActionType::RequestStorageStats}; action.account_id = model_.account_id;
        queue(std::move(action));
    }
    storage_settings_open_ = settings_open_; storage_settings_account_ = model_.account_id;
    const auto& stickers=picker_stickers();
    const std::int64_t preview=sticker_picker_open_&&
        sticker_selected_<stickers.size()?stickers[sticker_selected_].id:0;
    if(preview_sticker_id_!=preview||preview_sticker_account_!=model_.account_id) {
        preview_sticker_id_=preview;preview_sticker_account_=model_.account_id;
        UiAction action{UiActionType::PreviewSticker};action.document_id=preview;action.account_id=model_.account_id;queue(std::move(action));
    }
    if (!model_.chat_open || sponsored_panel_ != SponsoredPanel::None || cloud_choice_open_ || editor_mode_ != EditorMode::None ||
        settings_open_ || peer_profile_open_ || message_search_open_ || message_actions_open_ || media_viewer_open_ ||
        message_details_open_ || link_viewer_open_ || forward_picker_open_ || delete_confirmation_open_ ||
        attachment_picker_open_ || sticker_picker_open_ || voice_recording_open_ ||
        voice_preview_open_ || recovery_open_ || reaction_picker_open_ || debug_open_ ||
        format_open_ || model_.messages.empty()) {
        publish_media_viewport(nullptr, 0);
        return;
    }
    const auto& metrics = measure_conversation(model_, layout_);
    const float scroll = effective_conversation_scroll();
    publish_media_viewport(&metrics, scroll);
    after_draw_sponsored(metrics, scroll);
    std::int32_t viewed = 0;
    const auto visible = conversation_visible_range(metrics, scroll, 0.5f);
    for (std::size_t i = visible.first; i < visible.second; ++i) {
        const auto& message=model_.messages[i];
        const float bottom=metrics.offsets[i]+metrics.heights[i];
        if (!message.outgoing && message.id>0 &&
            message.id<=std::numeric_limits<std::int32_t>::max() &&
            bottom>scroll && bottom<=scroll+metrics.viewport+0.5f)
            viewed=std::max(viewed,static_cast<std::int32_t>(message.id));
    }
    const auto dialog=selected_dialog_id();
    if (visible_read_dialog_id_ != dialog || visible_read_topic_id_ != model_.active_topic_id) {
        visible_read_dialog_id_=dialog; visible_read_topic_id_=model_.active_topic_id;
        visible_read_max_id_=0;
    }
    if (viewed<=visible_read_max_id_) return;
    visible_read_max_id_=viewed;
    UiAction read{UiActionType::MarkVisibleRead,model_.selected_dialog,{},viewed};
    read.topic_id=model_.active_topic_id; read.dialog_id=dialog;
    queue(std::move(read));
}

bool TelegramUi::has_seen_notice(const IncomingNotice& notice) const {
    return !model_.call.visible() && sponsored_panel_ == SponsoredPanel::None && model_.chat_open && editor_mode_==EditorMode::None && !peer_profile_open_ && !message_search_open_ &&
        !message_actions_open_ && !media_viewer_open_ && !settings_open_ &&
        !message_details_open_ && !link_viewer_open_ && !forward_picker_open_ && !delete_confirmation_open_ &&
        !voice_recording_open_ && !voice_preview_open_ && !attachment_picker_open_ &&
        !sticker_picker_open_ && !recovery_open_ &&
        notice.dialog_id==visible_read_dialog_id_ && notice.topic_id==visible_read_topic_id_ &&
        notice.message_id<=visible_read_max_id_;
}

void TelegramUi::queue(UiAction action) {
    if (draft_sink_ && (action.type==UiActionType::BeginDraft || action.type==UiActionType::UpdateDraft ||
        action.type==UiActionType::EndDraft || action.type==UiActionType::ResolveDraft)) {
        draft_sink_(action); return;
    }
    if (action.type==UiActionType::DeleteConfirmedMessage || action.type==UiActionType::ReactToMessage ||
        action.type==UiActionType::ForwardConfirmedMessage) {
        action.dialog_id=selected_dialog_id(); action.topic_id=model_.active_topic_id;
    }
    action_queue_.push_back(std::move(action));
}

void TelegramUi::draw() const {
    begin_avatar_frame(model_.account_id,model_.avatar_cache_prefix,model_.avatar_epoch);
    const char* scene = cloud_choice_open_ || peer_profile_open_ || message_search_open_ ||
        message_details_open_ || voice_recording_open_ || voice_preview_open_ ||
        link_viewer_open_ || forward_picker_open_ ? "scene/other" :
        attachment_picker_open_ ? "scene/attachments" : sticker_picker_open_ ? "scene/stickers" :
        media_viewer_open_ ? "scene/media" : settings_open_ ? "scene/settings" :
        reaction_picker_open_ ? "scene/reactions" : editor_mode_ == EditorMode::Message ? "scene/composer" :
        message_actions_open_ ? "scene/message-menu" : model_.chat_open ? "scene/chat" : "scene/list";
    platform::ScopedSlowTrace scene_trace(scene);
    // Media bookkeeping advances once per frame, not once per eye.
    if (!stereo::second_eye()) begin_media_frame();
    if (model_.call.visible()) { draw_call(model_.call); return; }
    if (cloud_choice_open_) { draw_cloud_draft_choice(); return; }
    if (sponsored_panel_ != SponsoredPanel::None) { draw_sponsored_panel(); return; }
    const bool boot = r::is_boot_surface(model_) || is_auth_phase(model_.phase);
    const bool login_qr = is_login_qr_phase(model_.phase);
    const bool revoked_prompt = model_.phase == AppPhase::SessionRevoked &&
                                !model_.cached_read_only;
    const bool conversation = model_.chat_open &&
                              model_.selected_dialog < model_.dialogs.size();
    const auto* cloud=current_cloud_draft();
    const std::string draft_status=cloud && cloud->known ?
        (!cloud->remote.supported?"Cloud draft needs another device":cloud->conflict?"Draft differs on another device":
         cloud->dirty?"Draft saved on this 3DS; waiting to sync":"Draft saved") : std::string{};
    const Message* viewed_photo = media_viewer_message();
    const app::upload::SourceFile* attachment = selected_attachment();
    if(peer_profile_open_){draw_peer_profile_top(model_,peer_profile_scroll_);}
    else if (message_search_open_) {
        draw_message_search_top(model_,message_search_choice_);
    } else if (message_details_open_ && !link_viewer_open_ && selected_message()) {
        draw_message_details_top(*selected_message(),message_details_line_,model_.message_tool_feedback);
    } else if (voice_recording_open_) {
        draw_voice_recording_top(model_, voice_recorder_elapsed_ms(),
                                 voice_recorder_level());
    } else if (voice_preview_open_) {
        draw_voice_preview_top(model_, voice_preview_, voice_error_);
    } else if (attachment_picker_open_ && attachment_preview_open_ &&
        attachment != nullptr) {
        draw_attachment_preview_top(*attachment, attachment_photos_);
    } else if (attachment_picker_open_) {
        draw_attachment_picker_top(attachment_sources_, attachment_visible_,
                                   attachment_selected_, attachment_photos_);
    } else if (sticker_picker_open_) {
        const bool browsing_packs =
            (sticker_tab_ == StickerPickerTab::Packs ||
             sticker_tab_ == StickerPickerTab::CustomEmoji) &&
            !sticker_pack_open_;
        if (browsing_packs) {
            const bool custom =
                sticker_tab_ == StickerPickerTab::CustomEmoji;
            draw_sticker_pack_browser_top(
                custom ? model_.installed_custom_emoji_packs
                       : model_.installed_sticker_packs,
                sticker_pack_selected_,
                custom ? model_.custom_emoji_packs_loading
                       : model_.sticker_packs_loading,
                sticker_tab_,
                custom ? custom_emoji_picker_media_.size() : 0U);
        } else {
            const std::string pack_title =
                selected_custom_emoji_pack_is_chat()
                    ? "Used in this chat"
                    : model_.opened_sticker_pack_title;
            draw_sticker_picker_top(picker_stickers(), sticker_tab_,
                                    sticker_selected_, picker_stickers_loading(),
                                    pack_title);
        }
    } else if (viewed_photo != nullptr) {
        if(viewed_photo->media.kind==MediaKind::Photo) draw_photo_viewer_top(model_, *viewed_photo, photo_viewport_);
        else draw_media_view_top(*viewed_photo,voice_error_);
    } else if (settings_open_) {
        draw_settings_top(model_, preferences_, settings_item_);
    } else if (login_qr) {
        draw_login_qr_top(model_);
    } else if (boot) {
        draw_boot_top(model_);
    } else if (link_viewer_open_ && !link_targets_.empty()) {
        const std::size_t choice =
            std::min(link_target_choice_, link_targets_.size() - 1);
        draw_link_top(link_targets_[choice], choice, link_targets_.size());
#ifdef __SWITCH__
    } else {
        // Two panes, not two screens. The chat list is always live on the left;
        // whatever is open takes the right. On a 3DS these are three mutually
        // exclusive branches, because one view owns both screens and the list
        // and the conversation are never on screen together.
        sporegram_pane(SPOREGRAM_PANE_LEFT);
        draw_inbox_top(model_, drafts_, editor_mode_ == EditorMode::Search,
                       editor_mode_ == EditorMode::Search
                           ? editor_.text()
                           : model_.contact_filter);
        sporegram_pane(SPOREGRAM_PANE_RIGHT);
        if (conversation) {
            draw_conversation_top(model_, layout_, focused_message_,
                                  effective_conversation_scroll(), unseen_below_, sponsored_scroll_open_);
        } else if (model_.forum_open) {
            draw_forum_top(model_);
        }
    }
#else
    } else if (conversation) {
        draw_conversation_top(model_, layout_, focused_message_,
                              effective_conversation_scroll(), unseen_below_, sponsored_scroll_open_);
    } else if (model_.forum_open) {
        draw_forum_top(model_);
    } else {
        draw_inbox_top(model_, drafts_, editor_mode_ == EditorMode::Search,
                       editor_mode_ == EditorMode::Search
                           ? editor_.text()
                           : model_.contact_filter);
    }
#endif

    if(peer_profile_open_){draw_peer_profile_bottom(model_);}
    else if (message_search_open_) {
        if(editor_mode_==EditorMode::MessageSearch) draw_editor_bottom(editor_,true,"Find in this conversation",0,true,{}, {},false,false,platform::native_keyboard_enabled()&&!native_keyboard_failed_);
        else draw_message_search_bottom(model_,message_search_choice_);
    } else if (message_details_open_ && !link_viewer_open_ && selected_message()) {
        draw_message_details_bottom(*selected_message(),message_details_choice_,poll_vote_choices_,model_.message_tool_pending,model_.message_tool_feedback);
    } else if (debug_open_) {
        draw_debug_bottom();
    } else if (voice_recording_open_) {
        draw_voice_recording_bottom(voice_recorder_elapsed_ms(),
                                    voice_recorder_level());
    } else if (voice_preview_open_) {
        draw_voice_preview_bottom(voice_preview_, voice_error_);
    } else if (attachment_picker_open_ && attachment_preview_open_ &&
               attachment != nullptr) {
        draw_attachment_preview_bottom(*attachment, attachment_photos_,
                                       editor_.text());
    } else if (attachment_picker_open_) {
        draw_attachment_picker_bottom(
            attachment_sources_, attachment_visible_, attachment_selected_,
            attachment_photos_, attachment_error_);
    } else if (sticker_picker_open_) {
        const bool browsing_packs =
            (sticker_tab_ == StickerPickerTab::Packs ||
             sticker_tab_ == StickerPickerTab::CustomEmoji) &&
            !sticker_pack_open_;
        if (browsing_packs) {
            const bool custom =
                sticker_tab_ == StickerPickerTab::CustomEmoji;
            draw_sticker_pack_browser_bottom(
                custom ? model_.installed_custom_emoji_packs
                       : model_.installed_sticker_packs,
                sticker_pack_selected_,
                custom ? model_.custom_emoji_packs_loading
                       : model_.sticker_packs_loading,
                sticker_tab_,
                custom ? custom_emoji_picker_media_.size() : 0U);
        } else {
            draw_sticker_picker_bottom(picker_stickers(), sticker_tab_,
                                       sticker_selected_,
                                       picker_stickers_loading());
        }
    } else if (viewed_photo != nullptr) {
        if(viewed_photo->media.kind==MediaKind::Photo) draw_photo_viewer_bottom(*viewed_photo, photo_viewport_);
        else draw_media_view_bottom(*viewed_photo,media_view_line_);
    } else if (settings_open_) {
        draw_settings_bottom(model_, preferences_, settings_item_,
                             settings_confirmation_,
                             settings_confirmation_choice_,
                             settings_local_stats());
    } else if (login_qr) {
        draw_login_qr_bottom(model_);
    } else if (editor_mode_ == EditorMode::Message) {
        r::dim_top();
        const std::string recipient =
            model_.selected_dialog < model_.dialogs.size()
                ? model_.dialogs[model_.selected_dialog].title
                : std::string{};
        const Message* reply = reply_target();
        if(format_open_) {
            draw_format_editor(editor_,format_choice_,format_styles_,format_status_,format_first_);
            if(format_link_open_)draw_auth_editor_bottom(format_link_editor_,"Link address","https://example.com",format_status_,"Y Apply link; B Cancel",false,true);
        } else draw_editor_bottom(editor_, false, recipient, 0, model_.can_compose,
                           voice_error_.empty() ? model_.status : voice_error_,
                           reply == nullptr
                               ? (reply_to_message_id_ > 0 ? "Reply" : "")
                               : reply->author,
                           editing_message_id_ > 0, false,
                           platform::native_keyboard_enabled() && !native_keyboard_failed_, recent_emoji_,
                           !voice_error_.empty());
    } else if (editor_mode_ == EditorMode::Search) {
        std::size_t matches = 0;
        for (const Dialog& dialog : model_.dialogs) {
            if (dialog.server_search_match ||
                matches_contact_filter(dialog.title, editor_.text())) {
                ++matches;
            }
        }
        draw_editor_bottom(editor_, true, {}, matches, true, {}, {}, false,
                           model_.contact_search_loading);
    } else if (editor_mode_ == EditorMode::Auth) {
        const AppPhase phase = model_.phase;
        draw_auth_editor_bottom(editor_, auth_title(phase), auth_hint(phase),
                                model_.status, model_.detail,
                                phase == AppPhase::AuthPassword);
    } else if (revoked_prompt) {
        draw_session_revoked_bottom(model_);
    } else if (boot) {
        draw_boot_bottom(model_);
    } else if (link_viewer_open_ && !link_targets_.empty()) {
        const std::size_t choice =
            std::min(link_target_choice_, link_targets_.size() - 1);
        draw_link_bottom(link_targets_[choice], choice, link_targets_.size(), link_scroll_line_);
    } else if (reaction_picker_open_ && selected_message()) {
        r::dim_top();
        draw_reaction_picker_bottom(*selected_message(), reaction_choice_,
                                    selected_message_has_chosen_reaction());
    } else if (forward_picker_open_ && selected_message()) {
        r::dim_top();
        draw_forward_picker_bottom(model_, *selected_message(),
                                   forward_targets(), forward_target_choice_);
    } else if (message_actions_open_ && selected_message()) {
        draw_message_actions_bottom(*selected_message(), message_action_choice_,
                                    delete_confirmation_open_,
                                    message_actions());
    } else if (recovery_open_ && selected_message()) {
        draw_recovery_bottom(*selected_message(), recovery_choice_);
#ifdef __SWITCH__
    } else {
        // Each pane's lower surface belongs to the view above it: the list's
        // search field on the left, the compose bar on the right.
        sporegram_pane(SPOREGRAM_PANE_LEFT);
        draw_inbox_bottom(model_, drafts_);
        sporegram_pane(SPOREGRAM_PANE_RIGHT);
        if (conversation) {
            draw_conversation_bottom(model_, focused_message_, drafts_,
                                     voice_error_.empty()?(model_.message_tool_feedback.empty()?draft_status:model_.message_tool_feedback):voice_error_,
                                     !voice_error_.empty());
        } else if (model_.forum_open) {
            draw_forum_bottom(model_);
        }
    }
#else
    } else if (conversation) {
        draw_conversation_bottom(model_, focused_message_, drafts_,
                                 voice_error_.empty()?(model_.message_tool_feedback.empty()?draft_status:model_.message_tool_feedback):voice_error_,
                                 !voice_error_.empty());
    } else if (model_.forum_open) {
        draw_forum_bottom(model_);
    } else {
        draw_inbox_bottom(model_, drafts_);
    }
#endif
}

void TelegramUi::draw_debug_bottom() const {
    r::begin_bottom();
    r::line(10, 8, r::type::meta, r::color::dim,
            "DEBUG  /  L+R or B to close", 300);
    r::line(10, 30, r::type::secondary, r::color::ink,
            "phase: " + std::to_string(static_cast<int>(model_.phase)), 300);
    r::line(10, 47, r::type::secondary, r::color::ink,
            std::string("transport: ") +
                (model_.connected ? "connected" : "offline"),
            300);
    r::line(10, 64, r::type::secondary, r::color::ink,
            "dialogs: " + std::to_string(model_.dialogs.size()), 300);
    r::line(10, 81, r::type::secondary, r::color::ink,
            "messages: " + std::to_string(model_.messages.size()) +
                (model_.history_complete ? " (complete)" : ""),
            300);
    r::line(10, 98, r::type::secondary, r::color::ink,
            "selected dialog: " + std::to_string(model_.selected_dialog), 300);
    r::line(10, 115, r::type::secondary, r::color::ink,
            "focused message: " + std::to_string(focused_message_), 300);
    r::line(10, 132, r::type::secondary, r::color::ink,
            "drafts: " + std::to_string(drafts_.size()), 300);
    char audio_result[32] = {};
    std::snprintf(audio_result, sizeof(audio_result), "audio: 0x%08lx",
                  static_cast<unsigned long>(audio_player_init_result()));
    r::line(170, 132, r::type::secondary,
            audio_player_init_result() == 0 ? r::color::ink
                                            : r::color::danger,
            audio_result, 140);
    const auto status_lines = r::wrap(model_.status, r::type::secondary, 300, 1);
    float y = 155;
    for (const std::string& line : status_lines) {
        r::line(10, y, r::type::secondary, r::color::muted, line, 300);
        y += 15;
    }
    const auto detail_lines = r::wrap(model_.detail, r::type::secondary, 300, 1);
    for (const std::string& line : detail_lines) {
        r::line(10, y, r::type::secondary, r::color::muted, line, 300);
        y += 15;
    }
    const auto& dropped = r::dropped_hints();
    if (!dropped.empty()) {
        std::string joined = "hints dropped: ";
        for (std::size_t i = 0; i < dropped.size(); ++i) {
            if (i) joined += ", ";
            joined += dropped[i];
        }
        for (const std::string& line : r::wrap(joined, r::type::secondary, 300, 3)) {
            r::line(10, y, r::type::secondary, r::color::danger, line, 300);
            y += 15;
        }
    }
    const auto debug_lines = r::wrap(
        model_.debug_detail.empty() ? "" : "transport: " + model_.debug_detail,
        r::type::secondary, 300, 2);
    for (const std::string& line : debug_lines) {
        r::line(10, y, r::type::secondary, r::color::faint, line, 300);
        y += 15;
    }
}

bool TelegramUi::should_exit() const { return exit_requested_; }

const CloudDraftRecord* TelegramUi::current_cloud_draft() const {
    const auto it=std::find_if(model_.cloud_drafts.begin(),model_.cloud_drafts.end(),[&](const auto& r){
        return r.dialog_id==selected_dialog_id() && r.topic_id==model_.active_topic_id;
    });
    return it==model_.cloud_drafts.end()?nullptr:&*it;
}
void TelegramUi::publish_cloud_draft(UiActionType type, const DraftState& draft, int value) {
    if (!editor_peer_id_ || !editor_account_id_) return;
    UiAction action{type};action.dialog_id=editor_peer_id_;action.topic_id=editor_topic_id_;
    action.account_id=editor_account_id_;action.draft=draft.text;action.entities=draft.entities;
    action.reply_to_message_id=draft.reply_to_message_id;action.value=value;queue(std::move(action));
}
void TelegramUi::draw_cloud_draft_choice() const {
    const auto* record=current_cloud_draft();if(!record)return;
    r::begin_top();r::line(12,6,r::type::title,r::color::ink,"Two versions of this draft",376);
    const auto section=[&](float y,const char* title,const std::string& text) {
        r::line(12,y,r::type::secondary,r::color::dim,title,376);
        const auto rows=r::wrap(text.empty()?"(empty draft)":text,r::type::body,372,4);
        for(std::size_t i=0;i<rows.size();++i)r::line(12,y+22+i*17,r::type::body,r::color::ink,rows[i],372);
    };
    section(32,"ON THIS 3DS",record->local.state.text);
    section(134,"IN TELEGRAM",record->remote.state.text);
    r::begin_bottom();
    r::line(12,10,r::type::title,r::color::ink,record->remote.supported?"Choose a draft":"Continue on another device",296);
    const auto rows=r::wrap(record->remote.supported?"Both versions are kept until you choose.":
        "This cloud draft has formatting, media or options the 3DS cannot edit. It will stay unchanged.",r::type::body,292,3);
    for(std::size_t i=0;i<rows.size();++i)r::line(12,36+i*17,r::type::body,r::color::ink,rows[i],292);
    for(int i=0;i<(record->remote.supported?2:1);++i) {
        // panel_high over panel is a four-unit difference: on the 3DS panel
        // the chosen version was all but indistinguishable from the other.
        // Same blue selection every other list in the app uses.
        const bool chosen=cloud_choice_==static_cast<std::size_t>(i);
        r::rounded(12,96+i*48,296,40,10,chosen?r::color::blue:r::color::panel_high);
        r::line(24,107+i*48,r::type::body,chosen?r::color::white:r::color::ink,
            i==0?(record->remote.supported?"Use the 3DS version":"Write a separate local draft"):"Use the Telegram version",272);
    }
    // Was two hard-coded x positions with B ahead of A; every other footer
    // starts at 8 and leads with the A action.
    r::footer();
    float hint_x=r::key_hint(8,"A","Choose");
    hint_x=r::key_hint(hint_x,"B","Keep both");
    if(record->remote.supported)r::key_hint(hint_x,"U/D","Move");
}

}  // namespace tg3ds::ui
