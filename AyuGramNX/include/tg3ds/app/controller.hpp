#pragma once
#include <array>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <map>
#include <tuple>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "tg3ds/model.hpp"
#include "tg3ds/calls/session.hpp"
#include "tg3ds/app/cache.hpp"
#include "tg3ds/app/cache_write_job.hpp"
#include "tg3ds/app/runtime_write_job.hpp"
#include "tg3ds/app/presence.hpp"
#include "tg3ds/app/sponsored_messages.hpp"
#include "tg3ds/app/content_receipts.hpp"
#include "tg3ds/app/media_file_index.hpp"
#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/auth.hpp"
#include "tg3ds/mtproto/connection.hpp"
#include "tg3ds/mtproto/session_state.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/session.hpp"
#include "tg3ds/ui/event.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/avatar_cache.hpp"

namespace tg3ds::app {

// Where the controller's own diagnostics go.
//
// They were written to `stderr` behind a host-only environment variable, which
// on a console is nowhere at all — and several of the most important failures
// say nothing else. "could not advance pending outbox" is one: when the local
// queue cannot be saved, every send stops and no status, phase or error
// changes to say so. The entry point supplies a sink so those lines reach the
// log on the card.
void set_app_trace_sink(std::function<void(const std::string&)> sink);

namespace upload {
class ChecksumJob;
class StagingJob;
}

// Owns application state and translates transport events into a small, honest
// UI model. TelegramUi only renders this model and emits UiAction values.
class AppController {
public:
    AppController(std::string session_path, std::string state_path);
    ~AppController();
    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    void initialize();
    void pump();
    void dispatch(const ui::UiAction& action);
    void suspend_for_sleep();
    void resume_after_sleep();
    void shutdown();
    // Main thread, or the exclusive keyboard service owner.
    void set_foreground(bool foreground, bool interaction = false);
    void set_native_input(bool active);
    // Lid transitions, recorded to the on-card diagnostics log. Pocket mode is
    // invisible from the outside: this is how a session that slept anyway can
    // be told apart from one that stayed awake and lost the socket. Opening
    // the lid also brings a pending reconnect forward.
    void note_lid(bool closed);
    // APT told the title to sleep or woke it. With pocket mode on this should
    // never fire while the lid is the only thing that moved.
    void note_apt_sleep(bool sleeping);
    // Pocket mode is two policies, not one: APT must refuse sleep AND ndm must
    // be told to keep the infrastructure link, or the shell close hands the
    // radio to StreetPass and the socket dies under a console that never slept.
    void set_pocket_mode(bool enabled);
    // Enable asynchronous recoverable checkpoints in the interactive app.
    // Explicit destructive actions and shutdown retain strict barriers.
    void enable_background_work() { background_work_enabled_ = true; }

    const AppModel& model() const;
    bool should_exit() const;

private:
    SponsoredState sponsored_;
    void pump_sponsored();
    void append_sponsored_messages();
    void dispatch_sponsored(const ui::UiAction& action);
    bool handle_sponsored_event(const mtproto::ConnectionEvent& event);
    void reset_sponsored();
#if defined(TG3DS_TESTING)
    friend struct AppControllerTestAccess;
#endif
    // One outgoing RPC at a time keeps ordering deterministic, while the SD
    // outbox may contain a conversational burst. Records are bound to peers,
    // never UI indexes, and every random_id survives retries/restarts.
    struct PendingSend {
        bool active = false;
        std::string text;
        std::vector<mtproto::ApiTextEntity> entities;
        std::int64_t random_id = 0;
        mtproto::ApiInputPeer peer;
        MessageState state = MessageState::Sending;
        std::string error;
        // Newest confirmed id in the conversation when the send started, so
        // an "unknown" delivery can be verified against a fresh history page.
        std::int32_t after_id = 0;
        // Stable target id for a normal Telegram reply. It is persisted in
        // the durable outbox because a retry must never lose its context.
        std::int32_t reply_to_message_id = 0;
        // Zero is an ordinary conversation; a positive value permanently
        // binds this queued payload to that forum topic across navigation,
        // reconnects and restarts.
        std::int32_t topic_id = 0;
        // A forward is its own durable message type. Keeping the source
        // peer/id alongside the destination random_id means reconnect/retry
        // never turns it into a copied text send or loses Telegram's normal
        // attribution/caption semantics.
        bool is_forward = false;
        // Telegram's "Hide sender name", carried from the action all the way
        // to the durable record so a retry forwards the way it was asked.
        bool forward_drop_author = false;
        mtproto::ApiInputPeer forward_from_peer;
        std::int32_t forward_message_id = 0;
        mtproto::ApiMediaKind forward_media_kind =
            mtproto::ApiMediaKind::None;
        MediaKind media_kind = MediaKind::None;
        mtproto::ApiMedia remote_media;
        std::string local_path;
        // Kept only until an incremental private copy has completed. Its
        // presence blocks all upload RPCs and survives an app restart.
        std::string source_path;
        std::string file_name;
        std::string mime_type;
        std::string md5_checksum;
        std::int64_t file_size = 0;
        std::int64_t file_id = 0;
        std::int32_t uploaded_parts = 0;
        std::int32_t total_parts = 0;
        std::int64_t prepared_bytes = 0;
        // Ephemeral proof that the complete private staged file still matches
        // md5_checksum. It is deliberately not persisted across a restart.
        bool integrity_verified = false;
        std::int32_t duration = 0;
        std::vector<std::uint8_t> waveform;

        bool has_attachment() const {
            return media_kind == MediaKind::Photo ||
                   media_kind == MediaKind::File ||
                   media_kind == MediaKind::Voice;
        }

        bool has_remote_sticker() const {
            return media_kind == MediaKind::Sticker &&
                   remote_media.kind == mtproto::ApiMediaKind::Sticker &&
                   remote_media.has_file_reference();
        }

        bool needs_preparation() const {
            return has_attachment() && !source_path.empty();
        }
    };

    // Server-side message actions are not outbox records: Telegram replies
    // with an authoritative mutation/update, and a broken connection leaves
    // the original cache untouched until a history/update reconciliation can
    // prove the result.  Keeping the target peer/id here prevents a UI index
    // shift from applying a later RPC result to another dialog.
    struct PendingConfirmedEdit {
        bool active = false;
        mtproto::ApiInputPeer peer;
        std::int32_t message_id = 0;
        std::string text;
        std::int64_t account_id = 0;
        std::int32_t topic_id = 0;
    };

    struct PendingConfirmedDelete {
        bool active = false;
        mtproto::ApiInputPeer peer;
        std::int32_t message_id = 0;
        std::int64_t account_id = 0;
        std::int32_t topic_id = 0;
    };

    // A reaction has no random-id/idempotency key in the Telegram method.
    // Keep it outside the durable message outbox and leave the visible chips
    // untouched until the server's update arrives.
    struct PendingConfirmedReaction {
        bool active = false;
        mtproto::ApiInputPeer peer;
        std::int32_t message_id = 0;
        std::string emoji;
        std::int64_t account_id = 0;
        std::int32_t topic_id = 0;
    };

    // Changes accepted while a history snapshot is travelling back must be
    // replayed over it. The journal is bounded; an overflow rejects that
    // snapshot and requests a fresh one instead of rolling live state back.
    struct HistoryMutation {
        mtproto::ApiMessage message;
        bool deleted = false;
        bool edited = false;
    };
    struct HistoryChanges {
        std::vector<HistoryMutation> mutations;
        std::size_t bytes = 0;
        bool invalidated = false;
    };

