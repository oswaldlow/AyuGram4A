#include <3ds.h>
#include <citro3d.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cstdio>
#include <memory>
#include <utility>

#include <sys/stat.h>

#include "tg3ds/client_config.hpp"
#include "gui.hpp"
#include "tg3ds/app/controller.hpp"
#include "tg3ds/platform/slow_trace.hpp"
#include "tg3ds/ui/avatar_cache.hpp"
#include "tg3ds/platform/notifications.hpp"
#include "tg3ds/platform/native_keyboard.hpp"
#include "tg3ds/platform/keyboard_service.hpp"
#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/stereo.hpp"
#include "tg3ds/ui/render.hpp"

#if defined(TG3DS_VISUAL_SMOKE)
#include "tg3ds/ui/visual_fixture.hpp"
#endif
#if defined(TG3DS_AUDIT_ACCEPTANCE)
#include "../tests/native_ui_acceptance.hpp"
#endif

namespace {

// A test-environment build keeps its own directory and its own title id, so
// it sits beside a normal install instead of replacing it, and never touches
// the session or preferences of the real account.
#if TG3DS_TEST_DC
#define TG3DS_DATA_DIR "sdmc:/3ds/aahead-telegram-test"
#else
#define TG3DS_DATA_DIR "sdmc:/3ds/telegram-3ds"
#endif

constexpr const char* kDataDir = TG3DS_DATA_DIR;
constexpr const char* kSessionPath = TG3DS_DATA_DIR "/session.tgs";
constexpr const char* kRuntimeStatePath = TG3DS_DATA_DIR "/runtime-state.tgs";
constexpr const char* kDraftPath = TG3DS_DATA_DIR "/drafts.tgs";
constexpr const char* kPreferencesPath = TG3DS_DATA_DIR "/preferences.tgs";

CFG_Region system_font_region() {
    u8 region = CFG_REGION_USA;
    if (R_SUCCEEDED(cfguInit())) {
        (void)CFGU_SecureInfoGetRegion(&region);
        cfguExit();
    }

    // C2D_FontLoadSystem accepts only the seven region values declared by
    // libctru. A conservative fallback keeps a malformed CFG response from
    // turning a usable client into an unreadable one.
    if (region > CFG_REGION_TWN) {
        region = CFG_REGION_USA;
    }
    return static_cast<CFG_Region>(region);
}

#if !defined(TG3DS_VISUAL_SMOKE)
struct LifecycleSignals {
    std::recursive_mutex gate;
    std::atomic<bool> paused{false};
    std::atomic<bool> resumed{false};
    tg3ds::ui::TelegramUi* ui = nullptr;
    tg3ds::app::AppController* controller = nullptr;
};

void lifecycle_hook(APT_HookType event, void* context) {
    auto* signals = static_cast<LifecycleSignals*>(context);
    if (signals == nullptr) return;
    std::lock_guard<std::recursive_mutex> guard(signals->gate);
    if (event == APTHOOK_ONSUSPEND || event == APTHOOK_ONSLEEP) {
        // SWKBD is a library applet: its normal suspend/restore does not mean
        // the console slept. Keep transport and compose readiness intact so
        // the applet's Send button can submit immediately on return.
        if (event == APTHOOK_ONSUSPEND &&
            tg3ds::platform::native_keyboard_active()) {
            tg3ds::ui::stop_audio_player();
            tg3ds::platform::suspend_notifications();
            if (signals->ui != nullptr) signals->ui->checkpoint_draft();
            return;
        }
        // APT may not return control to the frame loop until after wake. Do
        // the checkpoint in the pre-suspend hook while SD and sockets are
        // still available, and make repeated suspend notifications idempotent.
        // With pocket mode on, a closing lid must not reach this branch at
        // all. Record it so a session that slept anyway is provable.
        if (event == APTHOOK_ONSLEEP && signals->controller != nullptr)
            signals->controller->note_apt_sleep(true);
        signals->resumed.store(false, std::memory_order_release);
        if (!signals->paused.exchange(true, std::memory_order_acq_rel)) {
            tg3ds::ui::stop_audio_player();
            tg3ds::platform::suspend_notifications();
            if (signals->ui != nullptr) signals->ui->checkpoint_draft();
            if (signals->controller != nullptr) {
                signals->controller->suspend_for_sleep();
            }
        }
    } else if (event == APTHOOK_ONRESTORE || event == APTHOOK_ONWAKEUP) {
        if (event == APTHOOK_ONWAKEUP && signals->controller != nullptr)
            signals->controller->note_apt_sleep(false);
        if (signals->paused.exchange(false, std::memory_order_acq_rel))
            signals->resumed.store(true, std::memory_order_release);
    }
}
#endif

#if defined(TG3DS_READING_ACCEPTANCE) || defined(TG3DS_AUDIT_ACCEPTANCE)
const char* capture_label = nullptr;
void capture_fixture_screen(gfxScreen_t screen, const char* label,
                            gfx3dSide_t side = GFX_LEFT) {
    u16 columns = 0, rows = 0;
    u8* pixels = gfxGetFramebuffer(screen, side, &columns, &rows);
    if (!pixels || columns != 240 || rows > 400 || gfxGetScreenFormat(screen) != GSP_BGR8_OES) return;
    GSPGPU_InvalidateDataCache(pixels, columns * rows * 3);
    char path[180];
    std::snprintf(path, sizeof(path), TG3DS_DATA_DIR "/qa-%s-%s.ppm",
                  label, screen == GFX_BOTTOM ? "bottom" : side == GFX_RIGHT ? "top-right" : "top");
    FILE* file = std::fopen(path, "wb");
    if (!file) return;
    std::fprintf(file, "P6\n%u %u\n255\n", rows, columns);
    std::array<u8, 1200> line{};
    for (unsigned y = 0; y < columns; ++y) {
        for (unsigned x = 0; x < rows; ++x) {
            const unsigned offset = 3 * (x * columns + columns - 1 - y);
            line[x * 3] = pixels[offset + 2];
            line[x * 3 + 1] = pixels[offset + 1];
            line[x * 3 + 2] = pixels[offset];
        }
        std::fwrite(line.data(), 3, rows, file);
    }
    std::fclose(file);
}
#endif

bool g_stereo_output = false;

void draw_frame(const tg3ds::ui::TelegramUi& ui) {
    namespace stereo = tg3ds::ui::stereo;
    // The top screen is drawn once per eye while the 3D slider is up. At zero
    // the second pass is skipped entirely, so the flat path costs nothing.
    const float slider = osGet3DSliderState();
    const bool stereo_frame = ui.preferences().depth_3d && slider > 0.02f;
    if (stereo_frame != g_stereo_output) {
        gfxSet3D(stereo_frame);
        g_stereo_output = stereo_frame;
    }
    { tg3ds::platform::ScopedSlowTrace trace("gpu-frame-begin"); C3D_FrameBegin(C3D_FRAME_SYNCDRAW); }
#if defined(TG3DS_READING_ACCEPTANCE) || defined(TG3DS_AUDIT_ACCEPTANCE)
    if (capture_label) {
        capture_fixture_screen(GFX_TOP, capture_label);
        if (g_stereo_output) capture_fixture_screen(GFX_TOP, capture_label, GFX_RIGHT);
        capture_fixture_screen(GFX_BOTTOM, capture_label);
        capture_label = nullptr;
    }
#endif
    Gui::clearTextBufs();
    const auto frame_us = tg3ds::platform::monotonic_time_microseconds();
    stereo::begin_eye(stereo_frame ? stereo::Eye::Left : stereo::Eye::Mono, slider, frame_us);
    { tg3ds::platform::ScopedSlowTrace trace("ui-draw-cpu"); ui.draw(); }
    if (stereo_frame) {
        tg3ds::platform::ScopedSlowTrace trace("ui-draw-right-eye");
        stereo::begin_eye(stereo::Eye::Right, slider, frame_us);
        tg3ds::ui::render::clear_second_eye();
        ui.draw();
    }
    stereo::begin_eye(stereo::Eye::Mono, 0.0f, frame_us);
    { tg3ds::platform::ScopedSlowTrace trace("gpu-frame-end"); C3D_FrameEnd(0); }
}

#if defined(TG3DS_VISUAL_SMOKE)
void prime_visual_fixture(tg3ds::ui::TelegramUi& ui,
                          const tg3ds::ui::VisualFixture& fixture) {
    touchPosition no_touch{};
    if (fixture.open_link_viewer) {
        // The link viewer is reached through the same X -> A action-sheet
        // route as shipping. It intentionally does not pretend to launch a
        // browser; the target is handed to the phone as a QR code.
        ui.handle_input(KEY_X, 0, no_touch);
        ui.handle_input(KEY_A, 0, no_touch);
    } else if (fixture.open_forward_picker) {
        // The action sheet puts React first, so forwarding deliberately uses
        // the normal A -> Down -> A route instead of a test-only shortcut.
        ui.handle_input(KEY_A, 0, no_touch);
        ui.handle_input(KEY_DOWN, 0, no_touch);
        ui.handle_input(KEY_A, 0, no_touch);
    } else if (fixture.open_reaction_picker) {
        // An incoming message keeps A for composing, so use the normal X
        // action sheet and its first React row.
        ui.handle_input(KEY_X, 0, no_touch);
        ui.handle_input(KEY_A, 0, no_touch);
    } else if (fixture.open_message_actions) {
        // The action sheet must stay on the production A route: its target is
        // the newest confirmed outgoing text bubble in fixture 19.
        ui.handle_input(KEY_A, 0, no_touch);
    } else if (fixture.open_reply_composer) {
        // Exercise the same SELECT reply route as the shipping client. The
        // focused newest fixture message has a stable positive server id.
        ui.handle_input(KEY_SELECT, 0, no_touch);
    } else if (fixture.open_composer || fixture.open_attachment_picker ||
        fixture.open_attachment_preview || fixture.open_sticker_picker ||
        fixture.open_sticker_packs || fixture.open_custom_emoji_picker) {
        // A is contextual in a conversation and opens a focused photo or
        // voice message. Touch the shipping compose bar instead so this
        // fixture cannot accidentally validate the wrong surface.
        touchPosition compose_touch{};
        compose_touch.px = 160;
        compose_touch.py = 220;
        ui.handle_input(KEY_TOUCH, 0, compose_touch);
    } else if (fixture.open_settings) {
        ui.handle_input(KEY_SELECT, 0, no_touch);
    } else if (fixture.open_media_viewer) {
        ui.handle_input(KEY_A, 0, no_touch);
        if (fixture.zoom_photo) {
            ui.handle_input(KEY_R, 0, no_touch);
            ui.handle_input(KEY_R, 0, no_touch);
            ui.handle_input(KEY_R, 0, no_touch);
            for (int i = 0; i < 20; ++i)
                ui.handle_input(0, KEY_CPAD_RIGHT | KEY_CPAD_DOWN, no_touch);
        }
    }
    if (fixture.open_attachment_picker || fixture.open_attachment_preview) {
        ui.handle_input(KEY_SELECT, 0, no_touch);
    }
    if (fixture.open_attachment_preview) {
        ui.handle_input(KEY_A, 0, no_touch);
    }
    if (fixture.open_sticker_picker || fixture.open_sticker_packs ||
        fixture.open_custom_emoji_picker) {
        // Production navigation is SELECT -> Photos -> Files -> Stickers.
        // Use that exact route in the visual target instead of a private UI
        // hook, so changing the media grammar breaks the smoke immediately.
        ui.handle_input(KEY_SELECT, 0, no_touch);
        ui.handle_input(KEY_X, 0, no_touch);
        ui.handle_input(KEY_X, 0, no_touch);
    }
    if (fixture.open_sticker_packs) {
        ui.handle_input(KEY_R, 0, no_touch);
        ui.handle_input(KEY_R, 0, no_touch);
    }
    if (fixture.open_custom_emoji_picker) {
        // L wraps Recent directly to the fourth Custom Emoji tab.
        ui.handle_input(KEY_L, 0, no_touch);
    }
    if (fixture.open_emoji_picker) {
        // Enter through the exact X layout cycle a real user uses, so the
        // fixture validates shipping bottom-screen geometry rather than a
        // test-only setter.
        ui.handle_input(KEY_X, 0, no_touch);
        ui.handle_input(KEY_X, 0, no_touch);
        ui.handle_input(KEY_X, 0, no_touch);
    }
}

#include "../tests/avatar_fixture.hpp"

void apply_visual_action(tg3ds::AppModel& model,
                         const tg3ds::ui::UiAction& action) {
    using tg3ds::ui::UiActionType;
    const auto annotate_entities = [&action](tg3ds::Message& sent) {
        sent.entities.reserve(action.entities.size());
        for (const tg3ds::ui::DraftEntity& entity : action.entities) {
            sent.entities.push_back(
                {tg3ds::MessageEntityKind::CustomEmoji, entity.offset,
                 entity.length, entity.alt, entity.document_id});
        }
    };
    const auto annotate_reply = [&model, &action](tg3ds::Message& sent) {
        if (action.reply_to_message_id <= 0) return;
        sent.reply_to_message_id = action.reply_to_message_id;
        const auto original = std::find_if(
            model.messages.begin(), model.messages.end(), [&action](
                const tg3ds::Message& candidate) {
                return candidate.id == action.reply_to_message_id;
            });
        if (original == model.messages.end()) {
            sent.reply_preview = "Original message is not in cache";
            return;
        }
        sent.reply_author = original->author;
        sent.reply_preview = !original->text.empty()
                                 ? original->text
                                 : (!original->attachment.empty()
                                        ? original->attachment
                                        : "Media");
    };
    switch (action.type) {
        case UiActionType::LoadAvatar:
            tg3ds::ui::complete_avatar_download({{action.account_id,action.dialog_id,action.document_id},action.avatar_ticket},avatar_fixture_bytes());
            break;
        case UiActionType::BeginDraft:
        case UiActionType::UpdateDraft:
        case UiActionType::EndDraft:
        case UiActionType::ResolveDraft:
            break; // Native acceptance inspects these local-only actions.
        case UiActionType::SelectPrevious:
            if (model.selected_dialog > 0) --model.selected_dialog;
            break;
        case UiActionType::SelectNext:
            if (model.selected_dialog + 1 < model.dialogs.size())
                ++model.selected_dialog;
            break;
        case UiActionType::SelectPagePrevious:
            model.selected_dialog = model.selected_dialog > 5
                                        ? model.selected_dialog - 5
                                        : 0;
            break;
        case UiActionType::SelectPageNext:
            if (!model.dialogs.empty()) {
                model.selected_dialog = std::min(
                    model.selected_dialog + 5, model.dialogs.size() - 1);
            }
            break;
        case UiActionType::OpenDialog:
            model.chat_open = !model.dialogs.empty();
            break;
        case UiActionType::OpenDialogAt:
            if (action.dialog_index < model.dialogs.size()) {
                model.selected_dialog = action.dialog_index;
                model.chat_open = true;
            }
            break;
        case UiActionType::BackToDialogs:
            model.chat_open = false;
            break;
        case UiActionType::BackToInbox:
            model.archive_open = false;
            model.chat_open = false;
            model.selected_dialog = 0;
            break;
        case UiActionType::Compose: {
            tg3ds::Message sent{static_cast<std::int64_t>(model.messages.size() + 1),
                                "You", action.draft, "now", true};
            sent.state = tg3ds::MessageState::Sending;
            annotate_entities(sent);
            annotate_reply(sent);
            model.messages.push_back(std::move(sent));
            break;
        }
        case UiActionType::ComposeAttachment: {
            tg3ds::Message sent{
                static_cast<std::int64_t>(model.messages.size() + 1),
                "You", action.draft, "now", true};
            sent.state = tg3ds::MessageState::Sending;
            sent.media.kind = static_cast<tg3ds::MediaKind>(action.value);
            sent.media.local_path = action.path;
            sent.media.transfer_state = tg3ds::MediaTransferState::Uploading;
            sent.attachment = sent.media.kind == tg3ds::MediaKind::Photo
                                  ? "Photo"
                                  : "File";
            annotate_entities(sent);
            annotate_reply(sent);
            model.messages.push_back(std::move(sent));
            break;
        }
        case UiActionType::ComposeVoice: {
            tg3ds::Message sent{
                static_cast<std::int64_t>(model.messages.size() + 1),
                "You", {}, "now", true};
            sent.state = tg3ds::MessageState::Sending;
            sent.attachment = "Voice message";
            sent.media.kind = tg3ds::MediaKind::Voice;
            sent.media.local_path = action.path;
            sent.media.duration = action.media_duration;
            sent.media.waveform = action.media_waveform;
            sent.media.transfer_state = tg3ds::MediaTransferState::Uploading;
            annotate_reply(sent);
            model.messages.push_back(std::move(sent));
            break;
        }
        case UiActionType::LoadRecentStickers:
            // Fixture media is already present. The production controller
            // would replace/retain this cache after messages.getRecentStickers.
            model.stickers_loading = false;
            break;
        case UiActionType::LoadFavedStickers:
            // The visual fixture models the same lazy tab load without a
            // network request or a Telegram session.
            model.favorite_stickers_loading = false;
            break;
        case UiActionType::LoadStickerPacks:
            model.sticker_packs_loading = false;
            break;
        case UiActionType::LoadCustomEmojiPacks:
            model.custom_emoji_packs_loading = false;
            break;
        case UiActionType::OpenStickerPack:
            model.opened_sticker_pack_loading = false;
            break;
        case UiActionType::ComposeSticker: {
            const std::vector<tg3ds::MessageMedia>& stickers =
                action.value == static_cast<std::int32_t>(
                                    tg3ds::StickerPickerTab::Favorites)
                    ? model.favorite_stickers
                    : (action.value == static_cast<std::int32_t>(
                                          tg3ds::StickerPickerTab::Packs)
                           ? model.opened_sticker_pack
                           : model.recent_stickers);
            if (action.dialog_index < stickers.size()) {
                tg3ds::Message sent{
                    static_cast<std::int64_t>(model.messages.size() + 1),
                    "You", {}, "now", true};
                sent.state = tg3ds::MessageState::Sending;
                sent.attachment = "Sticker";
                sent.media = stickers[action.dialog_index];
                sent.media.transfer_state = tg3ds::MediaTransferState::Remote;
                annotate_reply(sent);
                model.messages.push_back(std::move(sent));
            }
            break;
        }
        case UiActionType::ToggleStickerFavorite: {
            const bool favorite_tab =
                action.value == static_cast<std::int32_t>(
                                    tg3ds::StickerPickerTab::Favorites);
            std::vector<tg3ds::MessageMedia>& source =
                favorite_tab
                    ? model.favorite_stickers
                    : (action.value == static_cast<std::int32_t>(
                                          tg3ds::StickerPickerTab::Packs)
                           ? model.opened_sticker_pack
                           : model.recent_stickers);
            if (action.dialog_index >= source.size()) break;
            const tg3ds::MessageMedia sticker = source[action.dialog_index];
            if (favorite_tab) {
                source.erase(source.begin() + action.dialog_index);
            } else if (std::none_of(
                           model.favorite_stickers.begin(),
                           model.favorite_stickers.end(),
                           [&sticker](const tg3ds::MessageMedia& candidate) {
                               return candidate.id == sticker.id;
                           })) {
                model.favorite_stickers.push_back(sticker);
            }
            break;
        }
        case UiActionType::DownloadMedia:
            if (action.dialog_index < model.messages.size()) {
                model.messages[action.dialog_index].media.transfer_state =
                    tg3ds::MediaTransferState::Downloading;
            }
            break;
        case UiActionType::RetryMessage:
            if (action.dialog_index < model.messages.size()) {
                model.messages[action.dialog_index].state =
                    tg3ds::MessageState::Sending;
                model.messages[action.dialog_index].error.clear();
            }
            break;
        case UiActionType::EditMessage:
        case UiActionType::DeleteMessage:
            if (action.dialog_index < model.messages.size()) {
                model.messages.erase(model.messages.begin() +
                                     action.dialog_index);
            }
            break;
        case UiActionType::EditConfirmedMessage: {
            const auto message = std::find_if(
                model.messages.begin(), model.messages.end(), [&action](
                    const tg3ds::Message& candidate) {
                    return candidate.id == action.value;
                });
            if (message != model.messages.end()) {
                message->text = action.draft;
                message->edited = true;
            }
            break;
        }
        case UiActionType::DeleteConfirmedMessage: {
            const auto message = std::find_if(
                model.messages.begin(), model.messages.end(), [&action](
                    const tg3ds::Message& candidate) {
                    return candidate.id == action.value;
                });
            if (message != model.messages.end()) model.messages.erase(message);
            break;
        }
        case UiActionType::ForwardConfirmedMessage:
            // The fixture keeps one visible history at a time, so it cannot
            // truthfully invent a destination timeline.  Preserve the actual
            // production transition without pretending the forward was sent.
            model.status = "Forward queued";
            break;
        case UiActionType::ReactToMessage:
            // A visual fixture has no Telegram transport, so it must not
            // mutate a reaction chip as though Telegram had confirmed it.
            model.status = "Reaction request";
            model.detail = "Visual fixture does not contact Telegram";
            break;
        case UiActionType::LoadOlderMessages:
            model.history_complete = true;
            break;
        case UiActionType::FilterContacts:
            model.contact_filter = action.draft;
            model.chat_open = false;
            break;
        case UiActionType::ClearContactFilter:
            model.contact_filter.clear();
            break;
        case UiActionType::Reconnect:
        case UiActionType::Refresh:
            model.connected = true;
            model.can_compose = true;
            model.phase = tg3ds::AppPhase::Ready;
            model.status = "Ready";
            break;
        case UiActionType::ClearCachedHistory:
            model.messages.clear();
            model.cached_message_count = 0;
            model.dialog_cache_bytes = 0;
            model.media_cache_bytes = 0;
            break;
        case UiActionType::Logout:
            model = tg3ds::make_initial_model();
            model.phase = tg3ds::AppPhase::AuthPhone;
            break;
        case UiActionType::ReadCachedChats:
            model.cached_read_only = true;
            model.status = "Saved chats";
            model.detail = "Read-only until you sign in again";
            break;
        case UiActionType::StartLogin:
            model.cached_read_only = false;
            model.phase = tg3ds::AppPhase::AuthQr;
            model.status = "Scan with Telegram";
            model.detail = "Settings > Devices > Link Desktop Device";
            model.auth_qr_url =
                "tg://login?token=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
            break;
        case UiActionType::RefreshLoginQr:
            model.phase = tg3ds::AppPhase::AuthQr;
            model.status = "Scan with Telegram";
            break;
        case UiActionType::UsePhoneLogin:
            model.auth_qr_url.clear();
            model.phase = tg3ds::AppPhase::AuthPhone;
            model.status = "Enter phone number";
            model.detail = "Use your country code, for example +90";
            break;
        // Section transitions are driven by NativeUiAcceptance's fixtures.
        case UiActionType::SetDialogSection:
        case UiActionType::SetHistoryRetention:
        case UiActionType::SelectForumTopicPrevious:
        case UiActionType::SelectForumTopicNext:
        case UiActionType::SelectForumTopicPagePrevious:
        case UiActionType::SelectForumTopicPageNext:
        case UiActionType::OpenForumTopic:
        case UiActionType::BackToForumTopics:
        case UiActionType::LoadMoreForumTopics:
        case UiActionType::ToggleDialogPin:
        case UiActionType::LoadLatestMessages:
        case UiActionType::SetHistoryAnchor:
        case UiActionType::MarkVisibleRead:
        case UiActionType::SearchMessages:
        case UiActionType::LoadMoreMessageSearch:
        case UiActionType::ClearMessageSearch:
        case UiActionType::JumpToMessage:
        case UiActionType::VoteInPoll:
        case UiActionType::ActivateBotButton:
            // The dedicated audit validates queued actions without inventing
            // a server response or contacting an account.
            break;
        case UiActionType::SubmitLogin:
        case UiActionType::CancelLogin:
        case UiActionType::None:
        case UiActionType::Exit:
            break;
    }
}
#endif

#if defined(TG3DS_LIVE_MEDIA_SMOKE)
struct LiveMediaSmokeState {
    enum class Stage {
        FindDialog,
        WaitHistory,
        OpenPhoto,
        WaitPhoto,
        Finished,
    };

