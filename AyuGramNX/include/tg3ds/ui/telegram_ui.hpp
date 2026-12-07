#pragma once
#include "tg3ds/ui/recent_emoji.hpp"
#include "tg3ds/ui/touch_scroll.hpp"

#include <cstddef>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <unordered_set>
#include <string>
#include <vector>

#include <3ds.h>
#include "tg3ds/ui/message_actions_view.hpp"

#include "tg3ds/model.hpp"
#include "tg3ds/app/upload.hpp"
#include "tg3ds/ui/conversation_view.hpp"
#include "tg3ds/ui/draft_editor.hpp"
#include "tg3ds/ui/event.hpp"
#include "tg3ds/platform/native_keyboard.hpp"
#include "tg3ds/ui/message_links.hpp"
#include "tg3ds/ui/preferences.hpp"
#include "tg3ds/ui/settings_view.hpp"
#include "tg3ds/ui/voice_recorder.hpp"

namespace tg3ds::ui {

class TelegramUi {
public:
    // `draft_path` enables per-dialog draft persistence on the SD card. An
    // empty path keeps drafts in RAM only (used by the visual smoke build).
    explicit TelegramUi(const AppModel& model, std::string draft_path = {},
                        std::string preferences_path = {});
    ~TelegramUi();

    void pump();
    void reconcile_after_update() { reconcile_model(); }
    void handle_input(u32 down, u32 held, const touchPosition& touch);
    bool take_action(UiAction& action);
    void complete_action(const UiAction& action, bool durably_accepted);
    void after_draw();
    void draw() const;
    bool should_exit() const;
    // Flushes an open composer into the persistent draft store. main() calls
    // this when the system closes the title without an in-app exit.
    void shutdown();
    // Saves the current editor snapshot without closing it. Used when the
    // title returns from sleep/Home so reconnect cannot put an unsaved draft
    // behind a stale transport.
    void checkpoint_draft();
    // Synchronous local persistence only: APT may never return to the action
    // loop after checkpointing. Network writes remain in controller.pump().
    void set_draft_sink(std::function<void(const UiAction&)> sink) { draft_sink_=std::move(sink); }
    void set_activity_sink(std::function<void(const UiAction&)> sink) { activity_sink_ = std::move(sink); }
    void set_keyboard_service(std::function<void(bool, const UiAction&)> sink) { keyboard_service_ = std::move(sink); }
    std::int32_t history_retention_days() const;
    const UiPreferences& preferences() const { return preferences_; }
    bool has_seen_notice(const IncomingNotice& notice) const;

private:
#if defined(TG3DS_AUDIT_ACCEPTANCE)
    friend struct NativeUiAcceptance;
#endif
    enum class EditorMode {
        None,
        Search,
        MessageSearch,
        Message,
        Auth,
    };

    std::int64_t preview_sticker_id_=0,preview_sticker_account_=0;
    TouchScroll touch_scroll_;
    int touch_scroll_remainder_=0;
    bool handle_touch_scroll(u32& down,u32 held,touchPosition& touch);
    void reconcile_model();
    enum class SponsoredPanel { None, Info, Links, Confirm, Report };
    SponsoredPanel sponsored_panel_ = SponsoredPanel::None;
    bool sponsored_scroll_open_ = false, sponsored_link_viewer_ = false;
    std::int64_t sponsored_account_ = 0, sponsored_dialog_ = 0, sponsored_message_id_ = 0;
    std::int32_t sponsored_topic_ = 0;
    std::shared_ptr<SponsoredMessageInfo> sponsored_context_;
    std::vector<MessageLink> sponsored_links_;
    std::string sponsored_pending_url_;
    std::size_t sponsored_choice_ = 0, sponsored_line_ = 0;
    std::uint64_t sponsored_report_revision_ = 0;
    std::unordered_map<std::string, std::int64_t> sponsored_viewed_at_;
    std::unordered_map<std::string, std::int64_t> sponsored_media_requested_at_;
    bool sponsored_has_media_link_ = false, sponsored_report_waiting_ = false;
    void reconcile_sponsored();
    bool handle_sponsored_history(u32 down, const touchPosition& touch);
    void handle_sponsored_input(u32 down, u32 held, const touchPosition& touch);
    void draw_sponsored_panel() const;
    std::string sponsored_panel_text() const;
    void bind_sponsored(const Message& message);
    UiAction sponsored_action(UiActionType type) const;
    void click_sponsored_link(const std::string& url, int flags = 0);
    void open_sponsored_target();
    void report_sponsored_view(const Message& message);
    void after_draw_sponsored(const ConversationMetrics& metrics, float scroll);
    void load_sponsored_previews(const Message& message, bool main_visible, bool photo_visible);
    void remember_playing_message(const Message& message);
    void reconcile_playing_message();
    std::int64_t playing_message_id_ = 0, playing_account_ = 0, playing_dialog_ = 0, playing_media_id_ = 0;
    bool playing_spoiler_ = false;
    std::string playing_path_;
    void queue(UiAction action);
    bool repeated(u32 down, u32 held, u32 mask);