    // User-invoked tools are separate from background history pagination.
    enum class MessageToolKind { None, Search, Jump, Vote, Callback, Refresh, Profile };
    struct MessageToolRequest {
        MessageToolKind kind = MessageToolKind::None;
        std::int64_t request_id = 0;
        std::int64_t account_id = 0;
        mtproto::ApiInputPeer peer;
        std::int32_t topic_id = 0;
        std::int32_t message_id = 0;
        std::string query;
        MessageSearchFilter filter = MessageSearchFilter::Text;
        bool append = false;
        std::int32_t offset_id = 0;
        std::uint64_t connection_generation = 0;
        HistoryChanges changes;
    };
    MessageToolRequest message_tool_;
    void dispatch_message_tool(const ui::UiAction& action);
    bool handle_message_tool_event(const mtproto::ConnectionEvent& event);
    bool send_message_tool(MessageToolRequest request, std::vector<std::uint8_t> bytes);
    bool message_tool_context_matches(const MessageToolRequest& request) const;
    void finish_message_tool(const std::vector<std::uint8_t>& body);
    void reset_message_tools();
    Message project_message_tool(const mtproto::ApiMessage& message) const;

    ui::AvatarDownloadRequest requested_avatar_;
    void maybe_request_avatar();
    bool current_avatar_request(const ui::AvatarDownloadRequest&) const;
    enum class MediaRequestKind : std::uint8_t {
        Thumbnail,
        Voice,
        Photo,
        Sticker,
        Document,
        Avatar,
        SponsoredThumbnail,
    };

    enum class MediaTransportPhase : std::uint8_t {
        Idle,
        FetchingConfig,
        ExchangingKey,
        ExportingAuthorization,
        ConnectingImport,
        ImportingAuthorization,
        ConnectingReady,
        Ready,
    };

    enum class UpdateSyncPhase : std::uint8_t {
        Idle,
        LoadingState,
        LoadingDifference,
    };

    struct PendingMedia {
        std::vector<std::uint8_t> sponsored_random_id;
        std::int64_t sponsored_account = 0;
        std::uint64_t sponsored_generation = 0;
        bool sponsored_photo = false;
        ui::AvatarDownloadRequest avatar;
        bool active = false;
        std::int32_t message_id = 0;
        // Survives history-window eviction while a file/CPU job is in flight.
        std::int64_t expires_at = 0;
        mtproto::ApiInputPeer peer;
        mtproto::ApiMedia media;
        MediaRequestKind kind = MediaRequestKind::Thumbnail;
        // Custom emoji are document-level presentation assets, not chat
        // attachments. Keeping their id separate prevents either a thumbnail
        // or full TGS result from being written onto an unrelated message.
        std::int64_t custom_emoji_document_id = 0;
        // A tiny inline thumbnail must not replace a user's current chat
        // status with transport copy or claim that a message download failed.
        bool silent = false;
        std::string path;
        std::int64_t offset = 0;
    };

    void complete_sponsored_media(const PendingMedia& pending,
                                  std::vector<std::uint8_t> bytes);

    struct MediaFailure {
        std::int32_t message_id = 0;
        mtproto::ApiInputPeer peer;
        MediaRequestKind kind = MediaRequestKind::Thumbnail;
        std::string detail;
    };

    struct DialogLiveDeletion {
        mtproto::ApiPeerRef peer;
        std::int32_t message_id = 0;
    };

    struct DialogLiveMessageFlags {
        mtproto::ApiPeerRef peer;
        std::int32_t message_id = 0;
        bool clear_media_unread = false;
        bool has_pinned = false;
        bool pinned = false;
    };

    struct PendingDialogPin {
        bool active = false;
        mtproto::ApiInputPeer peer;
        std::int32_t folder_id = 0;
        bool pinned = false;
    };

    struct DialogLivePinUpdate {
        std::int32_t folder_id = 0;
        bool full_order = false;
        bool pinned = false;
        mtproto::ApiPeerRef peer;
        std::vector<mtproto::ApiPeerRef> order;
    };

    struct ChannelAvailableRange {
        std::int64_t channel_id = 0;
        // Telegram names this available_min_id, but its documented meaning is
        // the greatest unavailable id. Messages <= this boundary are hidden.
        std::int32_t max_unavailable_id = 0;
    };

    // Explicit user downloads outrank background thumbnails/voice caching and
    // survive an offline click until the main transport reconnects.  Keeping
    // the media kind here also gives failed voice downloads the same retry
    // contract as photos.
    struct RequestedMedia {
        bool active = false;
        std::int32_t message_id = 0;
        mtproto::ApiInputPeer peer;
        // A message id is only unique inside its exact forum thread route.
        // Preserve the topic while an explicit download waits for transport.
        std::int32_t topic_id = 0;
        MediaRequestKind kind = MediaRequestKind::Photo;
        bool reference_refresh_attempted = false;
        std::int64_t media_id = 0;
    };

    struct AuthKeyTask {
        bool done = false;
        bool success = false;
        mtproto::AuthKey auth_key{};
        std::int64_t time_offset = 0;
        std::int64_t server_salt = 0;
        std::string server_address;
        std::uint16_t server_port = 0;
        std::string error;
        std::string debug_detail;
        std::int32_t dc_id = 0;
    };

    bool initialize_session_state(std::string& error);
    bool save_runtime_state(std::string& error);
    struct RuntimeCheckpoint {
        std::unique_ptr<RuntimeWriteJob> job;
        std::string path;
        mtproto::AuthKeyId key{};
        mtproto::SessionState latest;
        bool dirty = false;
        std::int64_t next_write_us = 0;
    };
    bool request_runtime_checkpoint(std::string& error, bool media = false);
    void pump_runtime_checkpoints();
    void pump_runtime_checkpoint(RuntimeCheckpoint& checkpoint);
    void drain_runtime_checkpoints();
    void drain_runtime_checkpoint(RuntimeCheckpoint& checkpoint);