    Stage stage = Stage::FindDialog;
    std::size_t next_dialog = 1;
};

// Emulator-only acceptance path. It performs one ordinary history read and
// one ordinary photo download through the production controller, then leaves
// the production viewer on screen for visual inspection. It never sends or
// mutates Telegram data and never retries in a request loop.
void pump_live_media_smoke(tg3ds::app::AppController& controller,
                           tg3ds::ui::TelegramUi& ui,
                           LiveMediaSmokeState& smoke) {
    using Stage = LiveMediaSmokeState::Stage;
    using tg3ds::ui::UiAction;
    using tg3ds::ui::UiActionType;
    const tg3ds::AppModel& model = controller.model();

    if (smoke.stage == Stage::FindDialog) {
        if (!model.connected || model.phase != tg3ds::AppPhase::Ready ||
            model.dialogs.empty()) {
            return;
        }
        for (std::size_t index = smoke.next_dialog;
             index < model.dialogs.size(); ++index) {
            if (model.dialogs[index].preview.rfind("Photo:", 0) != 0) {
                continue;
            }
            smoke.next_dialog = index + 1;
            controller.dispatch(
                {UiActionType::OpenDialogAt, index, {}, 0});
            smoke.stage = Stage::WaitHistory;
            return;
        }
        smoke.stage = Stage::Finished;
        return;
    }

    if (smoke.stage == Stage::WaitHistory) {
        if (model.history_loading || !model.chat_open) return;
        if (model.phase != tg3ds::AppPhase::Ready || model.messages.empty() ||
            model.messages.back().media.kind != tg3ds::MediaKind::Photo) {
            controller.dispatch({UiActionType::BackToDialogs, 0, {}, 0});
            smoke.stage = Stage::FindDialog;
            return;
        }
        smoke.stage = Stage::OpenPhoto;
    }

    if (smoke.stage == Stage::OpenPhoto) {
        // TelegramUi focuses the newest message when the history opens. A is
        // therefore the same download/open action a person performs.
        touchPosition no_touch{};
        ui.handle_input(KEY_A, 0, no_touch);
        smoke.stage = Stage::WaitPhoto;
        return;
    }

    if (smoke.stage == Stage::WaitPhoto && !model.messages.empty()) {
        const tg3ds::MediaTransferState state =
            model.messages.back().media.transfer_state;
        if (state == tg3ds::MediaTransferState::Ready ||
            state == tg3ds::MediaTransferState::Failed) {
            smoke.stage = Stage::Finished;
        }
    }
}
#endif

}  // namespace