    void open_peer_profile();
    void close_peer_profile();
    void handle_peer_profile_input(u32 down,u32 held,const touchPosition& touch);
    void handle_call_input(u32 down,const touchPosition& touch);
    void prepare_call_audio();
    bool peer_profile_open_=false;
    std::size_t peer_profile_scroll_=0;
    void open_search();
    void close_search();
    void open_composer(const DraftState* replacement = nullptr);
    void close_composer(bool keep_draft);
    void start_reply();
    void clear_reply();
    const Message* reply_target() const;
    void open_message_actions();
    void close_message_actions();
    void open_link_viewer();
    void close_link_viewer();
    void open_reaction_picker();
    void close_reaction_picker();
    void open_forward_picker();
    void close_forward_picker();
    void start_confirmed_edit();
    void send_composer();
    void start_voice_recording();
    void finish_voice_recording();
    void cancel_voice_recording_flow();
    void discard_voice_preview();
    void send_voice_preview();
    void handle_voice_input(u32 down, const touchPosition& touch);
    void open_attachment_picker();
    void close_attachment_picker();
    void rebuild_attachment_filter();
    void preview_attachment();
    void send_attachment();
    void open_sticker_picker();
    void close_sticker_picker();
    void open_selected_sticker_pack();
    void close_sticker_pack();
    void send_sticker();
    void insert_custom_emoji();
    void toggle_sticker_favorite();
    void select_sticker_tab(StickerPickerTab tab);
    void refresh_custom_emoji_picker();
    const std::vector<MessageMedia>& picker_stickers() const;
    bool picker_stickers_loading() const;
    bool custom_emoji_chat_pack_present() const;
    std::size_t custom_emoji_pack_row_count() const;
    bool selected_custom_emoji_pack_is_chat() const;
    void publish_search();
    void request_older_messages();

    const CloudDraftRecord* current_cloud_draft() const;
    void publish_cloud_draft(UiActionType type, const DraftState& draft, int value = 0);
    void draw_cloud_draft_choice() const;
    std::function<void(const UiAction&)> draft_sink_;
    std::unordered_set<std::int64_t> cloud_seen_keys_, cloud_recovery_keys_;
    bool cloud_choice_open_ = false;
    bool cloud_choice_bypass_ = false;
    std::size_t cloud_choice_ = 0;
    std::uint64_t cloud_choice_revision_ = 0;
    std::uint64_t cloud_seen_serial_ = 0;
    std::int64_t editor_peer_id_ = 0, editor_account_id_ = 0;
    std::int32_t editor_topic_id_ = 0;
    void store_draft(std::int64_t dialog_id, const DraftState& draft, bool cloud = true);
    std::uint64_t call_ended_since_us_ = 0, draft_changed_us_ = 0, draft_cloud_us_ = 0;
    bool draft_cloud_pending_ = false;
    void forget_draft(std::int64_t dialog_id);
    void persist_drafts();
    DraftState composer_snapshot() const;
    void process_native_keyboard();
    void select_message(int direction);
    void jump_to_latest();