    bool load_dialog_cache(std::string& error);
    bool save_dialog_cache(std::string& error);
    bool request_cache_checkpoint(std::string& error);
    bool write_dialog_cache(std::string& error, bool background);
    void poll_cache_writer();
    void drain_cache_writer();
    void invalidate_durable_cache();
    enum class CacheContinuationKind { None, AccountState, AccountDifference, ChannelDifference, Dialogs };
    struct CacheContinuation {
        CacheContinuationKind kind = CacheContinuationKind::None;
        std::uint64_t revision = 0, epoch = 0, connection = 0, reconciliation = 0;
        std::int64_t account = 0, channel = 0;
        bool more = false, reconcile_account = false;
        std::int32_t timeout = 0;
    };
    bool checkpoint_then(CacheContinuation continuation, std::string& error);
    void complete_cache_continuations();
    void apply_cache_continuation(const CacheContinuation& continuation);
    void cancel_cache_continuations();
    void fail_cache_continuations();
    bool cache_continuation_pending() const;
    void require_dialog_reconciliation();
    using ReadScope = std::tuple<int, std::int64_t, std::int32_t>;
    using ReadWatermarks = std::map<ReadScope, std::int32_t>;
    ReadWatermarks cache_read_watermarks(const cache::DialogCacheSnapshot& snapshot) const;
    std::int32_t durable_read_limit(const mtproto::ApiInputPeer& peer, std::int32_t topic = 0) const;
    void bound_history_cache();
    bool history_action_matches(const ui::UiAction& action) const;
    bool start_connection();
    bool begin_native_login();
    bool start_auth_key_exchange(
        std::int32_t dc_id,
        const std::vector<mtproto::AuthDcOption>& endpoints);
    bool request_auth_config();
    bool request_login_qr();
    bool begin_qr_migration(const mtproto::AuthLoginToken& token);
    void use_phone_login();
    void enter_session_revoked();
    void poll_native_login();
    void stop_native_login_thread();
    void cancel_native_login();
    bool submit_login_input(const std::string& input);
    bool send_auth_request(const std::vector<std::uint8_t>& body,
                           std::string& error);
    void handle_auth_result(const mtproto::ConnectionEvent& event);
    void handle_auth_error(const mtproto::ConnectionEvent& event);
    void complete_native_login(std::int64_t user_id);
    bool resume_auth_connection(const std::string& reason);
    bool finish_auth_resume();
    bool start_auth_resume_connection();
    void pump_auth_watchdog();
    bool recover_from_clock_skew();
    void schedule_reconnect(const std::string& debug_detail);
    void maybe_reconnect();
    void schedule_dialog_sync_retry(const std::string& debug_detail);
    void maybe_retry_dialog_sync();
    bool begin_update_sync(bool initialize_api = false);
    void schedule_update_sync(const std::string& debug_detail);
    void maybe_retry_update_sync();
    void finish_update_state(const mtproto::UpdateState& state);
    void finish_update_difference(const mtproto::DifferenceResult& result);
    bool begin_channel_update_sync();
    void schedule_channel_update_sync(std::int64_t channel_id,
                                      const std::string& debug_detail,
                                      bool immediate = false);
    void maybe_retry_channel_update_sync();
    void finish_channel_difference(
        const mtproto::ChannelDifferenceResult& result);
    void retry_connection();
    bool begin_contacts_load(bool initialize_api);
    bool begin_dialogs_load(bool initialize_api = false,
                            std::int32_t folder_id = 0);
    bool begin_more_dialogs_load();
    void maybe_load_more_dialogs();
    bool update_dialogs_offset(const mtproto::DialogsResult& result,
                               std::int32_t folder_id);
    // The three lookups added alongside the folder work: a username, the
    // allowed reaction set, and the account's folders. Each is one request in
    // flight at a time, matched by its own id.
    bool begin_resolve_username(const std::string& username);
    void finish_resolve_username(const std::vector<std::uint8_t>& body);
    bool begin_available_reactions_load();
    void finish_available_reactions_load(const std::vector<std::uint8_t>& body);
    bool begin_dialog_filters_load();
    void finish_dialog_filters_load(const std::vector<std::uint8_t>& body);
    // Speech to text, the same shape: one in flight, matched by its id, and
    // the message it belongs to remembered so a late answer cannot be shown
    // under a different voice message.
    bool begin_transcribe_audio(std::int32_t message_id);
    void finish_transcribe_audio(const std::vector<std::uint8_t>& body);
    // Deleting a whole conversation. One at a time, like every other simple
    // request here; the answer is an affected-history record this client only
    // needs as an acknowledgement before refreshing the list.
    bool begin_delete_chat(std::size_t dialog_index, bool revoke);
    void finish_delete_chat();
    std::int64_t delete_chat_request_id_ = 0;
    std::int64_t resolve_username_request_id_ = 0;
    std::string resolve_username_pending_;
    std::int64_t available_reactions_request_id_ = 0;
    std::int64_t dialog_filters_request_id_ = 0;
    std::int64_t transcribe_request_id_ = 0;
    std::int64_t transcribe_pending_message_ = 0;