int main() {
    gfxInitDefault();
    romfsInit();
    // The first-run login writes the real account and runtime stores only
    // after Telegram accepts the phone flow. Create the directory before the
    // controller tries to commit either file on a fresh SD card.
    (void)mkdir("sdmc:/3ds", 0777);
    (void)mkdir(kDataDir, 0777);
    Gui::init(system_font_region());
    (void)tg3ds::ui::init_content_font();
    const bool audio_ready=tg3ds::ui::init_audio_player();
    tg3ds::platform::init_notifications(audio_ready);

#if defined(TG3DS_VISUAL_SMOKE)
    (void)tg3ds::ui::prepare_visual_fixture_media();
    // The normal smoke starts on the newest regression target. Dedicated
    // builds can choose another deterministic fixture without adding a
    // test-only navigation branch to the shipping client.
#if defined(TG3DS_VISUAL_SMOKE_FIXTURE)
    std::size_t fixture_index = TG3DS_VISUAL_SMOKE_FIXTURE;
#else
    std::size_t fixture_index = 16;
#endif
    tg3ds::ui::VisualFixture fixture =
        tg3ds::ui::make_visual_fixture(fixture_index);
    tg3ds::AppModel model = std::move(fixture.model);
    auto ui = std::make_unique<tg3ds::ui::TelegramUi>(model);
    prime_visual_fixture(*ui, fixture);

#if defined(TG3DS_READING_ACCEPTANCE)
    unsigned acceptance_frame = 0, acceptance_phase = 0;
#endif
#if defined(TG3DS_AUDIT_ACCEPTANCE)
    tg3ds::ui::NativeUiAcceptance audit;
    unsigned audit_frame = 0;
#endif
    while (aptMainLoop() && !ui->should_exit()) {
#if defined(TG3DS_AUDIT_ACCEPTANCE)
        if (!audit.step(model, ui, audit_frame++)) break;
        capture_label = audit.capture_label();
#endif
#if defined(TG3DS_READING_ACCEPTANCE)
        const char* labels[] = {"reading", "photo-fit", "photo-zoom", "photo-reset"};
        if (acceptance_phase < 4 && ++acceptance_frame == 120)
            capture_label = labels[acceptance_phase];
        if (acceptance_phase < 4 && acceptance_frame == 180) {
            acceptance_frame = 0;
            ++acceptance_phase;
            if (acceptance_phase == 3) {
                ui->handle_input(KEY_X, 0, touchPosition{});
            } else {
                fixture_index = acceptance_phase == 4 ? 28 : 28 + acceptance_phase;
                fixture = tg3ds::ui::make_visual_fixture(fixture_index);
                model = std::move(fixture.model);
                ui = std::make_unique<tg3ds::ui::TelegramUi>(model);
                prime_visual_fixture(*ui, fixture);
            }
        }
#endif
        tg3ds::platform::pump_memory_usage();
        ui->pump();
        tg3ds::ui::pump_content_font();
        tg3ds::ui::pump_audio_player();
        hidScanInput();
        const u32 down = hidKeysDown();
        touchPosition touch{};
        hidTouchRead(&touch);

        // SELECT cycles deterministic production-renderer fixtures. This is
        // intentionally handled outside TelegramUi so preview controls never
        // leak into the shipping product's navigation grammar.
        if (down & KEY_SELECT) {
            fixture_index =
                (fixture_index + 1) % tg3ds::ui::visual_fixture_count();
            fixture = tg3ds::ui::make_visual_fixture(fixture_index);
            model = std::move(fixture.model);
            ui = std::make_unique<tg3ds::ui::TelegramUi>(model);
            prime_visual_fixture(*ui, fixture);
        } else {
            ui->handle_input(down, hidKeysHeld(), touch);
        }

        // The preview is a deterministic in-memory client. It exercises the
        // complete interaction grammar without touching a Telegram session.
        tg3ds::ui::UiAction action;
        while (ui->take_action(action)) {
            const bool compose = action.type == tg3ds::ui::UiActionType::Compose ||
                action.type == tg3ds::ui::UiActionType::ComposeAttachment ||
                action.type == tg3ds::ui::UiActionType::ComposeVoice ||
                action.type == tg3ds::ui::UiActionType::ComposeSticker;
            apply_visual_action(model, action);
            ui->complete_action(action, compose);
        }
        draw_frame(*ui);
    }
#else
    {
        tg3ds::app::AppController controller(kSessionPath, kRuntimeStatePath);
        controller.initialize();
        controller.enable_background_work();
        tg3ds::ui::TelegramUi ui(controller.model(), kDraftPath,
                                 kPreferencesPath);
        ui.set_draft_sink([&controller](const tg3ds::ui::UiAction& action) { controller.dispatch(action); });
        LifecycleSignals lifecycle;
        lifecycle.ui = &ui;
        lifecycle.controller = &controller;
        tg3ds::platform::KeyboardService keyboard_service;
        std::uint64_t native_keyboard_serial = 0;
        ui.set_activity_sink([&controller](const tg3ds::ui::UiAction& a) { controller.dispatch(a); });
        ui.set_keyboard_service([&](bool active, const tg3ds::ui::UiAction& activity) {
            if (active) {
                ++native_keyboard_serial;
                controller.set_foreground(true, true);
                controller.dispatch(activity);
                controller.set_native_input(true);
                controller.pump();
                const bool started = keyboard_service.start(lifecycle.gate, [&] {
                    if (lifecycle.paused.load(std::memory_order_acquire)) return;
                    if (lifecycle.resumed.exchange(false, std::memory_order_acq_rel))
                        controller.resume_after_sleep();
                    if (!lifecycle.paused.load(std::memory_order_acquire)) {
                        tg3ds::platform::ScopedSlowTrace trace("controller/keyboard");
                        controller.pump();
                    }
                });
                if (!started) controller.set_native_input(false);
            } else {
                keyboard_service.stop();
                controller.set_native_input(false);
                controller.set_foreground(!lifecycle.paused.load(std::memory_order_acquire), true);
            }
        });
        aptHookCookie lifecycle_cookie{};
        aptHook(&lifecycle_cookie, lifecycle_hook, &lifecycle);
        tg3ds::ui::UiAction retention;
        retention.type = tg3ds::ui::UiActionType::SetHistoryRetention;
        retention.value = ui.history_retention_days();
        controller.dispatch(retention);
#if defined(TG3DS_LIVE_MEDIA_SMOKE)
        LiveMediaSmokeState live_media_smoke;
#endif
#if defined(TG3DS_OPEN_CHAT_TRACE)
        bool profile_opened = false;
        unsigned profile_ready_frames = 0;
#endif

        const auto configure_notices=[&ui,&controller]() {
            const auto& preferences=ui.preferences();
            tg3ds::platform::configure_notifications(preferences.notification_sound,
                preferences.notification_led,preferences.pocket_mode);
            controller.set_pocket_mode(preferences.pocket_mode);
        };
        configure_notices();
        std::uint64_t last_notice_serial=controller.model().notification_serial;
        std::int64_t notice_account=controller.model().account_id;
        std::int64_t next_call_ring_us=0;

        std::int64_t last_input_scan_us = 0;
        while (aptMainLoop() && !ui.should_exit() &&
               !controller.should_exit()) {
            if (lifecycle.paused.load(std::memory_order_acquire)) { svcSleepThread(1000000); continue; }
            tg3ds::platform::ScopedSlowTrace frame_trace("frame");
            if (lifecycle.resumed.exchange(false,
                                           std::memory_order_acq_rel)) {
                tg3ds::ui::stop_audio_player();
                controller.resume_after_sleep();
            }
            tg3ds::platform::pump_notifications();
            const bool shell_closed=tg3ds::platform::notifications_shell_closed();
            controller.note_lid(shell_closed);
            controller.set_foreground(!shell_closed);
            const auto native_keyboard_before = native_keyboard_serial;
            if(!shell_closed) {
                tg3ds::platform::ScopedSlowTrace trace("ui-pump");
                ui.pump();
            }
            // Native applets pause normal HID sampling by design. Keep their
            // wait separate from ordinary input-gap and frame distributions.
            if (shell_closed || native_keyboard_serial != native_keyboard_before) last_input_scan_us = 0;
            std::int64_t input_started_us = 0;
            tg3ds::platform::ScopedSlowTrace interactive_trace("interactive-frame", nullptr, !shell_closed);
            if(!shell_closed) {
                hidScanInput();
                const auto scan_us = tg3ds::platform::monotonic_time_microseconds();
                if (last_input_scan_us > 0 && scan_us >= last_input_scan_us)
                    tg3ds::platform::record_performance_sample("input-scan-gap", scan_us - last_input_scan_us);
                last_input_scan_us = scan_us;
                if (hidKeysDown() || hidKeysHeld()) input_started_us = scan_us;
                touchPosition touch{};hidTouchRead(&touch);
                controller.set_foreground(true, hidKeysHeld() != 0 || hidKeysDown() != 0);
                ui.handle_input(hidKeysDown(),hidKeysHeld(),touch);
                tg3ds::ui::UiAction action;
                while(ui.take_action(action)) {
                    tg3ds::platform::ScopedSlowTrace trace("dispatch");
                    const auto before=controller.model().durable_submission_serial;
                    controller.dispatch(action);
                    ui.complete_action(action,controller.model().durable_submission_serial!=before);
                }
            }
            {
                tg3ds::platform::ScopedSlowTrace trace("font-audio");
                tg3ds::ui::pump_content_font();
                tg3ds::ui::pump_audio_player();
            }
            { tg3ds::platform::ScopedSlowTrace trace("controller/interactive"); controller.pump(); }
#if defined(TG3DS_LIVE_MEDIA_SMOKE)
            pump_live_media_smoke(controller, ui, live_media_smoke);
#endif
#if defined(TG3DS_OPEN_CHAT_TRACE)
            // Reproducible open-chat profiling without relying on emulator
            // key delivery. Opens only Self, once; never composes or sends.
            const auto& profile_model = controller.model();
            if (profile_model.chat_open) profile_opened = true;
            if (!profile_opened && profile_model.connected &&
                profile_model.phase == tg3ds::AppPhase::Ready &&
                profile_model.selected_dialog == 0 &&
                !profile_model.dialogs.empty() &&
                profile_model.dialogs.front().kind == tg3ds::DialogKind::Saved &&
                ++profile_ready_frames >= 60) {
                profile_opened = true;
                ui.handle_input(KEY_A, 0, touchPosition{});
            }
#endif

            if(!shell_closed) {
                ui.reconcile_after_update();
                configure_notices();
                {
                    tg3ds::platform::ScopedSlowTrace trace("draw");
                    draw_frame(ui);ui.after_draw();
                }
                if (input_started_us > 0 && native_keyboard_serial == native_keyboard_before)
                    tg3ds::platform::record_performance_sample("input-to-frame-submit",
                        tg3ds::platform::monotonic_time_microseconds() - input_started_us);
            }
            const auto& notice_model=controller.model();
            if(notice_model.account_id!=notice_account) {
                notice_account=notice_model.account_id;
                last_notice_serial=notice_model.notification_serial;
            }
            bool signal=false;
            for(const auto& notice:notice_model.incoming_notices) if(notice.serial>last_notice_serial) {
                signal=signal || shell_closed || !ui.has_seen_notice(notice);
            }
            last_notice_serial=notice_model.notification_serial;
            if(notice_model.call.phase==tg3ds::calls::CallPhase::Incoming){
                const auto now=tg3ds::platform::monotonic_time_microseconds();
                if(now>=next_call_ring_us){tg3ds::platform::notify_incoming();next_call_ring_us=now+2000000;}
            }else{
                next_call_ring_us=0;
                if(signal&&!notice_model.call.active())tg3ds::platform::notify_incoming();
            }
            { tg3ds::platform::ScopedSlowTrace trace("memory/sample");
              tg3ds::platform::pump_memory_usage(); }
            tg3ds::platform::pump_performance_trace();
            if(shell_closed)svcSleepThread(50000000LL);

        }

        // aptMainLoop() can end because the system is closing the title,
        // without a UiAction::Exit ever reaching the controller.
        aptUnhook(&lifecycle_cookie);
        ui.shutdown();
        controller.shutdown();
    }
#endif

    tg3ds::ui::shutdown_media_cpu();
    tg3ds::platform::pump_performance_trace(true);
    tg3ds::ui::clear_avatar_cache();
    tg3ds::ui::exit_content_font();
    tg3ds::platform::shutdown_notifications();
    tg3ds::ui::shutdown_audio_player();
    tg3ds::ui::shutdown_media_renderer();
    Gui::exit();
    romfsExit();
    gfxExit();
    return 0;
}