    void open_format_editor();
    void handle_format_input(u32 down,u32 held,const touchPosition& touch);
    void apply_format_choice();
    void accept_format_link();
    bool format_open_=false,format_styles_=false,format_dragging_=false;
    bool format_link_open_=false,format_link_requested_=false;
    std::size_t format_choice_=0,format_anchor_=0,format_first_=0;
    std::string format_status_;
    DraftEditor format_link_editor_;
    void handle_editor_input(u32 down, u32 held,
                             const touchPosition& touch);
    void handle_auth_editor_input(u32 down, u32 held,
                                  const touchPosition& touch);
    void handle_editor_touch(const touchPosition& touch);
    void handle_history_input(u32 down, u32 held,
                              const touchPosition& touch);
    void handle_message_actions_input(u32 down, u32 held,
                                      const touchPosition& touch);
    void handle_link_viewer_input(u32 down, u32 held,
                                  const touchPosition& touch);
    void handle_reaction_picker_input(u32 down, u32 held,
                                      const touchPosition& touch);
    void handle_forward_picker_input(u32 down, u32 held,
                                     const touchPosition& touch);
    void handle_media_viewer_input(u32 down, u32 held, const touchPosition& touch);
    void handle_attachment_input(u32 down, u32 held,
                                 const touchPosition& touch);
    void handle_sticker_input(u32 down, u32 held,
                              const touchPosition& touch);
    void handle_forum_input(u32 down, u32 held,
                            const touchPosition& touch);
    void handle_dialog_input(u32 down, u32 held,
                             const touchPosition& touch);
    void handle_session_revoked_input(u32 down,
                                      const touchPosition& touch);
    void handle_login_qr_input(u32 down, const touchPosition& touch);
    void handle_settings_input(u32 down, u32 held,
                               const touchPosition& touch);
    void handle_recovery_input(u32 down, u32 held,
                               const touchPosition& touch);
    void open_settings();
    void close_settings();
    void change_setting(int direction);
    void persist_preferences();
    void refresh_settings_local_stats();
    SettingsLocalStats settings_local_stats() const;
    void scroll_conversation(float delta);
    void sync_focus_to_scroll();
    float effective_conversation_scroll() const;

    bool selected_message_actionable() const;
    bool selected_message_manageable() const;
    bool selected_message_editable() const;
    MessageActions message_actions() const;
    void open_message_details();
    void jump_to_message(std::int32_t id);
    void open_message_search(bool edit_query = true);
    void submit_message_search();
    void handle_message_search_input(u32 down,u32 held,const touchPosition& touch);
    void handle_message_details_input(u32 down,u32 held,const touchPosition& touch);
    void apply_history_navigation();
    bool selected_message_forwardable() const;
    bool selected_message_reactable() const;
    bool selected_message_has_link() const;
    bool selected_message_has_chosen_reaction() const;
    std::vector<std::size_t> forward_targets() const;
    const Message* selected_message() const;
    const Message* media_viewer_message() const;
    const app::upload::SourceFile* selected_attachment() const;
    std::int64_t selected_dialog_id() const;
    void draw_debug_bottom() const;

    void handle_input_impl(u32 down, u32 held, const touchPosition& touch);
    UiAction activity_action(int kind) const;
    void publish_activity(int kind);
    void report_playback(const Message& message);
    platform::KeyboardResult native_text(platform::KeyboardPurpose purpose,
                                         const std::string& initial, bool typing);
    std::function<void(const UiAction&)> activity_sink_;
    std::function<void(bool, const UiAction&)> keyboard_service_;
    std::uint64_t recording_activity_us_ = 0;
    const AppModel& model_;
    std::string draft_path_;
    std::string preferences_path_;
    RecentEmoji recent_emoji_;
    bool recent_emoji_dirty_ = false;
    void activate_editor_key();
    void persist_recent_emoji();
    std::string recent_emoji_path(std::int64_t account) const;
    std::deque<UiAction> action_queue_;
    bool exit_requested_ = false;