    void open_archive();
    void close_archive();
    void open_forum(std::size_t dialog_index);
    void close_forum();
    bool begin_forum_topics_load(bool more = false);
    void finish_forum_topics_load(const mtproto::ForumTopicsResult& result);
    void fail_forum_topics_load(const std::string& detail);
    bool begin_forum_topic_history_load(std::size_t topic_index);
    bool begin_older_forum_topic_history_load();
    bool request_forum_topic_history_page(bool initialize_api = false);
    void merge_forum_topic_history_page(const mtproto::HistoryResult& result);
    void finish_forum_topic_history_load(const std::string& status,
                                         const std::string& detail,
                                         bool loaded, bool complete);
    cache::ForumTopicsCache* forum_cache(
        const mtproto::ApiInputPeer& peer);
    const cache::ForumTopicsCache* forum_cache(
        const mtproto::ApiInputPeer& peer) const;
    cache::ForumTopicHistoryCache* forum_topic_history(
        const mtproto::ApiInputPeer& peer, std::int32_t topic_id,
        bool create);
    const cache::ForumTopicHistoryCache* forum_topic_history(
        const mtproto::ApiInputPeer& peer, std::int32_t topic_id) const;
    bool toggle_dialog_pin(std::size_t dialog_index);
    void finish_dialog_pin(const std::vector<std::uint8_t>& body);
    bool begin_top_peers_load();
    bool begin_recent_stickers_load(bool initialize_api = false);
    bool begin_faved_stickers_load(bool initialize_api = false);
    bool begin_all_stickers_load(bool initialize_api = false);
    bool begin_custom_emoji_packs_load(bool initialize_api = false);
    bool begin_sticker_pack_load(std::size_t pack_index,
                                 StickerPickerTab source_tab,
                                 bool initialize_api = false);
    bool maybe_begin_queued_sticker_pack_load();
    bool begin_custom_emoji_documents_load(
        const std::vector<std::int64_t>& document_ids,
        bool initialize_api = false);
    void remember_opened_custom_emoji_documents(
        const std::vector<ui::DraftEntity>& entities);
    // Returns only unresolved ids referenced by the active history, ordered
    // newest-first. Both text entities and reaction chips use Telegram's same
    // custom-emoji document API, so keeping this selection in one place
    // prevents one surface from silently becoming a raw document id label.
    std::vector<std::int64_t> unresolved_visible_custom_emoji_ids(
        const std::vector<mtproto::ApiMessage>& history) const;
    void maybe_load_visible_custom_emojis();
    void finish_custom_emoji_documents_load(
        const std::vector<std::uint8_t>& body);
    void fail_custom_emoji_documents_load(const std::string& detail);
    bool begin_logout();
    void complete_logout();
    bool clear_cached_history();
    void apply_history_retention(std::int32_t days);
    bool message_expired(const mtproto::ApiMessage& message) const;
    bool purge_message_privacy(bool force = false, bool legacy = false);
    void remember_expired_message(const mtproto::ApiMessage& message);
    void queue_private_media(const mtproto::ApiMedia& media);
    std::string private_media_path(const mtproto::ApiMedia& media) const;
    bool clean_private_media(bool all);
    bool checkpoint_private_cache();
    void refresh_storage_stats();
    void pump_storage_stats();
    bool remove_cached_media(std::string* error = nullptr);
    bool load_pending_send(std::string& error);
    bool persist_pending_send(std::string& error);
    bool clear_pending_send(bool confirmed = false);
    void clear_all_pending_sends();
    bool remove_pending_send(std::int64_t random_id);
    // Telegram answers bursts with FLOOD_WAIT_N. Requests are refused until
    // the deadline passes instead of retrying into a longer ban.
    bool flood_wait_active();
    bool begin_history_load(std::size_t dialog_index, bool initialize_api);
    bool begin_older_history_load();
    void invalidate_history_load();
    void record_history_change(const mtproto::ApiMessage& message,
                               bool deleted = false, bool edited = false,
                               bool mark_edited = true);
    static bool merge_history_window(
        std::vector<mtproto::ApiMessage>& history,
        std::vector<mtproto::ApiMessage>& page, bool prepend,
        bool reached_beginning, bool previously_complete,
        const HistoryChanges& changes, std::int32_t max_unavailable_id);
    bool request_history_page(bool initialize_api);
    bool send_message_to_selected(
                                  const std::string& draft,
                                  const std::vector<ui::DraftEntity>& entities,
                                  std::int32_t reply_to_message_id = 0,
                                  std::int32_t topic_id = 0);
    bool send_attachment_to_selected(const std::string& path,
                                     MediaKind kind,
                                     const std::string& caption,
                                     const std::vector<ui::DraftEntity>& entities,
                                     std::int32_t reply_to_message_id = 0,
                                     std::int32_t topic_id = 0);
    bool send_voice_to_selected(
        const std::string& path, std::int32_t duration,
        const std::vector<std::uint8_t>& waveform,
        const std::string& md5_checksum,
        std::int32_t reply_to_message_id = 0,
        std::int32_t topic_id = 0);
    bool send_sticker_to_selected(std::size_t sticker_index,
                                  StickerPickerTab tab,
                                  std::int32_t reply_to_message_id = 0,
                                  std::int32_t topic_id = 0);
    bool forward_confirmed_message(std::size_t source_dialog_index,
                                   std::int32_t source_message_id,
                                   std::size_t target_dialog_index,
                                   bool drop_author = false);
    bool edit_confirmed_message(std::size_t dialog_index,
                                std::int32_t message_id,
                                const std::string& text,
                                const std::vector<MessageEntity>& entities = {});
    const std::vector<mtproto::ApiMessage>* action_history(std::size_t dialog_index) const;
    bool delete_confirmed_message(std::size_t dialog_index,
                                  std::int32_t message_id);
    bool react_to_confirmed_message(std::size_t dialog_index,
                                    std::int32_t message_id,
                                    const std::string& emoji);
    const mtproto::ApiMessage* confirmed_outgoing_message(
        std::size_t dialog_index, std::int32_t message_id) const;
    const mtproto::ApiMessage* confirmed_forwardable_message(
        std::size_t dialog_index, std::int32_t message_id) const;
    const mtproto::ApiMessage* confirmed_reactable_message(
        std::size_t dialog_index, std::int32_t message_id) const;
    void finish_confirmed_edit(const std::vector<std::uint8_t>& body);
    void finish_confirmed_delete(const std::vector<std::uint8_t>& body);
    void finish_confirmed_reaction(const std::vector<std::uint8_t>& body);
    void refresh_after_confirmed_mutation(const mtproto::ApiInputPeer& peer,
                                          const std::string& reason,
                                          std::int32_t topic_id = 0);
    bool reply_target_valid(std::size_t history_index,
                            std::int32_t message_id) const;
    bool selected_compose_context(
        std::int32_t topic_id, mtproto::ApiInputPeer& peer,
        const std::vector<mtproto::ApiMessage>*& history) const;
    static bool reply_target_valid(
        const std::vector<mtproto::ApiMessage>& history,
        std::int32_t message_id);
    bool toggle_sticker_favorite(std::size_t sticker_index,
                                 StickerPickerTab tab);
    bool begin_pending_attachment_preparation();
    void pump_attachment_preparation();
    void cancel_attachment_preparation();
    bool begin_pending_attachment_verification();
    void pump_attachment_verification();
    void cancel_attachment_verification();
    bool request_media_download(std::size_t message_index,
                                bool replace_cached = false);
    bool refresh_requested_media_reference();
    bool queue_media_request(const PendingMedia& pending,
                             std::vector<std::uint8_t> request);
    bool request_media_config();
    void prepare_media_transport();
    bool start_media_key_exchange(
        std::int32_t dc_id,
        const std::vector<mtproto::AuthDcOption>& endpoints);
    void poll_media_key_exchange();
    void stop_media_key_thread();
    bool start_media_connection(MediaTransportPhase connecting_phase);
    bool send_pending_media_request();
    void pump_media_connection();
    void handle_media_connection_event(
        const mtproto::ConnectionEvent& event);
    void finish_media_result(const mtproto::ConnectionEvent& event);
    void fail_media_request(const std::string& detail);
    void remember_media_failure(std::int32_t message_id,
                                const mtproto::ApiInputPeer& peer,
                                MediaRequestKind kind, const std::string& detail);
    void reset_media_transport(bool clear_pending);
    void remove_media_session_cache(std::int32_t dc_id,
                                    std::int64_t user_id);
    bool submit_pending_send();
    bool submit_pending_upload_part();
    bool submit_pending_payload();
    void finish_upload_part(const std::vector<std::uint8_t>& body);
    void continue_pending_queue();
    void mark_pending_send(MessageState state, const std::string& error);
    bool pending_send_visible() const;
    PendingSend* pending_send_for_message(std::size_t message_index);
    const PendingSend* pending_send_for_message(
        std::size_t message_index) const;
    void finish_send_failure(const std::string& detail);
    void discard_staged_attachment(const PendingSend& pending);
    void merge_history_page(const mtproto::HistoryResult& result);
    void finish_contacts_load(const mtproto::ContactsResult& result);
    void schedule_contact_search(const std::string& query);
    void maybe_begin_contact_search();
    void finish_contact_search(const mtproto::ContactSearchResult& result,
                               const std::string& query);
    void fail_contact_search(const std::string& detail);
    void discard_search_only_contacts();
    void promote_search_result(std::size_t dialog_index);
    void finish_dialogs_load(const mtproto::DialogsResult& result);
    void finish_top_peers_load(const mtproto::TopPeersResult& result);
    void complete_contacts_load(bool ranked, bool ranking_unavailable);
    void finish_history_load(const std::string& status,
                             const std::string& detail,
                             bool commit_history, bool reached_beginning);
    bool maybe_request_custom_emoji_media();
    bool maybe_request_sticker_preview();
    std::int64_t preview_sticker_id_=0,preview_sticker_account_=0;
    void maybe_request_media();
    void rebuild_model();
    void refresh_custom_emoji_model();
    void refresh_media_projection(const PendingMedia& pending);
    void defer_media_completion(mtproto::FileResult& file_result,
        const PendingMedia& pending, ui::MediaCpuJob job, unsigned stage);
    void pump_media_completion();
    void cancel_media_completion(bool barrier = false);
    void set_media_viewport(const ui::UiAction& action);
    std::vector<std::size_t> media_window_indices(
        const std::vector<mtproto::ApiMessage>& history) const;
    std::vector<std::int64_t> media_window_emoji_ids(
        const std::vector<mtproto::ApiMessage>& history) const;
    void invalidate_media_files(const std::string& path);
    MediaFileIndex media_file_index_;
    void refresh_capabilities();
    std::size_t history_index_for_dialog(std::size_t dialog_index) const;
    std::size_t dialog_index_for_peer(const mtproto::ApiInputPeer& peer) const;
    std::size_t canonical_index_for_peer(
        const mtproto::ApiInputPeer& peer) const;
    mtproto::ApiInputPeer peer_for_dialog(std::size_t dialog_index) const;
    bool peer_writable(const mtproto::ApiInputPeer& peer) const;
    std::string title_for_dialog(std::size_t dialog_index) const;
    void handle_connection_event(const mtproto::ConnectionEvent& event);
    void ensure_calls();
    void pump_calls();
    void dispatch_call(const ui::UiAction& action);
    bool handle_call_event(const mtproto::ConnectionEvent& event);
    void apply_call_updates(const std::vector<std::uint8_t>& body, const mtproto::UpdatesResult& updates);
    void stop_calls(bool notify);
    std::unique_ptr<calls::CallSession> calls_;

    void set_error(const std::string& status, const std::string& detail);

    // Live updates and dialog metadata.
    bool apply_updates(const mtproto::UpdatesResult& updates);
    bool apply_new_message(const mtproto::ApiMessage& message);
    bool apply_edited_message(const mtproto::ApiMessage& message,
                              bool mark_edited = true);
    bool apply_message_reactions(
        const mtproto::ApiPeerRef& peer, std::int32_t message_id,
        const std::vector<mtproto::ApiReaction>& reactions);
    bool apply_deleted_messages(const std::vector<std::int32_t>& ids,
                                const mtproto::ApiPeerRef& peer = {});
    bool apply_read_message_contents(
        const std::vector<std::int32_t>& ids,
        const mtproto::ApiPeerRef& peer = {});
    bool apply_pinned_messages(const std::vector<std::int32_t>& ids,
                               const mtproto::ApiPeerRef& peer,
                               bool pinned);
    bool apply_dialog_pin(const mtproto::ApiPeerRef& peer,
                          std::int32_t folder_id, bool pinned,
                          bool track_live = true);
    bool apply_pinned_dialog_order(
        const std::vector<mtproto::ApiPeerRef>& order,
        std::int32_t folder_id, bool has_order,
        bool track_live = true);
    void normalize_dialog_pin_order(std::int32_t folder_id);
    bool dialog_is_pinned(const mtproto::ApiInputPeer& peer,
                          std::int32_t folder_id) const;
    void promote_dialog_peer(const mtproto::ApiInputPeer& peer,
                             std::int32_t folder_id);
    bool apply_folder_peers(
        const std::vector<mtproto::ApiFolderPeer>& folder_peers);
    bool apply_channel_available_messages(std::int64_t channel_id,
                                          std::int32_t max_unavailable_id);
    std::int32_t channel_max_unavailable_id(std::int64_t channel_id) const;
    std::int64_t update_channel_id(const mtproto::ApiUpdate& update) const;
    bool update_target_is_known(const mtproto::ApiUpdate& update) const;
    bool update_needs_dialog_reconciliation(
        const mtproto::ApiUpdate& update) const;
    bool apply_update_content(const mtproto::ApiUpdate& update);
    bool apply_channel_update(const mtproto::ApiUpdate& update,
                              bool enforce_ledger,
                              bool& state_changed);
    mtproto::ChannelUpdateState* channel_update_state(
        std::int64_t channel_id);
    const mtproto::ChannelUpdateState* channel_update_state(
        std::int64_t channel_id) const;
    mtproto::ApiInputPeer channel_input_peer(
        std::int64_t channel_id) const;
    void seed_channel_update_state(std::int64_t channel_id,
                                   std::int32_t pts);
    std::size_t ensure_user_dialog(const mtproto::ApiUser& user,
                                   bool from_search = false);
    std::size_t ensure_chat_dialog(const mtproto::ApiChat& chat,
                                   bool from_search = false);
    std::size_t canonical_index_for_user_id(std::int64_t user_id) const;
    std::size_t canonical_index_for_peer_ref(
        const mtproto::ApiPeerRef& peer) const;
    void append_canonical_slot();
    void touch_recent(const mtproto::ApiPeerRef& peer);
    std::int32_t latest_known_message_id(std::size_t canonical_index) const;
    // Read-only notification settings and transient live-message notices.
    struct NotifyQuery {
        mtproto::ApiNotifyScope scope = mtproto::ApiNotifyScope::Unsupported;
        mtproto::ApiInputPeer peer;
        std::int32_t topic_id = 0;
        std::uint64_t revision = 0;
    };
    std::vector<cache::PeerNotifyCache> peer_notify_settings_;
    std::array<mtproto::ApiNotifySettings, 3> category_notify_settings_{};
    std::array<std::uint64_t, 3> category_notify_revisions_{};
    std::vector<NotifyQuery> notify_queries_;
    std::int64_t notify_request_id_ = 0;
    std::int64_t notify_retry_us_ = 0;
    std::uint64_t notify_revision_ = 0;
    std::uint64_t dialogs_notify_revision_ = 0;
    std::uint64_t forum_notify_revision_ = 0;
    std::uint64_t notification_sequence_ = 0;
    std::int32_t notification_started_at_ = 0;
    std::uint8_t notify_categories_ready_ = 0;
    bool notifications_caught_up_ = false;
    bool live_notice_context_ = false;
    bool read_cache_dirty_ = false;
    std::int64_t read_cache_retry_us_ = 0;
    void reset_notifications(bool clear_settings);
    void enqueue_notify_query(mtproto::ApiNotifyScope scope, const mtproto::ApiInputPeer& peer = {}, std::int32_t topic_id = 0);
    void maybe_send_notify_query();
    bool handle_notify_query_event(const mtproto::ConnectionEvent& event);
    bool store_notify_settings(mtproto::ApiNotifyScope scope, const mtproto::ApiInputPeer& peer,
        std::int32_t topic_id, const mtproto::ApiNotifySettings& settings,
        std::uint64_t response_revision = ~std::uint64_t{0});
    bool apply_notify_update(const mtproto::ApiUpdate& update);
    bool notification_is_allowed(const mtproto::ApiInputPeer& peer, std::int32_t topic_id);
    void queue_live_notice(const mtproto::ApiMessage& message);
    void retry_read_cache();
    void mark_read(std::size_t canonical_index, std::int32_t target);
    void mark_visible_read(const ui::UiAction& action);
    void queue_topic_read_report(cache::ForumTopicHistoryCache& history, bool immediate);
    // Appends one line to the on-card diagnostics log. A failure a user can
    // send as a file beats a failure they have to describe from memory, and
    // an unattended console has no other way to report one.
    void log_diagnostic(const char* category, const std::string& text) const;
    void trace_read_ledger(const char* event, std::size_t index) const;
    void queue_read_report(std::size_t canonical_index, bool immediate);
    void maybe_send_read_report(bool force = false);
    void finish_read_report(const std::vector<std::uint8_t>& body);
    void fail_read_report(const std::string& detail);
    void requeue_active_read_report(bool immediate);
    bool apply_read_update(const mtproto::ApiUpdate& update);
    void maybe_refresh_after_updates();
    mtproto::ApiPeerRef peer_ref_for(const mtproto::ApiInputPeer& peer) const;