    EditorMode editor_mode_ = EditorMode::None;
    DraftEditor editor_;
    bool native_keyboard_requested_ = false;
    bool native_send_pending_ = false;
    std::int64_t native_send_account_ = 0;
    std::int64_t native_send_dialog_ = 0;
    std::int32_t native_send_edit_id_ = 0;
    std::string native_send_text_;
    bool native_keyboard_failed_ = false;
    bool submission_waiting_ = false;
    std::int64_t visible_read_dialog_id_ = 0;
    std::int32_t visible_read_topic_id_ = 0;
    std::int32_t visible_read_max_id_ = 0;
    std::array<std::int64_t, 12> media_viewport_ids_{};
    std::size_t media_viewport_count_ = 0;
    std::int64_t media_viewport_account_ = 0, media_viewport_dialog_ = 0;
    std::int32_t media_viewport_topic_ = 0;
    bool storage_settings_open_ = false;
    std::int64_t storage_settings_account_ = 0;
    void publish_media_viewport(const ConversationMetrics* metrics, float scroll);
    AppPhase last_auth_phase_ = AppPhase::Starting;
    std::int64_t editor_dialog_id_ = 0;
    std::int32_t reply_to_message_id_ = 0;
    // Positive only while the composer updates an already-confirmed outgoing
    // message.  It never shares the normal draft/reply path.
    std::int32_t editing_message_id_ = 0;
    Message editing_original_;
    std::string editing_submitted_text_;
    std::vector<DraftEntity> editing_submitted_entities_;
    std::uint64_t last_edit_serial_ = 0;
    DraftMap drafts_;
    bool recovery_open_ = false;
    std::size_t recovery_choice_ = 0;
    bool message_actions_open_ = false;
    bool message_search_open_ = false;
    std::size_t message_search_choice_ = 0;
    bool message_details_open_ = false;
    std::size_t message_details_choice_ = 0;
    std::size_t message_details_line_ = 0;
    std::vector<std::size_t> poll_vote_choices_;
    std::int64_t return_message_id_ = 0;
    bool return_to_search_ = false;
    std::uint64_t last_navigation_serial_ = 0;
    std::int64_t action_message_id_ = 0;
    std::int64_t action_dialog_id_ = 0;
    std::int32_t action_topic_id_ = 0;
    bool delete_confirmation_open_ = false;
    std::size_t message_action_choice_ = 0;
    bool link_viewer_open_ = false;
    std::vector<MessageLink> link_targets_;
    std::size_t link_target_choice_ = 0;
    std::size_t link_scroll_line_ = 0;
    bool reaction_picker_open_ = false;
    std::size_t reaction_choice_ = 0;
    bool forward_picker_open_ = false;
    std::size_t forward_source_dialog_index_ = 0;
    std::int64_t forward_source_message_id_ = 0;
    std::size_t forward_target_choice_ = 0;
    bool debug_open_ = false;
    bool debug_chord_latched_ = false;
    bool settings_open_ = false;
    SettingsItem settings_item_ = SettingsItem::Account;
    SettingsConfirmation settings_confirmation_ = SettingsConfirmation::None;
    std::size_t settings_confirmation_choice_ = 0;
    std::string logout_request_status_;
    UiPreferences preferences_;
    SettingsLocalStats settings_stats_;
    std::int64_t last_account_id_ = 0;
    bool media_viewer_open_ = false;
    std::size_t media_view_line_ = 0;
    mutable PhotoViewport photo_viewport_;
    bool photo_dragging_ = false;
    touchPosition photo_last_touch_{};
    std::int64_t media_viewer_message_id_ = 0;
    bool media_viewer_spoiler_authorized_ = false;
    std::int64_t media_viewer_authorized_media_id_ = 0;
    bool pending_media_spoiler_authorized_ = false;
    std::int64_t pending_media_authorized_media_id_ = 0;
    // A on a remote photo requests the file and remembers the user's intent;
    // the viewer opens only after the atomic .part -> final rename lands.
    std::int64_t pending_media_open_id_ = 0;
    bool attachment_picker_open_ = false;
    bool attachment_preview_open_ = false;
    bool attachment_photos_ = true;
    std::vector<app::upload::SourceFile> attachment_sources_;
    std::vector<std::size_t> attachment_visible_;
    std::size_t attachment_selected_ = 0;
    std::string attachment_error_;
    // The composer deliberately stays open under the picker. A sticker is a
    // one-tap send, and keeping the draft/editor alive makes a burst of
    // stickers or a text follow-up feel like an ordinary conversation.
    bool sticker_picker_open_ = false;
    StickerPickerTab sticker_tab_ = StickerPickerTab::Recent;
    std::size_t sticker_selected_ = 0;
    // Packs have a lightweight index page followed by one lazily expanded
    // document grid. The boolean avoids conflating a pack row with a sticker.
    bool sticker_pack_open_ = false;
    std::size_t sticker_pack_selected_ = 0;
    std::vector<MessageMedia> custom_emoji_picker_media_;
    std::uint64_t custom_emoji_picker_revision_ =
        static_cast<std::uint64_t>(-1);
    bool voice_recording_open_ = false;
    bool voice_preview_open_ = false;
    VoiceRecordingResult voice_preview_;
    std::string voice_error_;

    mutable MessageLayoutCache layout_;
    bool last_chat_open_ = false;
    std::int64_t last_dialog_id_ = 0;
    std::int32_t last_topic_id_ = 0;
    std::size_t last_message_count_ = 0;
    std::size_t focused_message_ = 0;
    std::int64_t focused_message_id_ = 0;
    std::int64_t last_message_id_ = 0;
    // The reader position is an independent document offset. Message focus
    // remains only for recovery actions and the visual focus rail.
    float conversation_scroll_ = 0.0f;
    float focused_content_offset_ = 0.0f;
    bool follow_latest_ = true;
    // Messages that arrived below the reader's position since the last time
    // the newest message was in focus.
    std::size_t unseen_below_ = 0;

    u32 repeat_mask_ = 0;
    std::uint64_t next_repeat_ms_ = 0;
};

}  // namespace tg3ds::ui