    std::string session_path_;
    std::string state_path_;
    std::string flood_wait_path_;
    std::string diagnostics_path_;
    std::size_t logged_dropped_hints_ = 0;
    // Cold-start login bootstrap: retried automatically while the console is
    // still bringing its Wi-Fi up, instead of parking on "Press Y".
    bool schedule_login_retry(const std::string& reason);
    void maybe_retry_login();
    std::int64_t next_login_retry_us_ = 0;
    std::size_t login_retry_attempt_ = 0;
    bool lid_closed_ = false;
    bool lid_known_ = false;
    std::int64_t lid_closed_at_us_ = 0;
    std::string cache_path_;
    std::string outbox_path_;
    AppModel model_;
    bool background_work_enabled_ = false;
    bool suspended_ = false;
    std::unique_ptr<cache::WriteJob> cache_write_;
    std::uint64_t cache_revision_ = 0, cache_write_revision_ = 0;
    std::uint64_t cache_committed_revision_ = 0, cache_continuation_epoch_ = 1;
    std::uint64_t reconciliation_generation_ = 1, dialogs_reconciliation_generation_ = 0;
    std::array<CacheContinuation, 3> cache_continuations_{};
    std::int64_t cache_write_account_ = 0;
    std::int64_t durable_cache_account_ = 0;
    ReadWatermarks durable_read_watermarks_, writing_read_watermarks_;
    mtproto::UpdateState durable_update_state_, writing_update_state_;
    std::vector<mtproto::ChannelUpdateState> durable_channel_states_, writing_channel_states_;
    bool durable_has_update_state_ = false, writing_has_update_state_ = false;
    std::int64_t media_viewport_account_ = 0, media_viewport_dialog_ = 0;
    std::int32_t media_viewport_topic_ = 0;
    std::vector<std::int64_t> media_viewport_ids_;
    std::uint64_t media_work_revision_ = 1;
    std::uint64_t emoji_scan_revision_ = 0, media_scan_revision_ = 0;
    std::int64_t emoji_scan_retry_us_ = 0, media_scan_retry_us_ = 0;
    bool model_batching_ = false, model_rebuild_pending_ = false;
    struct MediaCompletion {
        bool active = false;
        std::int64_t account = 0;
        std::uint64_t connection_generation = 0, token = 0;
        unsigned stage = 0;
        PendingMedia pending;
        mtproto::FileResult file_result;
        ui::MediaCpuJob job;
    } media_completion_;
    unsigned media_resume_stage_ = 0;
    ui::MediaCpuResult media_resume_result_;
    mtproto::FileResult media_resume_file_result_;
    struct StorageStatFile {
        std::string path;
        unsigned category = 0;  // dialog cache, media, outbox
    };
    std::vector<StorageStatFile> storage_stat_files_;
    std::size_t storage_stat_cursor_ = 0;
    std::int64_t storage_stat_bytes_[3] = {};
    bool storage_stats_dirty_ = false;
    bool storage_stats_requested_ = false;
    bool foreground_ = false, native_input_ = false, outgoing_enabled_ = false;
    std::int64_t last_interaction_us_ = 0;
    std::int64_t outgoing_account_ = 0;
    std::uint64_t outgoing_generation_ = ~std::uint64_t{0};
    bool online_known_ = false, online_sent_ = false;
    std::int64_t online_request_ = 0, online_due_us_ = 0;
    struct ActivityTarget {
        mtproto::ApiInputPeer peer;
        std::int32_t topic = 0;
        mtproto::ApiActivity kind = mtproto::ApiActivity::None;
    } activity_wanted_, activity_sent_;
    std::int64_t activity_request_ = 0, activity_until_us_ = 0, activity_due_us_ = 0;
    std::vector<ContentReceipt> content_receipts_;
    std::int64_t content_request_ = 0, content_due_us_ = 0;
    bool content_store_ok_ = true, content_dirty_ = false;
    std::string content_store_path() const;
    void reconcile_outgoing_context();
    void pump_outgoing_status(std::int64_t now_us);
    void stop_outgoing_status();
    void dispatch_activity(const ui::UiAction& action);
    void dispatch_content_receipt(const ui::UiAction& action);
    // ── AyuGram NX (source/app/ayu_hooks.cpp) ───────────────────────────────
    // Ghost mode: the one canonical history whose read receipt may go out
    // while sendReadPackets is off — the chat just written in, when
    // markReadAfterSend is on. SIZE_MAX when none.
    std::size_t ayu_read_index_ = static_cast<std::size_t>(-1);
    void ayu_open_history();
    std::string ayu_title_for_index(std::size_t canonical_index) const;
    void ayu_record_deleted(const mtproto::ApiMessage& message,
                            const mtproto::ApiPeerRef& peer,
                            std::size_t canonical_index);
    void ayu_record_edit(const mtproto::ApiMessage& previous,
                         const mtproto::ApiMessage& replacement,
                         std::size_t canonical_index);
    void ayu_after_send(const mtproto::ApiInputPeer& peer);
    // Puts this console's copies of deleted messages back into the open
    // chat, and counts each message's saved edits.
    void ayu_decorate_messages(const mtproto::ApiPeerRef& peer,
                               const std::vector<mtproto::ApiMessage>& loaded,
                               bool complete);
    bool persist_content_receipts();
    bool handle_outgoing_status_event(const mtproto::ConnectionEvent& event);
    PresenceTracker presence_;
    std::int64_t presence_account_ = 0;
    std::uint64_t presence_generation_ = ~std::uint64_t{0};
    void reconcile_presence_context();
    void refresh_presence(bool force = true);
    std::int64_t next_presence_refresh_us_ = 0;
    void reconcile_cloud_context();
    void pump_cloud_drafts();
    void dispatch_cloud_draft(const ui::UiAction& action);
    bool handle_cloud_draft_event(const mtproto::ConnectionEvent& event);
    void apply_cloud_draft(const mtproto::ApiUpdate& update);
    bool persist_cloud_drafts();
    std::int64_t cloud_account_ = 0;
    std::uint64_t cloud_generation_ = 0, cloud_live_serial_ = 0, cloud_fetch_serial_ = 0;
    std::int64_t cloud_request_ = 0;
    std::uint64_t cloud_due_us_ = 0;
    bool cloud_saving_ = false, cloud_storage_ok_ = true;
    std::size_t cloud_save_index_ = 0;
    CloudDraftValue cloud_submitted_;
    std::uint64_t cloud_save_revision_ = 0;
    SessionData session_;
    // Kept only while re-pairing a rejected session. Cancelling returns to
    // its cached read-only data; a successful login for another account
    // drops that old account's in-memory content before rendering anything.
    SessionData auth_previous_session_;
    RuntimeCheckpoint runtime_checkpoint_, media_runtime_checkpoint_;
    mtproto::SessionState runtime_state_;
    platform::NetworkRuntime network_;
    std::unique_ptr<mtproto::Connection> connection_;
    SessionData media_session_;
    mtproto::SessionState media_runtime_state_;
    std::unique_ptr<mtproto::Connection> media_connection_;
    std::vector<mtproto::ApiContact> contacts_;
    std::vector<mtproto::ApiInputPeer> recent_dialog_peers_;
    std::vector<mtproto::ApiInputPeer> archived_dialog_peers_;
    std::vector<mtproto::ApiInputPeer> recent_pinned_peers_;
    std::vector<mtproto::ApiInputPeer> archived_pinned_peers_;
    std::vector<std::int64_t> recent_dialog_user_ids_;
    std::vector<std::int64_t> top_peer_user_ids_;
    // Canonical storage: index 0 is Saved Messages, direct contacts start at
    // 1. Each history is kept in ascending message-id order.
    std::vector<std::vector<mtproto::ApiMessage>> histories_;
    std::vector<bool> history_loaded_;
    // True once Telegram returned nothing older than the first cached
    // message, so the UI can say "beginning of the conversation" instead of
    // requesting the same empty page again.
    std::vector<bool> history_complete_;
    // Per canonical conversation: unread counter from Telegram plus local
    // increments, and the newest known message when the history itself has
    // not been loaded (from messages.getDialogs or a live update).
    std::vector<int> unread_counts_;
    std::vector<mtproto::ApiMessage> dialog_previews_;
    // Read state has two inbox watermarks so a locally viewed conversation
    // survives a crash without pretending Telegram already acknowledged it.
    // Outbox is the other participant's receipt for our outgoing messages.
    std::vector<std::int32_t> read_inbox_max_ids_;
    std::vector<std::int32_t> server_read_inbox_max_ids_;
    std::vector<std::int32_t> read_outbox_max_ids_;
    std::vector<std::int64_t> read_report_due_us_;
    // A filtered contact view keeps UI indexes from ever becoming storage
    // indexes. Values are canonical indexes into histories_.
    std::vector<std::size_t> visible_history_indices_;
    std::vector<mtproto::ApiInputPeer> contact_search_peers_;
    std::vector<mtproto::ApiMessage> pending_history_;
    HistoryChanges history_live_changes_;
    std::vector<cache::ForumTopicsCache> forum_topics_;
    std::vector<cache::ForumTopicHistoryCache> forum_topic_histories_;
    std::vector<mtproto::ApiMessage> pending_topic_history_;
    HistoryChanges topic_history_live_changes_;
    mtproto::ApiInputPeer history_view_peer_;
    std::int32_t history_view_topic_id_ = 0;
    std::int32_t history_view_anchor_id_ = 0;
    bool history_replace_window_ = false;
    bool topic_history_replace_window_ = false;
    std::vector<mtproto::ApiMedia> recent_stickers_;
    std::int64_t recent_stickers_hash_ = 0;
    std::vector<mtproto::ApiMedia> faved_stickers_;
    std::int64_t faved_stickers_hash_ = 0;
    std::vector<mtproto::ApiStickerSet> installed_sticker_packs_;
    std::int64_t installed_sticker_packs_hash_ = 0;
    std::vector<mtproto::ApiStickerSet> installed_custom_emoji_packs_;
    std::int64_t installed_custom_emoji_packs_hash_ = 0;
    mtproto::ApiStickerSet opened_sticker_pack_;
    std::vector<mtproto::ApiMedia> opened_sticker_pack_stickers_;
    bool opened_sticker_pack_custom_emoji_ = false;
    // Opening another pack while getStickerSet is in flight is normal UI
    // navigation. Keep the newest target instead of dropping that action.
    mtproto::ApiStickerSet queued_sticker_pack_;
    bool queued_sticker_pack_custom_emoji_ = false;
    // A small non-persistent document cache for custom emoji in the open
    // conversation. Full account-wide custom-emoji catalogues would be both
    // wasteful and contrary to Telegram's explicit-id API.
    std::vector<mtproto::ApiMedia> custom_emoji_documents_;
    std::vector<std::int64_t> custom_emoji_unavailable_ids_;
    // A document can resolve successfully while its optional preview route
    // is absent/CDN-only. Do not retry that thumbnail every frame.
    std::vector<std::int64_t> custom_emoji_thumbnail_unavailable_ids_;
    // Full TGS is a separate route from Telegram's optional thumbnail. Keep
    // its transient failures separate so a missing WebP preview cannot disable
    // a valid animation (or vice versa) for the rest of this process.
    std::vector<std::int64_t> custom_emoji_animation_unavailable_ids_;
    std::vector<std::int64_t> pending_custom_emoji_ids_;
    PendingSend pending_send_;
    bool pending_send_commit_pending_ = false;
    std::int64_t pending_send_commit_retry_us_ = 0;
    std::vector<PendingSend> queued_sends_;
    PendingConfirmedEdit pending_confirmed_edit_;
    PendingConfirmedDelete pending_confirmed_delete_;
    PendingConfirmedReaction pending_confirmed_reaction_;
    bool outbox_recovery_required_ = false;
    std::unique_ptr<upload::StagingJob> attachment_preparation_;
    std::int64_t preparing_random_id_ = 0;
    int preparation_reported_percent_ = -1;
    std::unique_ptr<upload::ChecksumJob> attachment_verification_;
    std::int64_t verifying_random_id_ = 0;
    int verification_reported_percent_ = -1;
    std::int64_t contacts_request_id_ = 0;
    std::int64_t contact_search_request_id_ = 0;
    std::int64_t contact_search_due_us_ = 0;
    std::string contact_search_pending_query_;
    std::string contact_search_in_flight_query_;
    std::int64_t dialogs_request_id_ = 0;
    std::int64_t dialog_pin_request_id_ = 0;
    PendingDialogPin pending_dialog_pin_;
    std::int64_t top_peers_request_id_ = 0;
    std::int64_t recent_stickers_request_id_ = 0;
    std::int64_t faved_stickers_request_id_ = 0;
    std::int64_t sticker_packs_request_id_ = 0;
    std::int64_t custom_emoji_packs_request_id_ = 0;
    std::int64_t sticker_pack_request_id_ = 0;
    std::int64_t sticker_favorite_request_id_ = 0;
    std::int64_t custom_emoji_request_id_ = 0;
    std::int64_t history_request_id_ = 0;
    std::int64_t forum_topics_request_id_ = 0;
    std::int64_t topic_history_request_id_ = 0;
    std::int64_t send_request_id_ = 0;
    std::int64_t upload_request_id_ = 0;
    std::int64_t edit_request_id_ = 0;
    std::int64_t delete_request_id_ = 0;
    std::int64_t reaction_request_id_ = 0;
    std::int64_t read_request_id_ = 0;
    mtproto::ApiInputPeer active_read_peer_;
    std::int32_t active_read_max_id_ = 0;
    std::int32_t active_read_topic_id_ = 0;
    std::uint8_t read_retry_attempt_ = 0;
    std::int64_t updates_request_id_ = 0;
    std::int64_t channel_updates_request_id_ = 0;
    std::int64_t media_request_id_ = 0;
    std::int64_t media_config_request_id_ = 0;
    std::int64_t media_export_request_id_ = 0;
    std::int64_t media_import_request_id_ = 0;
    std::int64_t auth_request_id_ = 0;
    std::int64_t logout_request_id_ = 0;
    std::string account_name_;
    std::string account_phone_;
    std::string last_sync_;
    std::int32_t history_retention_days_ = 0;
    bool privacy_purge_active_ = false;
    bool privacy_cache_retry_ = false;
    bool privacy_scan_all_media_ = false;
    std::int64_t next_privacy_check_us_ = 0;
    std::vector<std::string> privacy_media_cleanup_paths_;
    // Tombstones plus bounded cached-file timers (id/date/period/kind/MIME).
    // Message bodies, names, references and thumbnails never live here.
    std::vector<mtproto::ApiMessage> privacy_expired_messages_;
    std::string auth_phone_;
    std::string auth_phone_code_hash_;
    mtproto::AuthPassword auth_password_;
    std::vector<mtproto::AuthDcOption> auth_dc_options_;
    std::vector<mtproto::AuthDcOption> media_dc_options_;
    std::vector<std::uint8_t> auth_qr_import_token_;
    // A failed SRP check invalidates the parameter set on some Telegram DCs.
    // Keep the next password form visibly tied to that retry instead of
    // making the user look at an apparently fresh, unexplained blank form.
    bool auth_password_retry_notice_ = false;
    bool auth_mode_ = false;
    // The sign-in started from a QR code (it may since have moved on to the
    // two-step password); a lost connection must never fall back to the
    // phone form in that case.
    bool auth_flow_qr_ = false;
    enum class AuthResume { None, Qr, KeepPassword, ReloadPassword, KeepCode };
    AuthResume auth_resume_action_ = AuthResume::None;
    int auth_resume_attempts_ = 0;
    std::int64_t auth_qr_auto_refresh_us_ = 0;
    std::int64_t auth_resume_due_us_ = 0;
    std::int64_t auth_request_sent_us_ = 0;
    bool auth_from_revoked_ = false;
    bool auth_phone_submit_pending_ = false;
    std::int64_t auth_wait_until_us_ = 0;
    std::int64_t next_reconnect_us_ = 0;
    std::int64_t next_dialog_sync_us_ = 0;
    std::int64_t next_update_sync_us_ = 0;
    std::int64_t next_channel_update_sync_us_ = 0;
    std::uint8_t reconnect_attempt_ = 0;
    std::uint8_t dialog_sync_retry_attempt_ = 0;
    std::uint8_t update_sync_retry_attempt_ = 0;
    std::uint8_t channel_update_sync_retry_attempt_ = 0;
    std::mutex auth_key_mutex_;
    std::thread auth_key_thread_;
    AuthKeyTask auth_key_task_;
    std::shared_ptr<std::atomic<bool>> auth_key_cancel_;
    std::mutex media_key_mutex_;
    std::thread media_key_thread_;
    AuthKeyTask media_key_task_;
    std::shared_ptr<std::atomic<bool>> media_key_cancel_;
    mtproto::ApiInputPeer loading_peer_;
    mtproto::ApiInputPeer active_forum_peer_;
    mtproto::ApiInputPeer forum_topics_loading_peer_;
    mtproto::ApiInputPeer topic_history_loading_peer_;
    std::int32_t active_topic_id_ = 0;
    std::int32_t topic_history_loading_id_ = 0;
    std::int32_t forum_topics_offset_date_ = 0;
    std::int32_t forum_topics_offset_id_ = 0;
    std::int32_t forum_topics_offset_topic_ = 0;
    std::size_t forum_topics_confirmed_ = 0;
    std::int32_t topic_history_offset_id_ = 0;
    std::int32_t topic_history_anchor_id_ = 0;
    // Pages descend strictly below history_offset_id_. history_anchor_id_ is the
    // id the current window restarts from when the parser has to fall back
    // to one record per request: 0 for a fresh window, or the oldest cached
    // message when extending the conversation backwards.
    std::int32_t history_offset_id_ = 0;
    std::int32_t history_anchor_id_ = 0;
    std::int32_t dialogs_offset_date_ = 0;
    std::int32_t dialogs_offset_id_ = 0;
    mtproto::ApiInputPeer dialogs_offset_peer_;
    std::size_t dialogs_server_items_seen_ = 0;
    std::size_t dialogs_confirmed_peers_ = 0;
    std::int32_t archive_offset_date_ = 0;
    std::int32_t archive_offset_id_ = 0;
    mtproto::ApiInputPeer archive_offset_peer_;
    std::size_t archive_server_items_seen_ = 0;
    std::size_t archive_confirmed_peers_ = 0;
    // New messages may reorder chats while a dialogs page is in flight. Keep
    // those promotions separate so a causally older RPC result cannot push a
    // freshly active conversation back into the cached tail.
    std::vector<mtproto::ApiInputPeer> dialogs_live_promotions_;
    // Pin updates received after getDialogs was sent must win over that
    // causally older page, including a full authoritative order update.
    std::vector<DialogLivePinUpdate> dialogs_live_pin_updates_;
    // A dialog response sent before a delete update may still carry the
    // deleted message as its preview. Retain short-lived tombstones only for
    // the lifetime of that request so the older response cannot resurrect it.
    std::vector<DialogLiveDeletion> dialogs_live_deletions_;
    // Content-read and pin updates can race the same response. Their flags
    // are replayed onto a preview that did not exist when the push arrived.
    std::vector<DialogLiveMessageFlags> dialogs_live_message_flags_;
    // Range tombstones beat dialog/history RPCs that were sent before Telegram
    // hid the old part of a channel history.
    std::vector<ChannelAvailableRange> channel_available_ranges_;
    // A folder move that races getDialogs must beat the older page just like
    // a message deletion. Only folder zero is rendered in the current inbox.
    std::vector<mtproto::ApiPeerRef> dialogs_live_hidden_peers_;
    std::int64_t flood_wait_until_us_ = 0;
    std::size_t unavailable_contacts_ = 0;
    PendingMedia pending_media_;
    MediaTransportPhase media_transport_phase_ = MediaTransportPhase::Idle;
    std::int32_t media_target_dc_id_ = 0;
    std::string media_transfer_address_;
    std::uint16_t media_transfer_port_ = 0;
    mtproto::AuthExportedAuthorization media_exported_authorization_;
    std::vector<std::uint8_t> media_request_body_;
    bool media_api_initialized_ = false;
    bool media_reauth_attempted_ = false;
    bool media_migrate_attempted_ = false;
    RequestedMedia requested_media_;
    std::vector<MediaFailure> media_failures_;
    bool history_prepend_ = false;
    bool topic_history_prepend_ = false;
    bool topic_history_requires_single_record_ = false;
    bool forum_topics_loading_ = false;
    bool forum_topics_loading_more_ = false;
    bool topic_history_loading_ = false;
    bool history_refresh_wanted_ = false;
    // An update arrived that could not be applied precisely (unknown type,
    // unknown peer, or updatesTooLong). The next idle pump reloads instead
    // of guessing, rate-limited so a burst cannot trigger FLOOD_WAIT.
    bool refresh_after_updates_ = false;
    // An unknown peer/channel requires getDialogs even while another chat is
    // open. Refreshing only that open history cannot establish the missing
    // peer metadata or a trustworthy channel baseline.
    bool force_dialog_refresh_after_updates_ = false;
    bool refresh_open_history_after_dialogs_ = false;
    // A difference containing an unknown local target or unsupported payload
    // may only advance after a successful dialog reconciliation. These flags
    // are deliberately ephemeral: after a crash the old durable cursor replays
    // the difference and performs the reconciliation again.
    bool difference_waiting_for_dialogs_ = false;
    bool difference_dialogs_reconciled_ = false;
    // Channel differences need the same crash-safe barrier as the account
    // cursor. A positive id means that channel's old durable pts must remain
    // in place until getDialogs has been saved and the difference replayed.
    std::int64_t channel_difference_waiting_for_dialogs_ = 0;
    std::int64_t channel_difference_dialogs_reconciled_ = 0;
    std::int64_t last_update_refresh_us_ = 0;
    mtproto::UpdateState update_state_;
    std::vector<mtproto::ChannelUpdateState> channel_update_states_;
    std::vector<std::int64_t> pending_channel_update_sync_;
    std::int64_t active_channel_update_sync_id_ = 0;
    UpdateSyncPhase update_sync_phase_ = UpdateSyncPhase::Idle;
    bool has_update_state_ = false;
    bool update_sync_again_ = false;
    bool history_requires_single_record_ = false;
    bool api_initialized_ = false;
    bool contacts_loading_ = false;
    bool dialogs_loading_ = false;
    bool dialogs_loading_more_ = false;
    // The shared request slot may read Inbox (0) or Archive (1), while each
    // surface retains independent order/cursor state between navigations.
    std::int32_t dialogs_loading_folder_id_ = 0;
    bool dialogs_reconciliation_request_ = false;
    bool dialogs_more_available_ = false;
    bool archive_more_available_ = false;
    bool archive_refresh_wanted_ = false;
    bool top_peers_loading_ = false;
    bool recent_stickers_loading_ = false;
    bool faved_stickers_loading_ = false;
    bool sticker_packs_loading_ = false;
    bool custom_emoji_packs_loading_ = false;
    bool opened_sticker_pack_loading_ = false;
    bool custom_emoji_loading_ = false;
    std::uint64_t custom_emoji_revision_ = 0;
    bool history_loading_ = false;
    // The address book was read at least once this connection; manual
    // refreshes then only re-read dialogs and the frequent-contact ranking.
    bool contacts_synced_ = false;
    std::uint8_t clock_skew_recovery_attempts_ = 0;
    std::uint64_t connection_generation_ = 0;
    bool exit_requested_ = false;
};

}  // namespace tg3ds::app
