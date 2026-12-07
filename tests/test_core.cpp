#include "format_editor_cases.hpp"
#include "tg3ds/ui/emoji_categories.hpp"
#include <set>
#include <map>
#include "rich_formatting_cases.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <type_traits>
#include <vector>

#include <zlib.h>

#include "tg3ds/mtproto/abridged.hpp"
#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/auth.hpp"
#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/mtproto/envelope.hpp"
#include "tg3ds/mtproto/message_container.hpp"
#include "tg3ds/mtproto/session_state.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"
#include "tg3ds/app/cache.hpp"
#include "tg3ds/app/controller.hpp"
#include "tg3ds/app/outbox.hpp"
#include "tg3ds/app/upload.hpp"
#include "tg3ds/app/voice_note.hpp"
#include "tg3ds/model.hpp"
#include "tg3ds/session.hpp"
#include "tg3ds/ui/draft_editor.hpp"
#include "tg3ds/ui/draft_store.hpp"
#include "tg3ds/ui/animated_sticker.hpp"
#include "tg3ds/ui/emoji_pack.hpp"
#include "tg3ds/ui/emoji_support.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/ui/message_links.hpp"
#include "tg3ds/ui/preferences.hpp"
#include "tg3ds/ui/stereo.hpp"
#include "tg3ds/client_credentials.hpp"
#include "tg3ds/ui/qr_code.hpp"
#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include "tg3ds/ui/twemoji_catalog.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/ui/visual_fixture.hpp"

namespace tg3ds::app {

struct AppControllerTestAccess {
    static void remove_cache_files(const std::string& cache_path) {
        for (const std::string& suffix :
             {std::string{}, std::string{".tmp"}, std::string{".bak"},
              std::string{".bak.tmp"}, std::string{".recover.tmp"},
              std::string{".replace-old"},
              std::string{".bak.replace-old"}}) {
            (void)std::remove((cache_path + suffix).c_str());
        }
    }

    static void seed_history_transaction(AppController& controller,
                                         std::int64_t request_id,
                                         std::int64_t timestamp) {
        controller.session_.user_id = 1;
        mtproto::ApiMessage cached;
        cached.id = 7;
        cached.peer = {mtproto::ApiPeerType::User, 1};
        cached.timestamp = timestamp;
        cached.text = "cached before clear";
        controller.histories_.assign(1, {cached});
        controller.history_loaded_.assign(1, true);
        controller.history_complete_.assign(1, false);
        controller.unread_counts_.assign(1, 0);
        controller.dialog_previews_.assign(1, cached);
        controller.read_inbox_max_ids_.assign(1, 0);
        controller.server_read_inbox_max_ids_.assign(1, 0);
        controller.read_outbox_max_ids_.assign(1, 0);
        controller.read_report_due_us_.assign(1, 0);
        controller.history_request_id_ = request_id;
        controller.history_loading_ = true;
        controller.loading_peer_.kind = mtproto::ApiPeerKind::Self;
        controller.history_offset_id_ = 7;
        controller.history_anchor_id_ = 7;
        controller.history_prepend_ = true;
        controller.history_requires_single_record_ = true;
        controller.history_refresh_wanted_ = true;
        controller.pending_history_.push_back(cached);
    }

    static void assert_history_transaction_invalidated(
        const AppController& controller) {
        assert(controller.history_request_id_ == 0);
        assert(!controller.history_loading_);
        assert(controller.pending_history_.empty());
        assert(controller.loading_peer_.kind == mtproto::ApiPeerKind::Self);
        assert(controller.loading_peer_.user_id == 0);
        assert(controller.history_offset_id_ == 0);
        assert(controller.history_anchor_id_ == 0);
        assert(!controller.history_prepend_);
        assert(!controller.history_requires_single_record_);
        assert(!controller.history_refresh_wanted_);
    }

    static mtproto::ConnectionEvent late_history_event(
        std::int64_t request_id) {
        mtproto::TlWriter late_history;
        late_history.put_u32(0x1d73e7eaU);  // messages.messages
        late_history.put_u32(0x1cb5c415U);  // vector
        late_history.put_i32(10);
        for (std::int32_t id = 110; id > 100; --id) {
            late_history.put_u32(0x7600b9d3U);  // message
            late_history.put_u32(2U);           // outgoing
            late_history.put_u32(0);            // flags2
            late_history.put_i32(id);
            late_history.put_u32(0x59511722U);  // peerUser
            late_history.put_i64(1);
            late_history.put_i32(1700000000 + id);
            late_history.put_string("late history");
        }
        late_history.put_u32(0x1cb5c415U);  // chats vector
        late_history.put_i32(0);
        late_history.put_u32(0x1cb5c415U);  // users vector
        late_history.put_i32(0);

        mtproto::ConnectionEvent event;
        event.type = mtproto::ConnectionEventType::RpcResult;
        event.value = request_id;
        event.body = late_history.take();
        return event;
    }

    static void assert_saved_history_empty(const AppController& controller,
                                           const std::string& cache_path) {
        assert(controller.histories_.size() == 1);
        assert(controller.histories_[0].empty());
        cache::DialogCacheSnapshot saved;
        std::string error;
        assert(cache::load_dialog_cache(cache_path, 1, saved, error));
        assert(saved.histories.size() == 1);
        assert(saved.histories[0].empty());
    }

    static void clear_cache_rejects_late_history() {
        const std::string session_path =
            "/tmp/telegram-3ds-clear-race-session.tgs";
        const std::string state_path =
            "/tmp/telegram-3ds-clear-race-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);

        AppController controller(session_path, state_path);
        seed_history_transaction(controller, 777, 1700000000);
        assert(controller.clear_cached_history());
        assert_history_transaction_invalidated(controller);

        // The old implementation accepted this valid response, rebuilt
        // history, and persisted the supposedly deleted records.
        controller.handle_connection_event(late_history_event(777));
        assert_saved_history_empty(controller, cache_path);
        remove_cache_files(cache_path);
    }

    static void retention_rejects_late_history() {
        const std::string session_path =
            "/tmp/telegram-3ds-retention-race-session.tgs";
        const std::string state_path =
            "/tmp/telegram-3ds-retention-race-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);

        AppController controller(session_path, state_path);
        seed_history_transaction(controller, 888, 1);
        controller.apply_history_retention(7);
        assert_history_transaction_invalidated(controller);

        // A response started under the previous policy cannot reintroduce
        // messages older than the newly committed cutoff.
        controller.handle_connection_event(late_history_event(888));
        assert_saved_history_empty(controller, cache_path);
        remove_cache_files(cache_path);
    }

    static void hidden_channel_range_filters_late_history() {
        const std::string session_path =
            "/tmp/telegram-3ds-channel-range-session.tgs";
        const std::string state_path =
            "/tmp/telegram-3ds-channel-range-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);

        AppController controller(session_path, state_path);
        controller.session_.user_id = 1;
        mtproto::ApiContact channel;
        channel.peer.kind = mtproto::ApiPeerKind::Channel;
        channel.peer.user_id = 7001;
        channel.peer.access_hash = 77;
        channel.title = "Channel";
        channel.from_dialogs = true;
        controller.contacts_.push_back(channel);
        controller.histories_.assign(2, {});
        for (const std::int32_t id : {5, 15}) {
            mtproto::ApiMessage message;
            message.id = id;
            message.peer = {mtproto::ApiPeerType::Channel, 7001};
            message.timestamp = 1700000000 + id;
            message.text = "cached channel message";
            controller.histories_[1].push_back(message);
        }
        controller.history_loaded_.assign(2, true);
        controller.history_complete_.assign(2, false);
        controller.unread_counts_.assign(2, 0);
        controller.dialog_previews_.assign(2, {});
        controller.dialog_previews_[1] = controller.histories_[1].front();
        controller.read_inbox_max_ids_.assign(2, 0);
        controller.server_read_inbox_max_ids_.assign(2, 0);
        controller.read_outbox_max_ids_.assign(2, 0);
        controller.read_report_due_us_.assign(2, 0);
        controller.history_request_id_ = 999;
        controller.history_loading_ = true;
        controller.loading_peer_ = channel.peer;
        mtproto::ApiMessage pending = controller.histories_[1].front();
        pending.id = 8;
        controller.pending_history_.push_back(pending);

        assert(controller.apply_channel_available_messages(7001, 10));
        assert(controller.histories_[1].size() == 1);
        assert(controller.histories_[1][0].id == 15);
        assert(controller.dialog_previews_[1].id == 0);
        assert(controller.pending_history_.empty());
        assert(controller.history_request_id_ == 999);

        // This page was requested before the hidden-range update. IDs 10 and
        // below must be filtered even though the response arrives afterwards.
        mtproto::TlWriter late_history;
        late_history.put_u32(0x1d73e7eaU);  // messages.messages
        late_history.put_u32(0x1cb5c415U);  // vector
        late_history.put_i32(12);
        for (std::int32_t id = 21; id >= 10; --id) {
            late_history.put_u32(0x7600b9d3U);  // message
            late_history.put_u32(2U);           // outgoing
            late_history.put_u32(0);            // flags2
            late_history.put_i32(id);
            late_history.put_u32(0xa2a5371eU);  // peerChannel
            late_history.put_i64(7001);
            late_history.put_i32(1700000000 + id);
            late_history.put_string("late channel history");
        }
        late_history.put_u32(0x1cb5c415U);  // chats vector
        late_history.put_i32(0);
        late_history.put_u32(0x1cb5c415U);  // users vector
        late_history.put_i32(0);
        mtproto::ConnectionEvent event;
        event.type = mtproto::ConnectionEventType::RpcResult;
        event.value = 999;
        event.body = late_history.take();
        controller.handle_connection_event(event);

        assert(controller.history_request_id_ == 0);
        assert(controller.histories_[1].size() == 11);
        assert(std::all_of(
            controller.histories_[1].begin(),
            controller.histories_[1].end(),
            [](const mtproto::ApiMessage& message) {
                return message.id > 10;
            }));
        cache::DialogCacheSnapshot saved;
        std::string error;
        assert(cache::load_dialog_cache(cache_path, 1, saved, error));
        assert(saved.histories.size() == 2);
        assert(std::all_of(
            saved.histories[1].begin(), saved.histories[1].end(),
            [](const mtproto::ApiMessage& message) {
                return message.id > 10;
            }));
        remove_cache_files(cache_path);
    }

    static void custom_emoji_thumbnail_is_silent() {
        AppController controller("/tmp/telegram-3ds-custom-emoji-session.tgs",
                                 "/tmp/telegram-3ds-custom-emoji-state.tgs");
        mtproto::ApiMedia document;
        document.kind = mtproto::ApiMediaKind::Sticker;
        document.id = -77001;
        document.access_hash = 42;
        document.dc_id = 2;
        document.mime_type = "image/webp";
        document.sticker_alt = "*";
        document.thumbnail_type = "m";
        document.file_reference = {1, 2, 3};
        controller.custom_emoji_documents_ = {document};
        controller.custom_emoji_revision_ = 5;
        controller.model_.status = "Chats ready";
        controller.model_.detail = "Current conversation";

        // Reuse the actual embedded WebP fixture: this exercises the same
        // decoder that will accept an upload.getFile thumbnail on ARM.
        const tg3ds::ui::VisualFixture fixture =
            tg3ds::ui::make_visual_fixture(16);
        const std::vector<std::uint8_t>& webp =
            fixture.model.recent_stickers.front().thumbnail;
        assert(!webp.empty());

        AppController::PendingMedia pending;
        pending.active = true;
        pending.media = document;
        pending.kind = AppController::MediaRequestKind::Thumbnail;
        pending.custom_emoji_document_id = document.id;
        pending.silent = true;
        controller.pending_media_ = pending;

        mtproto::TlWriter file;
        file.put_u32(0x096a18d5U);  // upload.file
        file.put_u32(0x1081464cU);  // storage.fileWebp
        file.put_i32(0);
        file.put_bytes(webp);
        mtproto::ConnectionEvent event;
        event.type = mtproto::ConnectionEventType::RpcResult;
        event.body = file.take();
        controller.finish_media_result(event);

        assert(controller.custom_emoji_documents_.front().thumbnail == webp);
        assert(controller.custom_emoji_revision_ == 6);
        assert(controller.model_.custom_emoji_documents.size() == 1);
        assert(controller.model_.custom_emoji_documents.front()
                   .media.thumbnail == webp);
        // Resolving an inline asset must not look like an attachment transfer
        // or overwrite the user-facing chat state.
        assert(controller.model_.status == "Chats ready");
        assert(controller.model_.detail == "Current conversation");

        controller.pending_media_ = pending;
        controller.fail_media_request("route unavailable");
        assert(std::find(
                   controller.custom_emoji_thumbnail_unavailable_ids_.begin(),
                   controller.custom_emoji_thumbnail_unavailable_ids_.end(),
                   document.id) !=
               controller.custom_emoji_thumbnail_unavailable_ids_.end());
        assert(controller.model_.status == "Chats ready");
        assert(controller.model_.detail == "Current conversation");
    }

    static void animated_custom_emoji_is_silent_and_cached(
        const std::vector<std::uint8_t>& tgs) {
        const std::string state_path =
            "/tmp/telegram-3ds-custom-emoji-animation-state.tgs";
        const std::string final_path =
            state_path + ".media-sticker--78001.bin";
        const std::string partial_path = final_path + ".part";
        (void)std::remove(final_path.c_str());
        (void)std::remove(partial_path.c_str());

        AppController controller(
            "/tmp/telegram-3ds-custom-emoji-animation-session.tgs",
            state_path);
        mtproto::ApiMedia document;
        document.kind = mtproto::ApiMediaKind::Sticker;
        document.id = -78001;
        document.access_hash = 84;
        document.dc_id = 2;
        document.size = static_cast<std::int64_t>(tgs.size());
        document.mime_type = "application/x-tgsticker";
        document.sticker_alt = "+";
        document.file_reference = {8, 4, 2};
        controller.custom_emoji_documents_ = {document};
        controller.recent_stickers_={document};controller.faved_stickers_={document};
        controller.opened_sticker_pack_stickers_={document};
        controller.custom_emoji_revision_ = 5;
        controller.model_.status = "Chats ready";
        controller.model_.detail = "Current conversation";

        AppController::PendingMedia pending;
        pending.active = true;
        pending.media = document;
        pending.kind = AppController::MediaRequestKind::Sticker;
        pending.custom_emoji_document_id = document.id;
        pending.silent = true;
        pending.path = final_path;
        controller.pending_media_ = pending;

        mtproto::TlWriter file;
        file.put_u32(0x096a18d5U);  // upload.file
        file.put_u32(0xaa963b05U);  // storage.fileUnknown
        file.put_i32(0);
        file.put_bytes(tgs);
        mtproto::ConnectionEvent event;
        event.type = mtproto::ConnectionEventType::RpcResult;
        event.body = file.take();
        controller.finish_media_result(event);

        struct stat status {};
        assert(stat(final_path.c_str(), &status) == 0);
        assert(status.st_size == static_cast<off_t>(tgs.size()));
        assert(stat(partial_path.c_str(), &status) != 0);
        assert(controller.custom_emoji_revision_ == 6);
        assert(controller.model_.custom_emoji_documents.size() == 1);
        const MessageMedia& cached =
            controller.model_.custom_emoji_documents.front().media;
        assert(cached.local_path == final_path);
        assert(cached.transfer_state == MediaTransferState::Ready);
        for(const auto* list:{&controller.model_.recent_stickers,&controller.model_.favorite_stickers,&controller.model_.opened_sticker_pack}) {
            assert(list->size()==1&&list->front().local_path==final_path&&list->front().transfer_state==MediaTransferState::Ready);
        }
        assert(controller.model_.status == "Chats ready");
        assert(controller.model_.detail == "Current conversation");
        assert(controller.custom_emoji_animation_unavailable_ids_.empty());

        pending.media.id = -78002;
        pending.custom_emoji_document_id = pending.media.id;
        pending.path = final_path + "-failed";
        controller.pending_media_ = pending;
        controller.fail_media_request("route unavailable");
        assert(std::find(
                   controller.custom_emoji_animation_unavailable_ids_.begin(),
                   controller.custom_emoji_animation_unavailable_ids_.end(),
                   pending.media.id) !=
               controller.custom_emoji_animation_unavailable_ids_.end());
        assert(controller.model_.status == "Chats ready");
        assert(controller.model_.detail == "Current conversation");
        assert(std::remove(final_path.c_str()) == 0);
    }

    static void tgs_download_is_validated_and_cached(
        const std::vector<std::uint8_t>& tgs) {
        const std::string final_path =
            "/tmp/telegram-3ds-tgs-download.bin";
        const std::string partial_path = final_path + ".part";
        (void)std::remove(final_path.c_str());
        (void)std::remove(partial_path.c_str());

        AppController controller("/tmp/telegram-3ds-tgs-session.tgs",
                                 "/tmp/telegram-3ds-tgs-state.tgs");
        mtproto::ApiMedia media;
        media.kind = mtproto::ApiMediaKind::Sticker;
        media.id = 73001;
        media.access_hash = 73002;
        media.dc_id = 2;
        media.size = static_cast<std::int64_t>(tgs.size());
        media.mime_type = "application/x-tgsticker";
        media.file_reference = {7, 3, 0, 1};

        AppController::PendingMedia pending;
        pending.active = true;
        pending.message_id = 91;
        pending.peer.kind = mtproto::ApiPeerKind::Self;
        pending.media = media;
        pending.kind = AppController::MediaRequestKind::Sticker;
        pending.path = final_path;
        controller.pending_media_ = pending;
        controller.requested_media_.active = true;
        controller.requested_media_.message_id = pending.message_id;
        controller.requested_media_.peer = pending.peer;
        controller.requested_media_.kind = pending.kind;

        mtproto::TlWriter file;
        file.put_u32(0x096a18d5U);  // upload.file
        file.put_u32(0xaa963b05U);  // storage.fileUnknown
        file.put_i32(0);
        file.put_bytes(tgs);
        mtproto::ConnectionEvent event;
        event.type = mtproto::ConnectionEventType::RpcResult;
        event.body = file.take();
        controller.finish_media_result(event);

        assert(!controller.requested_media_.active);
        assert(controller.model_.status == "Sticker ready");
        assert(controller.model_.detail == "Sticker cached on the SD card");
        struct stat status {};
        assert(stat(final_path.c_str(), &status) == 0);
        assert(status.st_size == static_cast<off_t>(tgs.size()));
        assert(std::remove(final_path.c_str()) == 0);
        assert(stat(partial_path.c_str(), &status) != 0);
    }

    static void custom_emoji_reaction_ids_are_resolved() {
        AppController controller("/tmp/telegram-3ds-custom-emoji-session.tgs",
                                 "/tmp/telegram-3ds-custom-emoji-state.tgs");
        mtproto::ApiMedia known;
        known.kind = mtproto::ApiMediaKind::Sticker;
        known.id = 700;
        controller.custom_emoji_documents_ = {known};
        controller.custom_emoji_unavailable_ids_ = {701};

        mtproto::ApiMessage older;
        older.entities = {
            {mtproto::ApiTextEntityKind::CustomEmoji, 0, 1, {}, 702},
        };
        older.reactions = {
            {mtproto::ApiReactionKind::CustomEmoji, {}, 703, 1, false},
            {mtproto::ApiReactionKind::CustomEmoji, {}, 700, 1, false},
        };
        mtproto::ApiMessage newest;
        newest.entities = {
            {mtproto::ApiTextEntityKind::CustomEmoji, 0, 1, {}, 704},
            {mtproto::ApiTextEntityKind::CustomEmoji, 1, 1, {}, 701},
        };
        newest.reactions = {
            {mtproto::ApiReactionKind::CustomEmoji, {}, 705, 2, true},
            {mtproto::ApiReactionKind::CustomEmoji, {}, 704, 1, false},
            {mtproto::ApiReactionKind::CustomEmoji, {}, 0, 1, false},
        };
        const std::vector<std::int64_t> ids =
            controller.unresolved_visible_custom_emoji_ids({older, newest});
        assert((ids == std::vector<std::int64_t>{704, 705, 702, 703}));

        mtproto::ApiMessage crowded;
        for (std::int64_t id = 900; id < 936; ++id) {
            crowded.reactions.push_back(
                {mtproto::ApiReactionKind::CustomEmoji, {}, id, 1, false});
        }
        const std::vector<std::int64_t> bounded =
            controller.unresolved_visible_custom_emoji_ids({crowded});
        assert(bounded.size() == 32);
        assert(bounded.front() == 900);
        assert(bounded.back() == 931);
    }

    static void sticker_pack_navigation_keeps_latest_target() {
        AppController controller("/tmp/telegram-3ds-pack-queue-session.tgs",
                                 "/tmp/telegram-3ds-pack-queue-state.tgs");
        const mtproto::ApiStickerSet first{1, 101, 11, 2, "First", "first"};
        const mtproto::ApiStickerSet second{2, 102, 12, 2, "Second", "second"};
        const mtproto::ApiStickerSet third{3, 103, 13, 2, "Third", "third"};
        controller.installed_sticker_packs_ = {first, second, third};
        controller.opened_sticker_pack_ = first;
        controller.sticker_pack_request_id_ = 77;
        controller.opened_sticker_pack_loading_ = true;

        assert(controller.begin_sticker_pack_load(
            1, StickerPickerTab::Packs, false));
        assert(controller.queued_sticker_pack_.id == second.id);
        assert(!controller.queued_sticker_pack_custom_emoji_);

        // Several fast choices are navigation, not a reason to discard the
        // final tap while the first network response is still in flight.
        assert(controller.begin_sticker_pack_load(
            2, StickerPickerTab::Packs, false));
        assert(controller.queued_sticker_pack_.id == third.id);

        // Returning to the active request cancels the obsolete queued target.
        assert(controller.begin_sticker_pack_load(
            0, StickerPickerTab::Packs, false));
        assert(!controller.queued_sticker_pack_.usable());

        mtproto::ApiStickerSet custom{4, 104, 14, 2, "Custom", "custom"};
        custom.emojis = true;
        controller.installed_custom_emoji_packs_ = {custom};
        assert(controller.begin_sticker_pack_load(
            0, StickerPickerTab::CustomEmoji, false));
        assert(controller.queued_sticker_pack_.id == custom.id);
        assert(controller.queued_sticker_pack_custom_emoji_);

        controller.sticker_pack_request_id_ = 0;
        controller.opened_sticker_pack_loading_ = false;
        assert(controller.maybe_begin_queued_sticker_pack_load());
        assert(!controller.queued_sticker_pack_.usable());
    }

    static void server_contact_search_is_bounded_and_last_query_wins() {
        const std::string session_path =
            "/tmp/telegram-3ds-search-session.tgs";
        const std::string state_path =
            "/tmp/telegram-3ds-search-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);

        AppController controller(session_path, state_path);
        controller.session_.user_id = 1;
        controller.histories_.assign(1, {});
        controller.history_loaded_.assign(1, false);
        controller.history_complete_.assign(1, false);
        controller.unread_counts_.assign(1, 0);
        controller.dialog_previews_.assign(1, {});
        controller.read_inbox_max_ids_.assign(1, 0);
        controller.server_read_inbox_max_ids_.assign(1, 0);
        controller.read_outbox_max_ids_.assign(1, 0);
        controller.read_report_due_us_.assign(1, 0);

        // A one-character query remains local. Two Unicode scalars schedule
        // exactly one debounced server request without needing a live socket
        // in this deterministic state test.
        controller.schedule_contact_search("a");
        assert(controller.contact_search_pending_query_.empty());
        controller.schedule_contact_search("\xd0\xb0\xd0\xb1");
        assert(controller.contact_search_pending_query_ ==
               "\xd0\xb0\xd0\xb1");
        assert(controller.contact_search_due_us_ > 0);

        controller.model_.contact_filter = "adauser";
        controller.contact_search_pending_query_.clear();
        controller.contact_search_request_id_ = 77;
        controller.contact_search_in_flight_query_ = "adauser";
        mtproto::ApiUser user;
        user.id = 2;
        user.access_hash = -22;
        user.has_access_hash = true;
        user.first_name = "Alice";
        user.username = "adauser";
        mtproto::ContactSearchResult result;
        result.my_results.push_back({mtproto::ApiPeerType::User, 2});
        result.results.push_back({mtproto::ApiPeerType::User, 999});
        result.users.push_back(user);
        controller.finish_contact_search(result, "adauser");

        assert(controller.contact_search_request_id_ == 0);
        assert(controller.contact_search_in_flight_query_.empty());
        assert(controller.contacts_.size() == 1);
        assert(controller.contacts_[0].search_only);
        assert(!controller.contacts_[0].from_dialogs);
        assert(controller.contact_search_peers_.size() == 1);
        assert(controller.model_.dialogs.size() == 2);
        assert(controller.model_.dialogs[1].title == "Alice");
        assert(controller.model_.dialogs[1].server_search_match);
        assert(controller.model_.selected_dialog == 1);

        // Merely seeing a global result must not grow the durable dialog
        // cache. Opening it promotes the same canonical slot and makes later
        // history persistence legitimate.
        std::string error;
        assert(controller.save_dialog_cache(error));
        cache::DialogCacheSnapshot saved;
        assert(cache::load_dialog_cache(cache_path, 1, saved, error));
        assert(saved.contacts.empty());
        assert(saved.histories.size() == 1);
        controller.promote_search_result(1);
        assert(!controller.contacts_[0].search_only);
        assert(controller.contacts_[0].from_dialogs);
        assert(controller.save_dialog_cache(error));
        assert(cache::load_dialog_cache(cache_path, 1, saved, error));
        assert(saved.contacts.size() == 1);
        assert(saved.contacts[0].peer.user_id == 2);

        // An older reply cannot replace a newer query. Its request bookkeeping
        // is retired, while the latest pending query remains queued.
        controller.model_.contact_filter = "bob";
        controller.contact_search_request_id_ = 88;
        controller.contact_search_in_flight_query_ = "alice";
        controller.contact_search_pending_query_ = "bob";
        controller.contact_search_due_us_ = 1;
        controller.finish_contact_search(result, "alice");
        assert(controller.contact_search_request_id_ == 0);
        assert(controller.contact_search_in_flight_query_.empty());
        assert(controller.contact_search_pending_query_ == "bob");
        assert(controller.contacts_.size() == 1);

        controller.contact_search_request_id_ = 99;
        controller.contact_search_in_flight_query_ = "alice";
        controller.fail_contact_search("test rejection");
        assert(controller.contact_search_request_id_ == 0);
        assert(controller.contact_search_pending_query_ == "bob");

        remove_cache_files(cache_path);
    }

    static void archive_is_cache_first_paginated_and_race_safe() {
        const auto contact = [](std::int64_t id, const char* title) {
            mtproto::ApiContact value;
            value.peer = {mtproto::ApiPeerKind::User, id, -id * 10};
            value.title = title;
            value.from_dialogs = true;
            return value;
        };
        const auto seed_slots = [](AppController& controller) {
            const std::size_t count = controller.contacts_.size() + 1;
            controller.histories_.assign(count, {});
            controller.history_loaded_.assign(count, false);
            controller.history_complete_.assign(count, false);
            controller.unread_counts_.assign(count, 0);
            controller.dialog_previews_.assign(count, {});
            controller.read_inbox_max_ids_.assign(count, 0);
            controller.server_read_inbox_max_ids_.assign(count, 0);
            controller.read_outbox_max_ids_.assign(count, 0);
            controller.read_report_due_us_.assign(count, 0);
        };
        // Every page below is an **archive** response, and Telegram states the
        // folder on the dialog itself — `dialog.folder_id` is 1 for an
        // archived chat and absent, meaning 0, for an ordinary one. The
        // fixture predates the field and left it at 0, which described an
        // inbox dialog arriving in an archive reply: the very thing the
        // controller now refuses to file in the archive.
        const auto dialog_page = [](const mtproto::ApiInputPeer& peer,
                                    std::int32_t message_id,
                                    std::int32_t timestamp,
                                    bool slice) {
            mtproto::DialogsResult result;
            mtproto::ApiDialog dialog;
            dialog.peer = {mtproto::ApiPeerType::User, peer.user_id};
            dialog.folder_id = 1;
            dialog.top_message = message_id;
            dialog.unread_count = 1;
            result.dialogs.push_back(dialog);
            mtproto::ApiMessage message;
            message.id = message_id;
            message.peer = dialog.peer;
            message.timestamp = timestamp;
            message.text = "Archived message";
            result.messages.push_back(message);
            result.is_slice = slice;
            result.total_count = slice ? 3 : 1;
            return result;
        };

        const std::string state_path =
            "/tmp/telegram-3ds-archive-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);
        AppController controller(
            "/tmp/telegram-3ds-archive-session.tgs", state_path);
        controller.session_.user_id = 1;
        controller.contacts_ = {contact(10, "Inbox chat"),
                                contact(20, "Cached archive")};
        seed_slots(controller);
        controller.recent_dialog_peers_ = {controller.contacts_[0].peer};
        controller.archived_dialog_peers_ = {controller.contacts_[1].peer};
        controller.dialogs_confirmed_peers_ = 1;
        controller.archive_confirmed_peers_ = 1;
        controller.unread_counts_[2] = 3;
        controller.model_.phase = AppPhase::Ready;
        controller.rebuild_model();

        assert(controller.model_.dialogs.size() == 3);
        assert(controller.model_.dialogs[0].kind == DialogKind::Saved);
        assert(controller.model_.dialogs[1].kind == DialogKind::Folder);
        assert(controller.model_.dialogs[1].unread == 3);
        assert(controller.model_.dialogs[2].title == "Inbox chat");
        controller.model_.selected_dialog = 1;
        controller.dispatch({ui::UiActionType::OpenDialog, 0, {}});
        assert(controller.model_.archive_open);
        assert(controller.model_.dialogs.size() == 1);
        assert(controller.model_.dialogs[0].title == "Cached archive");
        assert(controller.peer_for_dialog(0).user_id == 20);
        controller.dispatch({ui::UiActionType::BackToInbox, 0, {}});
        assert(!controller.model_.archive_open);
        assert(controller.model_.dialogs[1].kind == DialogKind::Folder);

        std::string error;
        assert(controller.save_dialog_cache(error));
        cache::DialogCacheSnapshot cached;
        assert(cache::load_dialog_cache(cache_path, 1, cached, error));
        assert(cached.archived_dialog_peers.size() == 1);
        assert(cached.archived_dialog_peers[0].user_id == 20);

        // A move received after an Archive request was sent wins over that
        // request's stale response and keeps the peer in exactly one folder.
        controller.model_.archive_open = true;
        controller.dialogs_loading_ = true;
        controller.dialogs_loading_folder_id_ = 1;
        controller.dialogs_request_id_ = 77;
        assert(controller.apply_folder_peers(
            {{{mtproto::ApiPeerType::User, 20}, 0}}));
        controller.finish_dialogs_load(
            dialog_page(controller.contacts_[1].peer, 50, 1700000050,
                        false));
        assert(controller.archived_dialog_peers_.empty());
        assert(controller.recent_dialog_peers_.front().user_id == 20);

        remove_cache_files(cache_path);

        // Folder cursors are independent. A first slice keeps an old cached
        // tail visible; the terminal page replaces that unconfirmed tail.
        const std::string page_state =
            "/tmp/telegram-3ds-archive-pages-state.tgs";
        const std::string page_cache = page_state + ".dialogs";
        remove_cache_files(page_cache);
        AppController pages(
            "/tmp/telegram-3ds-archive-pages-session.tgs", page_state);
        pages.session_.user_id = 1;
        pages.contacts_ = {contact(20, "Cached tail"),
                           contact(30, "Archive page one"),
                           contact(40, "Archive page two")};
        seed_slots(pages);
        pages.archived_dialog_peers_ = {pages.contacts_[0].peer};
        pages.model_.archive_open = true;
        pages.dialogs_loading_ = true;
        pages.dialogs_loading_folder_id_ = 1;
        pages.dialogs_request_id_ = 81;
        pages.finish_dialogs_load(
            dialog_page(pages.contacts_[1].peer, 100, 1700000100, true));
        assert(pages.archived_dialog_peers_.size() == 2);
        assert(pages.archived_dialog_peers_[0].user_id == 30);
        assert(pages.archived_dialog_peers_[1].user_id == 20);
        assert(pages.archive_more_available_);
        assert(pages.archive_offset_id_ == 100);
        assert(pages.archive_offset_peer_.user_id == 30);

        pages.dialogs_loading_ = true;
        pages.dialogs_loading_more_ = true;
        pages.dialogs_loading_folder_id_ = 1;
        pages.dialogs_request_id_ = 82;
        pages.finish_dialogs_load(
            dialog_page(pages.contacts_[2].peer, 90, 1700000090, false));
        assert(!pages.archive_more_available_);
        assert(pages.archive_confirmed_peers_ == 2);
        assert(pages.archived_dialog_peers_.size() == 2);
        assert(pages.archived_dialog_peers_[0].user_id == 30);
        assert(pages.archived_dialog_peers_[1].user_id == 40);
        cache::DialogCacheSnapshot paged_cache;
        assert(cache::load_dialog_cache(page_cache, 1, paged_cache, error));
        assert(paged_cache.archived_dialog_peers.size() == 2);
        remove_cache_files(page_cache);
    }

    static void pinned_dialog_state_is_cache_first_and_race_safe() {
        const auto contact = [](std::int64_t id, const char* title) {
            mtproto::ApiContact value;
            value.peer = {mtproto::ApiPeerKind::User, id, -id * 10};
            value.title = title;
            value.from_dialogs = true;
            return value;
        };
        const auto seed_slots = [](AppController& controller) {
            const std::size_t count = controller.contacts_.size() + 1;
            controller.histories_.assign(count, {});
            controller.history_loaded_.assign(count, false);
            controller.history_complete_.assign(count, false);
            controller.unread_counts_.assign(count, 0);
            controller.dialog_previews_.assign(count, {});
            controller.read_inbox_max_ids_.assign(count, 0);
            controller.server_read_inbox_max_ids_.assign(count, 0);
            controller.read_outbox_max_ids_.assign(count, 0);
            controller.read_report_due_us_.assign(count, 0);
        };
        const auto page = [](std::initializer_list<std::pair<std::int64_t, bool>>
                                 peers) {
            mtproto::DialogsResult result;
            for (const auto& item : peers) {
                mtproto::ApiDialog dialog;
                dialog.peer = {mtproto::ApiPeerType::User, item.first};
                dialog.pinned = item.second;
                result.dialogs.push_back(dialog);
            }
            return result;
        };

        const std::string state_path =
            "/tmp/telegram-3ds-pinned-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);
        AppController controller(
            "/tmp/telegram-3ds-pinned-session.tgs", state_path);
        controller.session_.user_id = 1;
        controller.contacts_ = {contact(10, "Pinned one"),
                                contact(20, "Pinned two"),
                                contact(30, "Active chat")};
        seed_slots(controller);
        controller.recent_dialog_peers_ = {
            controller.contacts_[0].peer, controller.contacts_[1].peer,
            controller.contacts_[2].peer};
        controller.recent_pinned_peers_ = {controller.contacts_[0].peer};
        controller.dialogs_confirmed_peers_ = 3;
        controller.model_.phase = AppPhase::Ready;
        controller.rebuild_model();
        assert(controller.model_.dialogs.size() == 5);
        assert(controller.model_.dialogs[2].title == "Pinned one");
        assert(controller.model_.dialogs[2].pinned);

        std::string error;
        assert(controller.save_dialog_cache(error));
        cache::DialogCacheSnapshot cached;
        assert(cache::load_dialog_cache(cache_path, 1, cached, error));
        assert(cached.recent_pinned_peers.size() == 1);
        assert(cached.recent_pinned_peers[0].user_id == 10);

        // The first live page replaces cached pin metadata and keeps it as
        // the exact prefix of the ordinary dialog order.
        controller.dialogs_loading_ = true;
        controller.dialogs_loading_folder_id_ = 0;
        controller.dialogs_request_id_ = 71;
        controller.finish_dialogs_load(
            page({{20, true}, {10, false}, {30, false}}));
        assert(controller.recent_pinned_peers_.size() == 1);
        assert(controller.recent_pinned_peers_[0].user_id == 20);
        assert(controller.recent_dialog_peers_[0].user_id == 20);

        // Activity moves only the unpinned prefix head; Telegram pin order is
        // stable until an explicit pin update changes it.
        controller.touch_recent({mtproto::ApiPeerType::User, 30});
        assert(controller.recent_dialog_peers_[0].user_id == 20);
        assert(controller.recent_dialog_peers_[1].user_id == 30);

        // A pin update received after getDialogs was sent must beat that
        // causally older page when it eventually arrives.
        controller.dialogs_loading_ = true;
        controller.dialogs_loading_folder_id_ = 0;
        controller.dialogs_request_id_ = 72;
        assert(controller.apply_dialog_pin(
            {mtproto::ApiPeerType::User, 10}, 0, true));
        controller.finish_dialogs_load(
            page({{20, true}, {30, false}, {10, false}}));
        assert(controller.recent_pinned_peers_.size() == 2);
        assert(controller.recent_pinned_peers_[0].user_id == 10);
        assert(controller.recent_pinned_peers_[1].user_id == 20);
        assert(controller.recent_dialog_peers_[0].user_id == 10);
        assert(controller.recent_dialog_peers_[1].user_id == 20);

        // Folder membership wins over old per-folder pin metadata.
        assert(controller.apply_folder_peers(
            {{{mtproto::ApiPeerType::User, 10}, 1}}));
        assert(!controller.dialog_is_pinned(controller.contacts_[0].peer, 0));
        assert(!controller.dialog_is_pinned(controller.contacts_[0].peer, 1));
        assert(controller.archived_dialog_peers_.front().user_id == 10);
        remove_cache_files(cache_path);
    }

    static void pinned_dialog_action_waits_for_confirmation() {
        const std::string state_path =
            "/tmp/telegram-3ds-pinned-action-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);
        AppController controller(
            "/tmp/telegram-3ds-pinned-action-session.tgs", state_path);
        controller.session_.user_id = 1;
        mtproto::ApiContact contact;
        contact.peer = {mtproto::ApiPeerKind::User, 10, -100};
        contact.title = "Confirm pin";
        contact.from_dialogs = true;
        controller.contacts_ = {contact};
        controller.histories_.assign(2, {});
        controller.history_loaded_.assign(2, false);
        controller.history_complete_.assign(2, false);
        controller.unread_counts_.assign(2, 0);
        controller.dialog_previews_.assign(2, {});
        controller.read_inbox_max_ids_.assign(2, 0);
        controller.server_read_inbox_max_ids_.assign(2, 0);
        controller.read_outbox_max_ids_.assign(2, 0);
        controller.read_report_due_us_.assign(2, 0);
        controller.recent_dialog_peers_ = {contact.peer};
        controller.dialogs_confirmed_peers_ = 1;
        controller.model_.phase = AppPhase::Ready;

        controller.dialog_pin_request_id_ = 91;
        controller.pending_dialog_pin_.active = true;
        controller.pending_dialog_pin_.peer = contact.peer;
        controller.pending_dialog_pin_.folder_id = 0;
        controller.pending_dialog_pin_.pinned = true;
        controller.rebuild_model();
        assert(!controller.model_.dialogs[2].pinned);
        assert(controller.model_.dialogs[2].pin_pending);

        mtproto::TlWriter accepted;
        accepted.put_u32(0x997275b5U);  // boolTrue
        controller.finish_dialog_pin(accepted.take());
        assert(controller.dialog_pin_request_id_ == 0);
        assert(!controller.pending_dialog_pin_.active);
        assert(controller.recent_pinned_peers_.size() == 1);
        assert(controller.model_.dialogs[2].pinned);
        assert(!controller.model_.dialogs[2].pin_pending);

        // A negative result never performs the requested optimistic unpin.
        controller.dialog_pin_request_id_ = 92;
        controller.pending_dialog_pin_.active = true;
        controller.pending_dialog_pin_.peer = contact.peer;
        controller.pending_dialog_pin_.folder_id = 0;
        controller.pending_dialog_pin_.pinned = false;
        mtproto::TlWriter rejected;
        rejected.put_u32(0xbc799737U);  // boolFalse
        controller.finish_dialog_pin(rejected.take());
        assert(controller.recent_pinned_peers_.size() == 1);
        assert(controller.model_.dialogs[2].pinned);
        assert(controller.model_.status == "Chat pin not changed");
        remove_cache_files(cache_path);
    }

    static mtproto::ApiContact forum_contact(std::int64_t id,
                                             const char* title) {
        mtproto::ApiContact contact;
        contact.peer = {mtproto::ApiPeerKind::Channel, id, -id * 10};
        contact.title = title;
        contact.from_dialogs = true;
        contact.writable = true;
        contact.forum = true;
        return contact;
    }

    static mtproto::ApiForumTopic forum_topic(std::int32_t id,
                                               std::int32_t message_id,
                                               const char* title,
                                               const char* preview) {
        mtproto::ApiForumTopic topic;
        topic.id = id;
        topic.date = 1700000000 + id;
        topic.top_message = message_id;
        topic.title = title;
        topic.preview.id = message_id;
        topic.preview.topic_id = id;
        topic.preview.timestamp = topic.date;
        topic.preview.text = preview;
        topic.unread_count = 1;
        return topic;
    }

    static void seed_forum_slots(AppController& controller) {
        const std::size_t count = controller.contacts_.size() + 1;
        controller.histories_.assign(count, {});
        controller.history_loaded_.assign(count, false);
        controller.history_complete_.assign(count, false);
        controller.unread_counts_.assign(count, 0);
        controller.dialog_previews_.assign(count, {});
        controller.read_inbox_max_ids_.assign(count, 0);
        controller.server_read_inbox_max_ids_.assign(count, 0);
        controller.read_outbox_max_ids_.assign(count, 0);
        controller.read_report_due_us_.assign(count, 0);
    }

    static std::size_t dialog_named(const AppController& controller,
                                    const std::string& title) {
        const auto found = std::find_if(
            controller.model_.dialogs.begin(), controller.model_.dialogs.end(),
            [&title](const Dialog& dialog) { return dialog.title == title; });
        assert(found != controller.model_.dialogs.end());
        return static_cast<std::size_t>(
            std::distance(controller.model_.dialogs.begin(), found));
    }

    static void forum_topic_state_is_cache_first_paginated_and_race_safe() {
        const std::string state_path =
            "/tmp/telegram-3ds-forum-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);
        AppController controller(
            "/tmp/telegram-3ds-forum-session.tgs", state_path);
        controller.session_.user_id = 1;
        controller.contacts_ = {forum_contact(9001, "Forum A"),
                                forum_contact(9002, "Forum B")};
        seed_forum_slots(controller);
        controller.recent_dialog_peers_ = {controller.contacts_[0].peer,
                                           controller.contacts_[1].peer};
        controller.dialogs_confirmed_peers_ = 2;

        cache::ForumTopicsCache forum_a;
        forum_a.peer = controller.contacts_[0].peer;
        forum_a.total_count = 2;
        forum_a.topics = {forum_topic(77, 500, "Cached live", "new push"),
                          forum_topic(88, 300, "Cached tail", "cached")};
        cache::ForumTopicsCache forum_b;
        forum_b.peer = controller.contacts_[1].peer;
        forum_b.total_count = 1;
        forum_b.complete = true;
        forum_b.topics = {forum_topic(99, 600, "Other forum", "other")};
        controller.forum_topics_ = {forum_a, forum_b};

        cache::ForumTopicHistoryCache retained;
        retained.peer = forum_a.peer;
        retained.topic_id = 77;
        retained.loaded = true;
        retained.messages = {forum_a.topics[0].preview};
        controller.forum_topic_histories_ = {retained};
        controller.model_.phase = AppPhase::Ready;
        controller.rebuild_model();

        controller.model_.selected_dialog = dialog_named(controller, "Forum A");
        controller.dispatch({ui::UiActionType::OpenDialog, 0, {}});
        assert(controller.model_.forum_open && !controller.model_.chat_open);
        assert(controller.model_.forum_topics.size() == 2);
        assert(controller.model_.forum_topics[0].title == "Cached live");

        std::string error;
        assert(controller.save_dialog_cache(error));
        cache::DialogCacheSnapshot restored;
        assert(cache::load_dialog_cache(cache_path, 1, restored, error));
        assert(restored.contacts.size() == 2);
        assert(restored.contacts[0].forum);
        assert(restored.forum_topics.size() == 2);
        assert(restored.forum_topic_histories.size() == 1);
        assert(restored.forum_topic_histories[0].messages[0].topic_id == 77);

        // A first live page replaces only its confirmed prefix. A newer push
        // already in cache remains newer than the causally older RPC preview.
        controller.forum_topics_request_id_ = 70;
        controller.forum_topics_loading_ = true;
        controller.forum_topics_loading_more_ = false;
        controller.forum_topics_loading_peer_ = forum_a.peer;
        mtproto::ForumTopicsResult first_page;
        first_page.total_count = 2;
        first_page.topics = {
            forum_topic(77, 400, "Live title", "stale server preview")};
        controller.finish_forum_topics_load(first_page);
        const cache::ForumTopicsCache* saved_a = controller.forum_cache(
            forum_a.peer);
        assert(saved_a != nullptr && saved_a->topics.size() == 2);
        assert(saved_a->topics[0].preview.id == 500);
        assert(controller.model_.forum_more_available);

        controller.forum_topics_request_id_ = 71;
        controller.forum_topics_loading_ = true;
        controller.forum_topics_loading_more_ = true;
        controller.forum_topics_loading_peer_ = forum_a.peer;
        controller.forum_topics_confirmed_ = 1;
        mtproto::ForumTopicsResult second_page;
        second_page.total_count = 2;
        second_page.topics = {
            forum_topic(88, 350, "Live tail", "new tail")};
        controller.finish_forum_topics_load(second_page);
        saved_a = controller.forum_cache(forum_a.peer);
        assert(saved_a != nullptr && saved_a->topics.size() == 2);
        assert(saved_a->topics[1].preview.id == 350);
        assert(saved_a->complete);

        // Opening another forum while A is in flight keeps B on screen. The
        // late A page may update A's cache, but it may not switch navigation.
        controller.forum_topics_request_id_ = 72;
        controller.forum_topics_loading_ = true;
        controller.forum_topics_loading_peer_ = forum_a.peer;
        controller.model_.selected_dialog = dialog_named(controller, "Forum B");
        controller.dispatch({ui::UiActionType::OpenDialog, 0, {}});
        assert(controller.active_forum_peer_.user_id == 9002);
        mtproto::ForumTopicsResult stale_a;
        stale_a.total_count = 1;
        stale_a.topics = {forum_topic(77, 700, "A changed", "late A")};
        controller.finish_forum_topics_load(stale_a);
        assert(controller.active_forum_peer_.user_id == 9002);
        assert(controller.model_.forum_open && !controller.model_.chat_open);
        assert(controller.model_.forum_topics.size() == 1);
        assert(controller.model_.forum_topics[0].id == 99);
        remove_cache_files(cache_path);
    }

    static void forum_topic_navigation_uses_thread_history() {
        const std::string state_path =
            "/tmp/telegram-3ds-forum-navigation-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        remove_cache_files(cache_path);
        AppController controller(
            "/tmp/telegram-3ds-forum-navigation-session.tgs", state_path);
        controller.session_.user_id = 1;
        controller.contacts_ = {forum_contact(9100, "Project forum")};
        seed_forum_slots(controller);
        controller.recent_dialog_peers_ = {controller.contacts_[0].peer};
        controller.dialogs_confirmed_peers_ = 1;
        mtproto::ApiMessage parent;
        parent.id = 900;
        parent.text = "parent history must not leak";
        controller.histories_[1] = {parent};
        controller.history_loaded_[1] = true;

        cache::ForumTopicsCache topics;
        topics.peer = controller.contacts_[0].peer;
        topics.total_count = 2;
        topics.complete = true;
        topics.topics = {forum_topic(11, 101, "General", "general"),
                         forum_topic(22, 202, "Builds", "release")};
        controller.forum_topics_ = {topics};
        cache::ForumTopicHistoryCache builds;
        builds.peer = topics.peer;
        builds.topic_id = 22;
        builds.loaded = true;
        builds.complete = false;
        builds.messages = {forum_topic(22, 202, "Builds", "thread message")
                               .preview};
        controller.forum_topic_histories_ = {builds};
        controller.model_.phase = AppPhase::Ready;
        controller.rebuild_model();

        controller.model_.selected_dialog =
            dialog_named(controller, "Project forum");
        controller.dispatch({ui::UiActionType::OpenDialog, 0, {}});
        assert(controller.model_.forum_open && !controller.model_.chat_open);
        assert(controller.model_.selected_forum_topic == 0);
        controller.dispatch(
            {ui::UiActionType::SelectForumTopicNext, 0, {}});
        assert(controller.model_.selected_forum_topic == 1);
        controller.dispatch({ui::UiActionType::OpenForumTopic, 0, {}});
        assert(controller.model_.forum_open && controller.model_.chat_open);
        assert(controller.model_.active_topic_id == 22);
        assert(controller.model_.active_topic_title == "Builds");
        assert(controller.model_.messages.size() == 1);
        assert(controller.model_.messages[0].text == "thread message");
        assert(controller.model_.can_compose);
        assert(!controller.model_.can_react);

        controller.dispatch({ui::UiActionType::BackToForumTopics, 0, {}});
        assert(controller.model_.forum_open && !controller.model_.chat_open);
        assert(controller.model_.active_topic_id == 0);
        assert(controller.model_.selected_forum_topic == 1);
        controller.dispatch({ui::UiActionType::BackToDialogs, 0, {}});
        assert(!controller.model_.forum_open && !controller.model_.chat_open);
        assert(controller.model_.dialogs[controller.model_.selected_dialog]
                   .title == "Project forum");
        remove_cache_files(cache_path);
    }

    static void forum_topic_sends_are_durable_and_isolated() {
        const std::string state_path =
            "/tmp/telegram-3ds-forum-send-state.tgs";
        const std::string cache_path = state_path + ".dialogs";
        const std::string outbox_path = state_path + ".outbox";
        remove_cache_files(cache_path);
        remove_cache_files(outbox_path);
        (void)std::remove((outbox_path + ".corrupt").c_str());

        AppController controller(
            "/tmp/telegram-3ds-forum-send-session.tgs", state_path);
        controller.session_.user_id = 1;
        controller.contacts_ = {forum_contact(9200, "Release forum")};
        seed_forum_slots(controller);
        controller.recent_dialog_peers_ = {controller.contacts_[0].peer};
        controller.dialogs_confirmed_peers_ = 1;
        controller.history_loaded_[1] = true;

        cache::ForumTopicsCache topics;
        topics.peer = controller.contacts_[0].peer;
        topics.total_count = 2;
        topics.complete = true;
        topics.topics = {forum_topic(1, 101, "General", "general"),
                         forum_topic(22, 202, "Builds", "release")};
        controller.forum_topics_ = {topics};

        cache::ForumTopicHistoryCache general;
        general.peer = topics.peer;
        general.topic_id = 1;
        general.loaded = true;
        general.complete = false;
        general.messages = {
            forum_topic(1, 101, "General", "general message").preview};
        cache::ForumTopicHistoryCache builds;
        builds.peer = topics.peer;
        builds.topic_id = 22;
        builds.loaded = true;
        builds.complete = false;
        builds.messages = {
            forum_topic(22, 202, "Builds", "thread message").preview};
        controller.forum_topic_histories_ = {general, builds};
        controller.model_.phase = AppPhase::Ready;
        controller.rebuild_model();

        controller.model_.selected_dialog =
            dialog_named(controller, "Release forum");
        controller.dispatch({ui::UiActionType::OpenDialog, 0, {}});
        controller.dispatch(
            {ui::UiActionType::SelectForumTopicNext, 0, {}});
        controller.dispatch({ui::UiActionType::OpenForumTopic, 0, {}});
        assert(controller.model_.active_topic_id == 22);
        assert(controller.model_.can_compose);

        ui::UiAction first;
        first.type = ui::UiActionType::Compose;
        first.draft = "first topic message";
        first.topic_id = 22;
        first.entities={{0,5,0,{},MessageEntityKind::Bold}};
        controller.dispatch(first);
        assert(controller.pending_send_.active);
        assert(controller.pending_send_.topic_id == 22);
        assert(controller.pending_send_.entities.size()==1 && controller.pending_send_.entities[0].kind==mtproto::ApiTextEntityKind::Bold);
        assert(controller.pending_send_.peer.kind ==
               mtproto::ApiPeerKind::Channel);
        assert(controller.model_.messages.size() == 2);
        assert(controller.model_.messages.back().text == first.draft);

        ui::UiAction reply;
        reply.type = ui::UiActionType::Compose;
        reply.draft = "second topic message";
        reply.reply_to_message_id = 202;
        reply.topic_id = 22;
        controller.dispatch(reply);
        assert(controller.queued_sends_.size() == 1);
        assert(controller.queued_sends_[0].topic_id == 22);
        assert(controller.queued_sends_[0].reply_to_message_id == 202);
        assert(controller.model_.messages.size() == 3);
        assert(controller.model_.messages.back().text == reply.draft);

        app::outbox::Records persisted;
        std::string error;
        assert(app::outbox::load(outbox_path, 1, persisted, error));
        assert(persisted.size() == 2);
        assert(persisted[0].topic_id == 22);
        assert(persisted[0].entities.size()==1&&persisted[0].entities[0].kind==mtproto::ApiTextEntityKind::Bold);
        assert(persisted[1].topic_id == 22);
        assert(persisted[1].reply_to_message_id == 202);

        // A delayed action captured in another topic must be rejected instead
        // of being retargeted to whichever topic is open now.
        ui::UiAction stale;
        stale.type = ui::UiActionType::Compose;
        stale.draft = "must not escape";
        stale.topic_id = 1;
        controller.dispatch(stale);
        assert(controller.queued_sends_.size() == 1);

        // Pending bubbles are scoped to their durable topic route. General
        // neither displays nor absorbs the two queued Builds messages.
        controller.dispatch({ui::UiActionType::BackToForumTopics, 0, {}});
        controller.dispatch(
            {ui::UiActionType::SelectForumTopicPrevious, 0, {}});
        controller.dispatch({ui::UiActionType::OpenForumTopic, 0, {}});
        assert(controller.model_.active_topic_id == 1);
        assert(controller.model_.messages.size() == 1);
        assert(controller.model_.messages[0].text == "general message");

        ui::UiAction general_send;
        general_send.type = ui::UiActionType::Compose;
        general_send.draft = "general queued";
        general_send.topic_id = 1;
        controller.dispatch(general_send);
        assert(controller.queued_sends_.size() == 2);
        assert(controller.queued_sends_[1].topic_id == 1);
        assert(controller.model_.messages.size() == 2);
        assert(controller.model_.messages.back().text == general_send.draft);

        controller.dispatch({ui::UiActionType::BackToForumTopics, 0, {}});
        controller.dispatch(
            {ui::UiActionType::SelectForumTopicNext, 0, {}});
        controller.dispatch({ui::UiActionType::OpenForumTopic, 0, {}});
        assert(controller.model_.active_topic_id == 22);
        assert(controller.model_.messages.size() == 3);
        assert(std::none_of(
            controller.model_.messages.begin(), controller.model_.messages.end(),
            [&general_send](const Message& message) {
                return message.text == general_send.draft;
            }));

        // Restart recovery keeps the same ordered burst and exact routes.
        AppController restored(
            "/tmp/telegram-3ds-forum-send-session.tgs", state_path);
        restored.session_.user_id = 1;
        assert(restored.load_pending_send(error));
        assert(restored.pending_send_.topic_id == 22);
        assert(restored.queued_sends_.size() == 2);
        assert(restored.queued_sends_[0].topic_id == 22);
        assert(restored.queued_sends_[0].reply_to_message_id == 202);
        assert(restored.queued_sends_[1].topic_id == 1);

        remove_cache_files(cache_path);
        remove_cache_files(outbox_path);
        (void)std::remove((outbox_path + ".corrupt").c_str());
    }
};

}  // namespace tg3ds::app

namespace {

std::vector<std::uint8_t> from_hex(const std::string& value) {
    assert(value.size() % 2 == 0);
    std::vector<std::uint8_t> result;
    result.reserve(value.size() / 2);
    for (std::size_t i = 0; i < value.size(); i += 2) {
        result.push_back(static_cast<std::uint8_t>(
            std::stoul(value.substr(i, 2), nullptr, 16)));
    }
    return result;
}

template <std::size_t Size>
std::array<std::uint8_t, Size> array_from_hex(const std::string& value) {
    const std::vector<std::uint8_t> bytes = from_hex(value);
    assert(bytes.size() == Size);
    std::array<std::uint8_t, Size> result{};
    std::copy(bytes.begin(), bytes.end(), result.begin());
    return result;
}

template <typename T>
void append_le(std::vector<std::uint8_t>& output, T value) {
    using Unsigned = std::make_unsigned_t<T>;
    const Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        output.push_back(static_cast<std::uint8_t>(bits >> (index * 8)));
    }
}

bool deterministic_random(std::uint8_t* output, std::size_t size) {
    if (output == nullptr && size != 0) {
        return false;
    }
    for (std::size_t i = 0; i < size; ++i) {
        output[i] = static_cast<std::uint8_t>(0xa0U + (i % 31U));
    }
    return true;
}

bool failing_random(std::uint8_t*, std::size_t) { return false; }

std::vector<std::uint8_t> gzip_compress(
    const std::vector<std::uint8_t>& input) {
    z_stream stream{};
    assert(deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                        MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    std::vector<std::uint8_t> output(compressBound(input.size()) + 32);
    stream.next_in = const_cast<Bytef*>(
        reinterpret_cast<const Bytef*>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = reinterpret_cast<Bytef*>(output.data());
    stream.avail_out = static_cast<uInt>(output.size());
    assert(deflate(&stream, Z_FINISH) == Z_STREAM_END);
    output.resize(stream.total_out);
    assert(deflateEnd(&stream) == Z_OK);
    return output;
}

float monospace_width(void*, float size, const std::string& value) {
    std::size_t glyphs = 0;
    for (std::size_t offset = 0; offset < value.size();
         offset = tg3ds::ui::utf8_next(value, offset)) {
        ++glyphs;
    }
    return static_cast<float>(glyphs) * size * 10.0f;
}

void test_image_decode() {
    const tg3ds::ui::VisualFixture fixture =
        tg3ds::ui::make_visual_fixture(13);
    assert(fixture.model.messages.size() == 1);
    const std::vector<std::uint8_t>& jpeg =
        fixture.model.messages.front().media.thumbnail;
    assert(!jpeg.empty());

    tg3ds::ui::DecodedImage decoded;
    assert(tg3ds::ui::decode_image(jpeg, decoded));
    // Fixture 13 is a 320x240 progressive JPEG: this covers the exact larger
    // PICA texture/UV path that an ordinary received photo uses, not only an
    // icon-sized thumbnail.
    assert(decoded.width == 320);
    assert(decoded.height == 240);
    assert(decoded.texture_width == 512);
    assert(decoded.texture_height == 256);
    assert(decoded.pixels.size() == 512U * 256U);

    const tg3ds::ui::VisualFixture replies =
        tg3ds::ui::make_visual_fixture(18);
    const tg3ds::ui::VisualFixture message_actions =
        tg3ds::ui::make_visual_fixture(19);
    const tg3ds::ui::VisualFixture forward_picker =
        tg3ds::ui::make_visual_fixture(20);
    const tg3ds::ui::VisualFixture reaction_picker =
        tg3ds::ui::make_visual_fixture(21);
    const tg3ds::ui::VisualFixture link_viewer =
        tg3ds::ui::make_visual_fixture(22);
    const tg3ds::ui::VisualFixture custom_emoji =
        tg3ds::ui::make_visual_fixture(23);
    const tg3ds::ui::VisualFixture emoji_picker =
        tg3ds::ui::make_visual_fixture(24);
    const tg3ds::ui::VisualFixture custom_emoji_picker =
        tg3ds::ui::make_visual_fixture(25);
    assert(tg3ds::ui::visual_fixture_count() == 31);
    assert(replies.open_reply_composer);
    assert(replies.model.messages.size() == 3);
    assert(replies.model.messages[1].reply_to_message_id == 1801);
    assert(replies.model.messages[1].reply_author == "You");
    assert(message_actions.open_message_actions);
    assert(message_actions.model.messages.size() == 2);
    assert(message_actions.model.messages.back().id == 1902);
    assert(message_actions.model.messages.back().outgoing);
    assert(message_actions.model.messages.back().media.kind ==
           tg3ds::MediaKind::None);
    assert(forward_picker.open_forward_picker);
    assert(forward_picker.model.messages.size() == 2);
    assert(forward_picker.model.messages.back().id == 2002);
    assert(forward_picker.model.messages.back().outgoing);
    assert(reaction_picker.open_reaction_picker);
    assert(link_viewer.open_link_viewer);
    assert(link_viewer.model.messages.size() == 1);
    assert(link_viewer.model.messages.front().entities.size() == 2);
    assert(custom_emoji.model.messages.size() == 1);
    assert(custom_emoji.model.messages.front().entities.size() == 2);
    assert(custom_emoji.model.messages.front().reactions.size() == 2);
    assert(custom_emoji.model.messages.front().reactions.front().custom_emoji_id ==
           -23001);
    assert(custom_emoji.model.messages.front().reactions.front().chosen);
    assert(custom_emoji.model.custom_emoji_documents.size() == 2);
    assert(emoji_picker.open_composer);
    assert(emoji_picker.open_emoji_picker);
    assert(emoji_picker.model.compose_draft == "Twemoji 🫨 👍🏽 🇨🇦");
    assert(custom_emoji_picker.open_sticker_picker);
    assert(custom_emoji_picker.open_custom_emoji_picker);
    assert(custom_emoji_picker.model.custom_emoji_documents.size() == 3);
    assert(reaction_picker.model.can_react);
    assert(reaction_picker.model.messages.size() == 1);
    assert(reaction_picker.model.messages.front().reactions.size() == 4);
    assert(reaction_picker.model.messages.front().reactions.front().chosen);
    assert(reaction_picker.model.messages.front().reactions[2].kind ==
           tg3ds::MessageReactionKind::CustomEmoji);
    assert(reaction_picker.model.messages.front().reactions[3].kind ==
           tg3ds::MessageReactionKind::Paid);

    assert(tg3ds::ui::tiled_rgba8_index(0, 0, 16) == 0);
    assert(tg3ds::ui::tiled_rgba8_index(1, 0, 16) == 1);
    assert(tg3ds::ui::tiled_rgba8_index(0, 1, 16) == 2);
    assert(tg3ds::ui::tiled_rgba8_index(2, 0, 16) == 4);
    assert(tg3ds::ui::tiled_rgba8_index(8, 0, 16) == 64);
    assert(tg3ds::ui::tiled_rgba8_index(0, 8, 16) == 128);
    assert(tg3ds::ui::tiled_rgba8_index(8, 8, 16) == 192);

    std::uint32_t min_luma = 255U * 3U;
    std::uint32_t max_luma = 0;
    for (int y = 0; y < decoded.height; ++y) {
        for (int x = 0; x < decoded.width; ++x) {
            const std::uint32_t pixel = decoded.pixels[
                tg3ds::ui::tiled_rgba8_index(x, y,
                                              decoded.texture_width)];
            assert((pixel & 0xffU) == 0xffU);
            const std::uint32_t luma = (pixel >> 24U) +
                                       ((pixel >> 16U) & 0xffU) +
                                       ((pixel >> 8U) & 0xffU);
            min_luma = std::min(min_luma, luma);
            max_luma = std::max(max_luma, luma);
        }
    }
    assert(max_luma > min_luma + 100U);
    assert(decoded.pixels[tg3ds::ui::tiled_rgba8_index(511, 255, 512)] == 0);

    tg3ds::ui::DecodedImage tiny;
    assert(tg3ds::ui::decode_image_scaled(jpeg, 22, tiny));
    assert(tiny.width == 22);
    assert(tiny.height == 16);
    assert(tiny.texture_width == 32);
    assert(tiny.texture_height == 16);
    assert(tiny.pixels.size() == 32U * 16U);

    const std::string path = "/tmp/telegram-3ds-image-decode-unit.jpg";
    std::remove(path.c_str());
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        assert(output);
        output.write(reinterpret_cast<const char*>(jpeg.data()),
                     static_cast<std::streamsize>(jpeg.size()));
        assert(output);
    }
    tg3ds::ui::DecodedImage from_file;
    assert(tg3ds::ui::decode_image_file(path, from_file));
    assert(from_file.width == decoded.width);
    assert(from_file.height == decoded.height);
    assert(from_file.pixels == decoded.pixels);
    assert(std::remove(path.c_str()) == 0);

    // This is an upstream libwebp fixture, not a hand-written approximation:
    // normal Telegram static stickers use the same WebP decode route before
    // their pixels are tiled for PICA200.
    const std::string webp_path = "vendor/libwebp/examples/test.webp";
    tg3ds::ui::DecodedImage webp;
    assert(tg3ds::ui::decode_image_file(webp_path, webp));
    assert(webp.width == 128);
    assert(webp.height == 128);
    assert(webp.texture_width == 128);
    assert(webp.texture_height == 128);
    assert(webp.pixels.size() == 128U * 128U);
    assert(std::any_of(webp.pixels.begin(), webp.pixels.end(),
                       [](std::uint32_t pixel) { return pixel != 0; }));

    assert(!tg3ds::ui::decode_image({0xff, 0xd8, 0xff, 0xd9}, decoded));
    assert(decoded.pixels.empty());
}

std::vector<std::uint8_t> tgs_fixture() {
    std::ifstream input("vendor/thorvg/test/resources/test9.lot",
                        std::ios::binary);
    assert(input);
    const std::vector<std::uint8_t> json{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    assert(!json.empty());
    return gzip_compress(json);
}

void test_tgs_decode() {
    const std::vector<std::uint8_t> tgs = tgs_fixture();
    assert(tgs.size() <= tg3ds::ui::kMaxTgsCompressedBytes);

    tg3ds::ui::TgsPlayer player;
    std::string error;
    assert(player.load(tgs, 64, error));
    assert(error.empty());
    assert(player.ready());
    assert(player.metadata().source_width == 400);
    assert(player.metadata().source_height == 400);
    assert(player.metadata().total_frames == 60.0f);
    assert(player.metadata().duration_seconds > 1.99f);
    assert(player.metadata().duration_seconds < 2.01f);

    tg3ds::ui::TgsPlayer malformed;
    assert(!malformed.load({0x1f, 0x8b, 0, 0, 0, 0, 0, 0, 0, 0},
                           64, error));
    assert(!error.empty());

    std::vector<std::uint8_t> oversized_json(
        tg3ds::ui::kMaxTgsJsonBytes + 1U, static_cast<std::uint8_t>(' '));
    oversized_json.front() = static_cast<std::uint8_t>('{');
    const std::vector<std::uint8_t> oversized =
        gzip_compress(oversized_json);
    assert(oversized.size() < tg3ds::ui::kMaxTgsCompressedBytes);
    assert(!malformed.load(oversized, 64, error));
    assert(error.find("exceeds") != std::string::npos);
}

void test_tgs_playback() {
    const std::vector<std::uint8_t> tgs = tgs_fixture();
    tg3ds::ui::TgsPlayer player;
    std::string error;
    assert(player.load(tgs, 64, error));
    assert(player.frame_at(0) == 0.0f);
    assert(player.frame_at(1000) > 29.9f);
    assert(player.frame_at(1000) < 30.1f);
    assert(player.frame_at(2000) < 0.1f);

    tg3ds::ui::DecodedImage first;
    tg3ds::ui::DecodedImage second;
    assert(player.render_frame(0.0f, first, error));
    assert(player.render_frame(30.0f, second, error));
    assert(first.width == 64 && first.height == 64);
    assert(first.texture_width == 64 && first.texture_height == 64);
    assert(first.pixels.size() == 64U * 64U);
    assert(std::any_of(first.pixels.begin(), first.pixels.end(),
                       [](std::uint32_t pixel) { return pixel != 0; }));
    assert(first.pixels != second.pixels);

    tg3ds::app::AppControllerTestAccess::
        tgs_download_is_validated_and_cached(tgs);
}

void test_animated_custom_emoji() {
    const std::vector<std::uint8_t> tgs = tgs_fixture();
    tg3ds::app::AppControllerTestAccess::
        animated_custom_emoji_is_silent_and_cached(tgs);

    tg3ds::Message message{41, "Ada", "Animated +", "now", false};
    message.entities = {
        {tg3ds::MessageEntityKind::CustomEmoji, 9, 1, {}, -78001},
    };
    tg3ds::CustomEmojiAsset animated;
    animated.document_id = -78001;
    animated.media.kind = tg3ds::MediaKind::Sticker;
    animated.media.mime_type = "application/x-tgsticker";
    animated.media.alt = "+";
    animated.media.local_path = "/tmp/ready-custom-emoji.tgs";
    animated.media.transfer_state = tg3ds::MediaTransferState::Ready;
    assert(tg3ds::ui::is_animated_custom_emoji(animated));
    assert(tg3ds::ui::is_drawable_custom_emoji(animated));

    const tg3ds::ui::TextMeasure measure{nullptr, monospace_width};
    const std::vector<tg3ds::ui::RichTextLine> lines =
        tg3ds::ui::layout_message_rich_text(measure, message, {animated},
                                             1.0f, 140.0f, 2);
    assert(lines.size() == 1);
    assert(lines.front().runs.size() == 2);
    assert(lines.front().runs.back().drawable_custom_emoji);
    assert(lines.front().runs.back().custom_emoji_id == animated.document_id);
    assert(lines.front().width == 104.0f);  // "Animated " + 14px media box

    tg3ds::CustomEmojiAsset webm = animated;
    webm.media.mime_type = "video/webm";
    assert(!tg3ds::ui::is_animated_custom_emoji(webm));
    assert(!tg3ds::ui::is_drawable_custom_emoji(webm));
}

void test_twemoji_pack() {
    tg3ds::ui::EmojiPack pack;
    std::string error;
    assert(pack.load("assets/twemoji-17.pack", &error));
    assert(error.empty());
    assert(pack.loaded());
    assert(pack.size() == 4009);

    std::string shaking_face;
    tg3ds::ui::append_utf8(shaking_face, 0x1fae8U);
    const std::optional<tg3ds::ui::EmojiPackMatch> face =
        pack.match(shaking_face, 0);
    assert(face.has_value());
    assert(face->component_count == 1);
    assert(face->byte_width == shaking_face.size());

    std::string toned_thumb;
    tg3ds::ui::append_utf8(toned_thumb, 0x1f44dU);
    tg3ds::ui::append_utf8(toned_thumb, 0x1f3fdU);
    const std::optional<tg3ds::ui::EmojiPackMatch> thumb =
        pack.match(toned_thumb, 0);
    assert(thumb.has_value());
    assert(thumb->component_count == 2);
    assert(thumb->byte_width == toned_thumb.size());

    std::string canadian_flag;
    tg3ds::ui::append_utf8(canadian_flag, 0x1f1e8U);
    tg3ds::ui::append_utf8(canadian_flag, 0x1f1e6U);
    const std::optional<tg3ds::ui::EmojiPackMatch> flag =
        pack.match(canadian_flag, 0);
    assert(flag.has_value());
    assert(flag->component_count == 2);

    std::string keycap = "#";
    tg3ds::ui::append_utf8(keycap, 0xfe0fU);
    tg3ds::ui::append_utf8(keycap, 0x20e3U);
    const std::optional<tg3ds::ui::EmojiPackMatch> keycap_match =
        pack.match(keycap, 0);
    assert(keycap_match.has_value());
    assert(keycap_match->component_count == 2);
    assert(keycap_match->byte_width == keycap.size());

    std::string text_copyright;
    tg3ds::ui::append_utf8(text_copyright, 0x00a9U);
    tg3ds::ui::append_utf8(text_copyright, 0xfe0eU);
    assert(!pack.match(text_copyright, 0).has_value());
    assert(!pack.match("ordinary text", 0).has_value());

    std::vector<std::uint8_t> png;
    assert(pack.read_png(face->entry_index, png));
    assert(png.size() >= 24);
    assert((png[0] == 0x89U && png[1] == 'P' && png[2] == 'N' &&
            png[3] == 'G'));
    assert(!pack.read_png(pack.size(), png));
    assert(png.empty());

    pack.clear();
    assert(!pack.loaded());
    assert(!pack.match(shaking_face, 0).has_value());
    assert(!pack.load("/tmp/telegram-3ds-no-such-emoji-pack", &error));
    assert(!error.empty());
}

void test_text_layout() {
    const tg3ds::ui::TextMeasure measure{nullptr, monospace_width};
    const std::string cyrillic = "A\xd0\x96" "B";
    assert(tg3ds::ui::utf8_next(cyrillic, 0) == 1);
    assert(tg3ds::ui::utf8_next(cyrillic, 1) == 3);
    assert(tg3ds::ui::utf8_next(cyrillic, 3) == 4);
    assert(tg3ds::ui::utf8_codepoint_count(cyrillic) == 3);

    const std::string shortened =
        tg3ds::ui::ellipsize(measure, "Telegram dialog title", 1.0f, 100.0f);
    assert(shortened == "Telegra...");
    assert(monospace_width(nullptr, 1.0f, shortened) <= 100.0f);

    const std::vector<std::string> wrapped = tg3ds::ui::wrap_lines(
        measure, "One two three four", 1.0f, 90.0f, 3);
    assert((wrapped == std::vector<std::string>{"One two", "three", "four"}));

    const std::vector<std::string> clipped = tg3ds::ui::wrap_lines(
        measure, "One two three four", 1.0f, 90.0f, 2);
    assert((clipped == std::vector<std::string>{"One two", "three..."}));

    const std::vector<std::string> explicit_lines = tg3ds::ui::wrap_lines(
        measure, "One\ntwo", 1.0f, 90.0f, 3);
    assert((explicit_lines == std::vector<std::string>{"One", "two"}));
}

void test_rich_text_layout() {
    const tg3ds::ui::TextMeasure measure{nullptr, monospace_width};
    tg3ds::Message message{1, "Ada", std::string("A") + "\xf0\x9f\x98\x80" +
                                          " B",
                            "now", false};
    // Telegram entity offsets are UTF-16: the astral character occupies two
    // units, while the final B starts at unit four.
    message.entities = {
        {tg3ds::MessageEntityKind::CustomEmoji, 1, 2, {}, -77},
        {tg3ds::MessageEntityKind::CustomEmoji, 4, 1, {}, 88},
    };

    tg3ds::CustomEmojiAsset static_emoji;
    static_emoji.document_id = -77;
    static_emoji.media.kind = tg3ds::MediaKind::Sticker;
    static_emoji.media.mime_type = "image/webp";
    static_emoji.media.thumbnail = {0x52};
    static_emoji.media.alt = ":spark:";

    tg3ds::CustomEmojiAsset animated_emoji;
    animated_emoji.document_id = 88;
    animated_emoji.media.kind = tg3ds::MediaKind::Sticker;
    animated_emoji.media.mime_type = "application/x-tgsticker";
    animated_emoji.media.alt = "*";

    const std::vector<tg3ds::ui::RichTextLine> lines =
        tg3ds::ui::layout_message_rich_text(
            measure, message, {static_emoji, animated_emoji}, 1.0f, 100.0f,
            4);
    assert(lines.size() == 1);
    assert(lines.front().runs.size() == 3);
    assert(lines.front().runs[0].text == "A");
    assert(lines.front().runs[1].drawable_custom_emoji);
    assert(lines.front().runs[1].custom_emoji_id == -77);
    assert(lines.front().runs[1].text == ":spark:");
    // TGS stays visible through the document's alt until it has a real
    // renderer, rather than turning into an empty, misleading box.
    assert(!lines.front().runs[2].drawable_custom_emoji);
    assert(lines.front().runs[2].text == " *");
    assert(lines.front().width == 44.0f);  // A + 14px image + space + alt

    // Telegram often supplies a static thumb for an animated custom emoji.
    // That is a valid bounded preview even though the full TGS is not an
    // image the media decoder can open.
    animated_emoji.media.thumbnail = {0x52};
    const std::vector<tg3ds::ui::RichTextLine> animated_preview =
        tg3ds::ui::layout_message_rich_text(
            measure, message, {static_emoji, animated_emoji}, 1.0f, 100.0f,
            4);
    assert(animated_preview.size() == 1);
    assert(animated_preview.front().runs.size() == 4);
    assert(animated_preview.front().runs[3].drawable_custom_emoji);
    assert(animated_preview.front().runs[3].custom_emoji_id == 88);
    assert(animated_preview.front().width == 48.0f);

    tg3ds::Message malformed = message;
    malformed.entities = {
        // Split inside the surrogate pair. It must remain literal text.
        {tg3ds::MessageEntityKind::CustomEmoji, 2, 1, {}, -77},
    };
    const std::vector<tg3ds::ui::RichTextLine> literal =
        tg3ds::ui::layout_message_rich_text(measure, malformed,
                                             {static_emoji}, 1.0f, 100.0f, 4);
    assert(literal.size() == 1);
    assert(literal.front().runs.size() == 1);
    assert(!literal.front().runs.front().drawable_custom_emoji);
    assert(literal.front().runs.front().text == message.text);
}

void test_message_links() {
    tg3ds::Message message{1, "Ada",
                            std::string("A") + "\xF0\x9F\x98\x80" +
                                " example.com site mail@example.com +123",
                            "now", false};
    message.entities = {
        {tg3ds::MessageEntityKind::Url, 4, 11, {}, 0},
        {tg3ds::MessageEntityKind::TextUrl, 16, 4,
         "https://example.com/hidden", 0},
        {tg3ds::MessageEntityKind::Email, 21, 16, {}, 0},
        {tg3ds::MessageEntityKind::Phone, 38, 4, {}, 0},
        // This lies inside the UTF-16 surrogate pair for the emoji and must
        // never be turned into an arbitrary UTF-8 byte slice.
        {tg3ds::MessageEntityKind::Url, 2, 1, {}, 0},
    };
    const std::vector<tg3ds::ui::MessageLink> links =
        tg3ds::ui::message_links(message);
    assert(links.size() == 4);
    assert(links[0].label == "example.com");
    assert(links[0].target == "https://example.com");
    assert(links[1].label == "site");
    assert(links[1].target == "https://example.com/hidden");
    assert(links[2].target == "mailto:mail@example.com");
    assert(links[3].target == "tel:+123");
}

void test_unicode() {
    std::string emoji = "A";
    emoji += "\xf0\x9f\x98\x80";
    emoji += "B";
    const tg3ds::ui::Utf8Codepoint decoded =
        tg3ds::ui::utf8_decode(emoji, 1);
    assert(decoded.valid);
    assert(decoded.value == 0x1f600U);
    assert(decoded.width == 4);
    assert(tg3ds::ui::utf8_next(emoji, 1) == 5);
    assert(tg3ds::ui::utf8_codepoint_count(emoji) == 3);
    assert(tg3ds::ui::is_3ds_emoji_candidate(decoded.value));
    assert(tg3ds::ui::is_3ds_emoji(decoded.value));
    assert(tg3ds::ui::color_emoji_atlas_index(0x1f004U).value() == 0);
    assert(tg3ds::ui::color_emoji_atlas_index(0x1f6c5U).value() == 730);
    assert(tg3ds::ui::color_emoji_atlas_index(0x00a9U).value() == 731);
    assert(tg3ds::ui::color_emoji_atlas_index(0x3299U).value() == 839);
    assert(!tg3ds::ui::color_emoji_atlas_index('A').has_value());

    std::string keycap = "1";
    tg3ds::ui::append_utf8(keycap, 0xfe0fU);
    tg3ds::ui::append_utf8(keycap, 0x20e3U);
    const std::optional<tg3ds::ui::ColorEmojiSequenceMatch> keycap_match =
        tg3ds::ui::color_emoji_sequence_at(keycap, 0);
    assert(keycap_match.has_value());
    assert(keycap_match->atlas_index == 843);
    assert(keycap_match->byte_width == keycap.size());

    std::string text_keycap = "1";
    tg3ds::ui::append_utf8(text_keycap, 0xfe0eU);
    tg3ds::ui::append_utf8(text_keycap, 0x20e3U);
    assert(!tg3ds::ui::color_emoji_sequence_at(text_keycap, 0).has_value());

    std::string russian_flag;
    tg3ds::ui::append_utf8(russian_flag, 0x1f1f7U);
    tg3ds::ui::append_utf8(russian_flag, 0x1f1faU);
    const std::optional<tg3ds::ui::ColorEmojiSequenceMatch> flag_match =
        tg3ds::ui::color_emoji_sequence_at(russian_flag, 0);
    assert(flag_match.has_value());
    assert(flag_match->atlas_index == 860);
    assert(flag_match->byte_width == russian_flag.size());

    // The seven-part family must beat its five-part prefix in the sorted
    // sequence table.
    std::string family;
    for (const std::uint32_t codepoint :
         {0x1f468U, 0x200dU, 0x1f469U, 0x200dU, 0x1f467U, 0x200dU,
          0x1f466U}) {
        tg3ds::ui::append_utf8(family, codepoint);
    }
    const std::optional<tg3ds::ui::ColorEmojiSequenceMatch> family_match =
        tg3ds::ui::color_emoji_sequence_at(family, 0);
    assert(family_match.has_value());
    assert(family_match->atlas_index == 868);
    assert(family_match->byte_width == family.size());

    std::string unsupported_flag;
    tg3ds::ui::append_utf8(unsupported_flag, 0x1f1e8U);
    tg3ds::ui::append_utf8(unsupported_flag, 0x1f1e6U);
    assert(!tg3ds::ui::color_emoji_sequence_at(unsupported_flag, 0)
                .has_value());
    assert(!tg3ds::ui::color_emoji_sequence_at("", 0).has_value());
    assert(tg3ds::ui::emoji_private_use_alias(decoded.value) == 0xe600U);
    assert(tg3ds::ui::content_font_codepoint(decoded.value).value() ==
           0xe600U);
    assert(tg3ds::ui::is_3ds_emoji_candidate(0x1fae0U));
    assert(!tg3ds::ui::is_3ds_emoji(0x1fae0U));
    assert(tg3ds::ui::emoji_private_use_alias(0x1fae0U) == 0x1fae0U);
    assert(tg3ds::ui::content_font_codepoint(0x1fae0U).value() == '?');
    assert(tg3ds::ui::is_3ds_emoji(0x2764U));
    assert(tg3ds::ui::is_3ds_emoji_candidate(0x2764U));
    assert(tg3ds::ui::emoji_private_use_alias(0x2764U) == 0x2764U);
    assert(tg3ds::ui::content_font_codepoint(0x2764U).value() == 0x2764U);
    assert(!tg3ds::ui::content_font_codepoint(0xfe0fU).has_value());
    assert(!tg3ds::ui::is_3ds_emoji(0x2713U));
    assert(!tg3ds::ui::uses_3ds_system_font(decoded.value));
    assert(tg3ds::ui::uses_3ds_system_font(0x65e5U));

    std::string alias;
    tg3ds::ui::append_utf8(alias, 0xe600U);
    assert(alias == "\xee\x98\x80");

    const std::string invalid("\xf0\x28\x8c\x28", 4);
    const tg3ds::ui::Utf8Codepoint malformed =
        tg3ds::ui::utf8_decode(invalid, 0);
    assert(!malformed.valid);
    assert(malformed.width == 1);
}

void test_draft_editor() {
    using tg3ds::ui::DraftEditor;
    using tg3ds::ui::DraftEntity;
    using tg3ds::ui::DraftState;
    using tg3ds::ui::KeyboardLayout;

    DraftEditor editor;
    editor.open();
    assert(editor.is_open());
    assert(!editor.has_text());
    assert(editor.layout() == KeyboardLayout::Latin);
    assert(std::string(editor.key_label(0, 0)) == "q");
    assert(editor.insert_key(0, 0));
    assert(editor.insert_key(0, 1));
    assert(editor.text() == "qw");
    assert(editor.cursor() == 2);

    editor.cycle_layout();
    assert(editor.layout() == KeyboardLayout::Cyrillic);
    assert(std::string(editor.key_label(0, 0)) == "й");
    assert(editor.insert_key(0, 0));
    assert(editor.text() == "qwй");
    assert(editor.character_count() == 3);

    // Editing happens at the caret, never only at the end of the text.
    assert(editor.move_cursor(-1));
    assert(editor.cursor() == 2);
    assert(std::string(editor.key_label(3, 0)) == "ё");
    assert(editor.insert_key(3, 0));
    assert(editor.text() == "qwёй");
    assert(editor.cursor() == 3);
    assert(editor.text_with_cursor_marker() == "qwё|й");

    // Backspace removes one complete UTF-8 character before the caret.
    assert(editor.backspace());
    assert(editor.text() == "qwй");
    assert(editor.cursor() == 2);
    assert(editor.text_with_cursor_marker() == "qw|й");
    assert(editor.move_cursor(1));
    assert(!editor.move_cursor(1));
    assert(editor.insert_space());
    assert(editor.insert_newline());
    assert(editor.text() == "qwй \n");
    assert(editor.cursor() == 5);

    editor.cycle_layout();
    assert(editor.layout() == KeyboardLayout::Symbols);
    assert(std::string(editor.key_label(0, 0)) == "1");
    editor.cycle_layout();
    assert(editor.layout() == KeyboardLayout::Emoji);
    assert(editor.emoji_picker_active());
    assert(editor.emoji_category() == 0);
    assert(editor.emoji_page() == 0);
    assert(std::string(DraftEditor::emoji_category_label(0)) == "Smileys");
    assert(std::string(DraftEditor::emoji_category_icon(0)) == "😀");
    assert(std::string(editor.key_label(0, 0)) == "😀");
    assert(editor.row_length(3) == 0);
    assert(editor.cycle_emoji_page(1));
    const std::string paged_emoji = editor.key_label(1, 1);
    assert(editor.insert_key(1, 1));
    assert(editor.text().find(paged_emoji) != std::string::npos);
    assert(editor.cycle_emoji_page(-1));

    // Pages retain the canonical CLDR order across the larger-cell grid.
    assert(editor.emoji_page_count() >= 2);
    assert(editor.cycle_emoji_page(1));
    assert(editor.emoji_page() == 1);
    assert(editor.row_length(0) > 0);
    assert(!std::string(editor.key_label(0, 0)).empty());
    assert(editor.cycle_emoji_page(-1));
    assert(editor.emoji_page() == 0);

    std::size_t picker_entries = 0;
    std::map<std::string, std::size_t> picker_categories;
    bool modern_twemoji_seen = false;
    std::string shaking_face;
    tg3ds::ui::append_utf8(shaking_face, 0x1fae8U);
    for (std::size_t category = 0;
         category < DraftEditor::kEmojiCategories; ++category) {
        (void)editor.select_emoji_category(category);
        assert(editor.emoji_category() == category);
        const std::size_t pages = editor.emoji_page_count();
        assert(pages > 0);
        for (std::size_t page = 0; page < pages; ++page) {
            for (std::size_t row = 0; row < DraftEditor::kTextRows; ++row) {
                assert(editor.row_length(row) <= DraftEditor::kEmojiColumns);
                for (std::size_t column = 0;
                     column < editor.row_length(row); ++column) {
                    const std::string label = editor.key_label(row, column);
                    assert(!label.empty());
                    assert(picker_categories.emplace(label, category).second);
                    modern_twemoji_seen =
                        modern_twemoji_seen || label == shaking_face;
                    ++picker_entries;
                }
            }
            if (page + 1 < pages) assert(editor.cycle_emoji_page(1));
        }
    }
    assert(picker_entries == tg3ds::ui::detail::kEmojiPickerCount);
    assert(picker_entries == 1914);
    // Regression cases that block-range categorization got wrong.
    for (const auto& entry : std::map<std::string, std::size_t>{
        {"❤️",0}, {"🫨",0}, {"😶‍🌫️",0}, {"👍",1}, {"🙏",1}, {"👩‍💻",1},
        {"🦊",2}, {"🍕",3}, {"🚀",4}, {"🔥",4}, {"🎉",5}, {"💡",6},
        {"🔣",7}, {"🇹🇷",8}, {"🇨🇦",8}}) {
        assert(picker_categories.at(entry.first) == entry.second);
    }
    assert(!picker_categories.count("🏻") && !picker_categories.count("🇹"));
    assert(!picker_categories.count("👍🏽")); // Tone variants belong in a selector.
    (void)editor.select_emoji_category(0);
    assert(std::string(editor.key_label(0,6)) == "🤣");
    assert(std::string(editor.key_label(0,7)) == "😂");
    (void)editor.select_emoji_category(8);
    // Inserting a flag/ZWJ sequence preserves the complete qualified text.
    for (std::size_t page=0;page<editor.emoji_page_count();++page) {
        for(std::size_t row=0;row<DraftEditor::kEmojiRows;++row) {
            for(std::size_t col=0;col<editor.row_length(row);++col) {
                if(std::string(editor.key_label(row,col)) != "🇹🇷") continue;
                const auto previous=editor.text();
                assert(editor.insert_key(row,col));
                assert(editor.text()==previous+"🇹🇷");
            }
        }
        if(page+1<editor.emoji_page_count())editor.cycle_emoji_page(1);
    }
    assert(modern_twemoji_seen);
    assert(!editor.select_emoji_category(DraftEditor::kEmojiCategories));
    // A sparse final page never leaves D-pad focus on an invisible key.
    (void)editor.select_emoji_category(0);
    for (std::size_t page = 1; page < editor.emoji_page_count(); ++page)
        assert(editor.cycle_emoji_page(1));
    editor.set_focus(0, 0);
    for (std::size_t i = 0; i < DraftEditor::kTextRows + 1; ++i) {
        editor.move_focus(1, 0);
        assert(editor.focus_row() == DraftEditor::kTextRows ||
               editor.row_length(editor.focus_row()) > 0);
    }
    editor.cycle_layout();
    assert(editor.layout() == KeyboardLayout::Latin);
    assert(!editor.insert_key(DraftEditor::kTextRows, 0));
    assert(!editor.insert_key(0, 99));
    // Latin is a complete QWERTY page and keeps the Turkish letters the
    // product brief requires.  The old keyboard had a Turkish row but
    // accidentally omitted x; neither language is now a trade-off.
    assert(std::string(editor.key_label(2, 1)) == "x");
    assert(editor.row_length(3) == 12);
    assert(std::string(editor.key_label(3, 0)) == "ç");
    assert(std::string(editor.key_label(3, 2)) == "ı");
    assert(std::string(editor.key_label(3, 5)) == "ü");
    assert(std::string(editor.key_label(3, 8)) == "?");
    editor.toggle_case();
    assert(std::string(editor.key_label(2, 1)) == "X");
    assert(std::string(editor.key_label(3, 0)) == "Ç");
    assert(std::string(editor.key_label(3, 2)) == "I");
    assert(std::string(editor.key_label(3, 5)) == "Ü");
    editor.toggle_case();
    assert(std::string(editor.space_label()) == "SPACE");
    editor.cycle_layout();
    assert(std::string(editor.space_label()) == "ПРОБЕЛ");
    editor.cycle_layout();
    editor.cycle_layout();
    editor.cycle_layout();
    assert(editor.layout() == KeyboardLayout::Latin);

    // Login passwords can use capitals, the complete common symbol set, and
    // digits without requiring the message emoji page as an intermediate step.
    DraftEditor password;
    password.open();
    password.toggle_case();
    assert(std::string(password.key_label(0, 0)) == "Q");
    assert(password.layout_label() == std::string("ABC"));
    password.cycle_password_layout();
    assert(password.layout() == KeyboardLayout::Symbols);
    assert(password.row_length(0) == 12);
    assert(std::string(password.key_label(1, 0)) == "!");
    assert(std::string(password.key_label(2, 4)) == "\\");
    assert(std::string(password.key_label(3, 4)) == "`");
    password.cycle_password_layout();
    assert(password.layout() == KeyboardLayout::Cyrillic);
    password.toggle_case();
    assert(std::string(password.key_label(0, 0)) == "Й");

    // A snapshot restores text, caret and layout exactly.
    editor.cycle_layout();
    const DraftState snapshot = editor.snapshot();
    assert(snapshot.text == "qwй \n" + paged_emoji + "🇹🇷");
    assert(snapshot.cursor == tg3ds::ui::utf8_codepoint_count(snapshot.text));
    assert(snapshot.layout == KeyboardLayout::Cyrillic);
    editor.close();
    assert(!editor.is_open());

    DraftEditor restored;
    restored.open(snapshot);
    assert(restored.text() == snapshot.text);
    assert(restored.cursor() == snapshot.cursor);
    assert(restored.layout() == KeyboardLayout::Cyrillic);

    // A stale caret from disk is clamped instead of trusted.
    DraftState stale;
    stale.text = "ab";
    stale.cursor = 10;
    restored.open(stale);
    assert(restored.cursor() == 2);
    assert(restored.layout() == KeyboardLayout::Latin);

    // Focus wraps inside a row and reaches the control row.
    restored.set_focus(0, 0);
    restored.move_focus(0, -1);
    assert(restored.focus_row() == 0);
    assert(restored.focus_column() == restored.row_length(0) - 1);
    restored.move_focus(-1, 0);
    assert(restored.focus_row() == DraftEditor::kTextRows);
    assert(restored.focus_column() < DraftEditor::kControlKeys);
    restored.set_focus(DraftEditor::kTextRows, 3);
    assert(restored.activate_focused());  // erase
    assert(restored.text() == "a");
    restored.set_focus(DraftEditor::kTextRows, 2);
    assert(restored.activate_focused());  // space
    assert(restored.text() == "a ");
    restored.set_focus(DraftEditor::kTextRows, 1);
    assert(restored.activate_focused());  // case
    assert(std::string(restored.key_label(0, 0)) == "Q");
    restored.set_focus(DraftEditor::kTextRows, 0);
    assert(restored.activate_focused());  // layout
    assert(restored.layout() == KeyboardLayout::Cyrillic);
    restored.clear();
    assert(!restored.has_text());
    assert(restored.cursor() == 0);

    // The Telegram limit counts characters, not bytes.
    DraftState full;
    full.text = std::string(DraftEditor::kMaxCharacters, 'a');
    full.cursor = full.text.size();
    restored.open(full);
    assert(restored.character_count() == DraftEditor::kMaxCharacters);
    assert(!restored.insert_space());

    DraftEditor cyrillic;
    DraftState cyrillic_draft;
    cyrillic_draft.layout = KeyboardLayout::Cyrillic;
    cyrillic.open(cyrillic_draft);
    for (std::size_t i = 0; i < DraftEditor::kMaxCharacters; ++i) {
        assert(cyrillic.insert_key(0, 0));
    }
    assert(cyrillic.character_count() == DraftEditor::kMaxCharacters);
    assert(cyrillic.text().size() == DraftEditor::kMaxCharacters * 2U);
    assert(!cyrillic.insert_key(0, 0));

    // Custom emoji remain atomic even when their ordinary alt is a
    // multi-codepoint sequence. Edits before the entity move its UTF-16
    // range; caret movement cannot enter it; backspace removes it whole.
    DraftEditor custom;
    custom.open();
    assert(custom.insert("A"));
    assert(custom.insert_custom_emoji("❤️", 7001));
    assert(custom.insert("Z"));
    assert(custom.text() == "A❤️Z");
    assert(custom.entities().size() == 1);
    const DraftEntity expected_custom{1, 2, 7001, "❤️"};
    assert(custom.entities().front() == expected_custom);
    assert(custom.move_cursor(-1));  // before Z, after the custom emoji
    assert(custom.cursor() == 3);
    assert(custom.move_cursor(-1));  // skips the VS16 interior
    assert(custom.cursor() == 1);
    assert(custom.insert_space());
    assert(custom.entities().front().offset == 2);
    assert(custom.move_cursor(1));  // skips directly to entity end
    assert(custom.cursor() == 4);
    assert(custom.backspace());
    assert(custom.text() == "A Z");
    assert(custom.cursor() == 2);
    assert(custom.entities().empty());
    assert(DraftEditor::valid_state(custom.snapshot()));
    assert(!custom.insert_custom_emoji("", 7002));
    assert(!custom.insert_custom_emoji("🔥", 0));
}

void test_draft_store() {
    using tg3ds::ui::DraftMap;
    using tg3ds::ui::DraftState;
    using tg3ds::ui::KeyboardLayout;

    DraftMap drafts;
    DraftState first;
    first.text = "Встречаемся у гавани";
    first.cursor = 5;
    first.layout = KeyboardLayout::Cyrillic;
    first.reply_to_message_id = 12345;
    DraftState second;
    second.text = "ok";
    second.cursor = 2;
    second.layout = KeyboardLayout::Latin;
    DraftState empty;  // never persisted
    drafts[42] = first;
    drafts[-7] = second;
    drafts[9] = empty;

    const std::vector<std::uint8_t> data = tg3ds::ui::serialize_drafts(drafts);
    DraftMap parsed;
    assert(tg3ds::ui::parse_drafts(data, parsed));
    assert(parsed.size() == 2);
    assert(parsed[42].text == first.text);
    assert(parsed[42].cursor == 5);
    assert(parsed[42].layout == KeyboardLayout::Cyrillic);
    assert(parsed[42].reply_to_message_id == 12345);
    assert(parsed[-7].text == "ok");
    assert(parsed[-7].layout == KeyboardLayout::Latin);
    assert(parsed.count(9) == 0);

    DraftMap emoji_draft;
    DraftState emoji;
    emoji.text = "go 🔥";
    emoji.cursor = 4;
    emoji.layout = KeyboardLayout::Emoji;
    emoji.entities.push_back({3, 2, 17001, "🔥"});
    emoji_draft[17] = emoji;
    const std::vector<std::uint8_t> emoji_data =
        tg3ds::ui::serialize_drafts(emoji_draft);
    DraftMap parsed_emoji;
    assert(tg3ds::ui::parse_drafts(emoji_data, parsed_emoji));
    assert(parsed_emoji[17].layout == KeyboardLayout::Emoji);
    assert(parsed_emoji[17].text == emoji.text);
    assert(parsed_emoji[17].entities == emoji.entities);

    // Version 1 had no entity count. A pre-custom-emoji draft remains
    // readable and is promoted with an empty entity vector.
    // Encode the old format independently of the current writer.
    std::vector<std::uint8_t> legacy = {'T','G','3','D','S','D','R','1'};
    append_le(legacy, std::uint32_t{1});
    append_le(legacy, std::uint32_t{1});
    append_le(legacy, std::int64_t{99});
    append_le(legacy, std::uint32_t{2});
    append_le(legacy, std::uint32_t{0});
    append_le(legacy, std::uint32_t{2});
    legacy.push_back('o'); legacy.push_back('k');
    std::uint32_t legacy_checksum = 0x811c9dc5U;
    for (const std::uint8_t byte : legacy) {
        legacy_checksum ^= byte;
        legacy_checksum *= 0x01000193U;
    }
    append_le(legacy, legacy_checksum);
    DraftMap parsed_legacy;
    assert(tg3ds::ui::parse_drafts(legacy, parsed_legacy));
    assert(parsed_legacy.size() == 1);
    assert(parsed_legacy[99].text == second.text);
    assert(parsed_legacy[99].entities.empty());
    assert(parsed_legacy[99].reply_to_message_id == 0);

    // Deterministic bytes regardless of hash-map insertion order.
    DraftMap reordered;
    reordered[-7] = second;
    reordered[42] = first;
    assert(tg3ds::ui::serialize_drafts(reordered) == data);

    // Truncation, a flipped byte, and a foreign magic are all rejected.
    const std::vector<std::uint8_t> truncated(data.begin(), data.end() - 3);
    assert(!tg3ds::ui::parse_drafts(truncated, parsed));
    assert(parsed.empty());
    std::vector<std::uint8_t> flipped = data;
    flipped[20] ^= 0x01U;
    assert(!tg3ds::ui::parse_drafts(flipped, parsed));
    std::vector<std::uint8_t> foreign = data;
    foreign[0] = 'X';
    assert(!tg3ds::ui::parse_drafts(foreign, parsed));
    assert(!tg3ds::ui::parse_drafts({}, parsed));

    const std::string path = "/tmp/telegram-3ds-drafts-unit.tgs";
    std::remove(path.c_str());
    std::remove((path + ".previous").c_str());
    std::remove((path + ".tmp").c_str());
    DraftMap loaded;
    assert(tg3ds::ui::load_drafts(path, loaded));  // absent file is fine
    assert(loaded.empty());
    assert(tg3ds::ui::save_drafts(path, drafts));
    assert(tg3ds::ui::load_drafts(path, loaded));
    assert(loaded.size() == 2);
    assert(loaded[42].text == first.text);

    // An empty committed generation prevents recovery of stale sent drafts.
    DraftMap cleared;
    cleared[42] = empty;
    assert(tg3ds::ui::save_drafts(path, cleared));
    assert(tg3ds::ui::load_drafts(path, loaded));
    assert(loaded.empty());
    std::ifstream empty_generation(path, std::ios::binary);
    assert(empty_generation);
    std::remove(path.c_str());
    std::remove((path + ".previous").c_str());
}

void test_stereo_depth() {
    namespace stereo = tg3ds::ui::stereo;
    // Flat by default: no eye is being drawn, so nothing shifts.
    stereo::begin_eye(stereo::Eye::Mono, 1.0f, 0);
    stereo::begin_surface(true);
    stereo::set_layer(stereo::depth::kEffect);
    assert(stereo::shift() == 0.0f);
    assert(!stereo::suppressed());

    // The eyes move in opposite directions by half the parallax each, and the
    // screen surface never moves at all.
    stereo::begin_eye(stereo::Eye::Left, 1.0f, 0);
    stereo::begin_surface(true);
    stereo::set_layer(stereo::depth::kGlass);
    assert(stereo::shift() == 0.0f);
    stereo::set_layer(stereo::depth::kEffect);
    const float left = stereo::shift();
    stereo::begin_eye(stereo::Eye::Right, 1.0f, 0);
    stereo::begin_surface(true);
    stereo::set_layer(stereo::depth::kEffect);
    const float right = stereo::shift();
    assert(left > 0.0f && right < 0.0f);
    assert(std::fabs(left + right) < 0.0001f);
    // Total parallax stays inside what is comfortable on the 3DS panel.
    assert(std::fabs(left - right) < 10.0f);

    const auto span = [](float layer) {
        stereo::begin_eye(stereo::Eye::Left, 1.0f, 0);
        stereo::begin_surface(true);
        stereo::set_layer(layer);
        return stereo::shift();
    };
    // The interface recedes: every plane the interface uses is at or behind the
    // screen surface, deeper as its content gets further from what has focus.
    assert(span(stereo::depth::kBack) < span(stereo::depth::kDeep));
    assert(span(stereo::depth::kDeep) < span(stereo::depth::kNear));
    assert(span(stereo::depth::kNear) < span(stereo::depth::kGlass));
    assert(span(stereo::depth::kGlass) == 0.0f);
    // Exactly one thing comes forward, and it is the furthest from the rest.
    assert(span(stereo::depth::kEffect) > span(stereo::depth::kGlass));
    assert(stereo::depth::kEffect - stereo::depth::kGlass >
           stereo::depth::kGlass - stereo::depth::kBack);
    // Everything behind the glass stays inside a restful budget.
    assert(std::fabs(span(stereo::depth::kBack)) < 3.0f);
    // Out-of-range layers are clamped instead of producing eye-watering gaps.
    assert(span(50.0f) == span(stereo::depth::kMax));

    // A lower slider means less depth; a slider at zero is flat.
    stereo::begin_eye(stereo::Eye::Left, 0.5f, 0);
    stereo::begin_surface(true);
    stereo::set_layer(stereo::depth::kEffect);
    const float half = stereo::shift();
    assert(half > 0.0f && half < left);
    stereo::begin_eye(stereo::Eye::Left, 0.0f, 0);
    stereo::begin_surface(true);
    stereo::set_layer(stereo::depth::kEffect);
    assert(stereo::shift() == 0.0f);

    // The bottom screen is flat, and during the second eye pass its content is
    // skipped so it cannot leak onto the top target.
    stereo::begin_eye(stereo::Eye::Left, 1.0f, 0);
    stereo::begin_surface(false);
    stereo::set_layer(stereo::depth::kEffect);
    assert(stereo::shift() == 0.0f && !stereo::suppressed());
    stereo::begin_eye(stereo::Eye::Right, 1.0f, 0);
    stereo::begin_surface(false);
    assert(stereo::suppressed());
    stereo::begin_surface(true);
    assert(!stereo::suppressed());

    // Scopes restore the layer they found, including when nested.
    stereo::begin_eye(stereo::Eye::Left, 1.0f, 0);
    stereo::begin_surface(true);
    stereo::set_layer(stereo::depth::kNear);
    {
        const stereo::ScopedLayer detail(stereo::depth::kDeep);
        assert(stereo::current_layer() == stereo::depth::kDeep);
        {
            const stereo::ScopedLift lift(0.25f);
            assert(stereo::current_layer() == stereo::depth::kDeep + 0.25f);
        }
        assert(stereo::current_layer() == stereo::depth::kDeep);
    }
    assert(stereo::current_layer() == stereo::depth::kNear);

    // The breath has a rhythm: it rests, rises to a held top, falls back and
    // waits there. Each phase is where the design says it is.
    constexpr std::int64_t period = stereo::kBreathPeriodUs;
    const auto at = [](float fraction) {
        return stereo::breathing_layer(static_cast<std::int64_t>(period * fraction));
    };
    const float rest = at(0.95f), top = at(0.32f);
    assert(std::fabs(rest - stereo::depth::kEffect) < 0.001f);
    assert(std::fabs(top - (stereo::depth::kEffect + stereo::kBreathDepth)) < 0.001f);
    assert(at(0.0f) < at(0.1f) && at(0.1f) < at(0.2f) && at(0.2f) < top);   // inhale
    assert(at(0.45f) > at(0.6f) && at(0.6f) > at(0.72f));                   // exhale
    assert(std::fabs(at(0.80f) - rest) < 0.001f);                          // rest holds
    assert(std::fabs(at(0.30f) - top) < 0.001f);                           // top is held
    // Scale carries the same rhythm and stays subtle.
    assert(std::fabs(stereo::breathing_scale(static_cast<std::int64_t>(period * 0.95f)) - 1.0f) <
           0.001f);
    assert(stereo::breathing_scale(static_cast<std::int64_t>(period * 0.32f)) >
           1.0f + stereo::kBreathScale - 0.001f);
    assert(stereo::kBreathScale < 0.05f);

    // Rhythm, not flicker: no frame at 60 Hz may move it enough to read as a
    // step, and one period later the phase repeats exactly.
    float widest = 0.0f;
    for (std::int64_t us = 0; us < period; us += 16667) {
        widest = std::max(widest, std::fabs(stereo::breathing_layer(us + 16667) -
                                            stereo::breathing_layer(us)));
    }
    assert(widest > 0.0f && widest < 0.02f);
    assert(std::fabs(stereo::breathing_layer(0) - stereo::breathing_layer(period)) < 0.001f);
    assert(period >= 3000000 && period <= 6000000);
    stereo::begin_eye(stereo::Eye::Mono, 0.0f, 0);
    std::cout << "stereoscopic depth: four planes behind the glass, one effect in "
                 "front, eye parallax, suppression, scopes and breath rhythm verified\n";
}

void test_preferences_store() {
    using tg3ds::ui::TextSizePreference;
    using tg3ds::ui::ThemePreference;
    using tg3ds::ui::UiPreferences;

    UiPreferences original;
    original.theme = ThemePreference::Light;
    original.text_size = TextSizePreference::Large;
    original.notification_sound = true;
    original.notification_led = true;
    original.history_retention = 2;
    original.language = 0;
    original.depth_3d = false;
    const std::vector<std::uint8_t> data =
        tg3ds::ui::serialize_preferences(original);
    UiPreferences parsed;
    assert(tg3ds::ui::parse_preferences(data, parsed));
    assert(parsed.theme == ThemePreference::Light);
    assert(parsed.text_size == TextSizePreference::Large);
    assert(parsed.notification_sound);
    assert(parsed.notification_led);
    assert(parsed.history_retention == 2);
    assert(!parsed.depth_3d);

    // A file written before stereoscopic depth existed still loads, and the
    // setting it never stored keeps its default.
    std::vector<std::uint8_t> previous_version(data.begin(), data.end() - 8);
    previous_version[8] = 2;  // version
    const std::uint32_t sum = [&] {
        std::uint32_t hash = 0x811c9dc5U;
        for (const std::uint8_t byte : previous_version) { hash ^= byte; hash *= 0x01000193U; }
        return hash;
    }();
    for (unsigned index = 0; index < 4; ++index)
        previous_version.push_back(static_cast<std::uint8_t>(sum >> (index * 8)));
    UiPreferences upgraded;
    assert(tg3ds::ui::parse_preferences(previous_version, upgraded));
    assert(upgraded.text_size == TextSizePreference::Large);
    assert(upgraded.depth_3d);

    std::vector<std::uint8_t> damaged = data;
    damaged[12] ^= 0x01U;
    assert(!tg3ds::ui::parse_preferences(damaged, parsed));
    assert(parsed.theme == ThemePreference::Dark);
    assert(parsed.history_retention == 3);  // safe default is keep forever

    const std::string path = "/tmp/telegram-3ds-preferences-unit.tgs";
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
    assert(tg3ds::ui::save_preferences(path, original));
    UiPreferences loaded;
    assert(tg3ds::ui::load_preferences(path, loaded));
    assert(loaded.theme == ThemePreference::Light);
    assert(loaded.text_size == TextSizePreference::Large);
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
}

// The credentials file is typed by hand, often on a phone, so every shape it
// realistically arrives in has to land on its feet — and anything that does not
// has to be refused rather than half-applied. The parser is shared code so that
// this can be checked here instead of on a console.
void test_api_credentials_parsing() {
    namespace cc = tg3ds::client_config;
    const std::string kHash = "0123456789abcdef0123456789abcdef";

    const auto parse = [&](const std::string& text) {
        std::int32_t id = 0;
        std::string hash;
        cc::parse_credentials(text, id, hash);
        return std::make_pair(id, hash);
    };

    // The plain form the template writes.
    auto got = parse("api_id=123456\napi_hash=" + kHash + "\n");
    assert(got.first == 123456);
    assert(got.second == kHash);

    // Order is free, spaces and a colon are tolerated, a trailing newline is
    // not required, and CRLF from a desktop editor must not glue itself to the
    // hash — that one would pass a length check and fail the handshake.
    got = parse("api_hash : " + kHash + "\r\napi_id : 42");
    assert(got.first == 42);
    assert(got.second == kHash);

    // A UTF-8 BOM in front of the first key, which Notepad adds unasked.
    // Split deliberately: "\xBF" followed by 'a' would be read as one hex
    // escape, which is a compile error rather than the byte intended.
    got = parse(std::string("\xEF\xBB\xBF") + "api_id=7\napi_hash=" + kHash);
    assert(got.first == 7);
    assert(got.second == kHash);

    // Comments, blank lines and quotes around the value.
    got = parse("# mine\n; also a comment\n\napi_id=\"9\"\napi_hash='" +
                kHash + "'\n");
    assert(got.first == 9);
    assert(got.second == kHash);

    // The template as shipped: keys present, values empty. Nothing is taken,
    // and this must read as "not set up yet" rather than as a broken file.
    got = parse("# instructions\napi_id=\napi_hash=\n");
    assert(got.first == 0);
    assert(got.second.empty());

    // A non-numeric id leaves the id alone instead of throwing out of startup.
    got = parse("api_id=abc\napi_hash=" + kHash);
    assert(got.first == 0);
    assert(got.second == kHash);

    // Nothing usable at all.
    got = parse("hello\nworld\n");
    assert(got.first == 0);
    assert(got.second.empty());

    // Installation refuses every malformed pair, and refusing leaves the
    // compile-time constants in place — which is what makes a bad file behave
    // exactly like a missing one.
    assert(!cc::set_runtime_credentials(0, kHash));
    assert(!cc::set_runtime_credentials(-1, kHash));
    assert(!cc::set_runtime_credentials(1, ""));
    assert(!cc::set_runtime_credentials(1, kHash.substr(0, 31)));
    assert(!cc::set_runtime_credentials(1, kHash + "0"));
    // 32 characters, but not hex: a real api_hash never looks like this, and
    // catching it here turns a mysterious auth failure into a clear refusal.
    assert(!cc::set_runtime_credentials(1, std::string(32, 'z')));
    assert(cc::api_id() == cc::kApiId);
    assert(!cc::credentials_configured());

    // A good pair is taken, and reaches every caller through the accessors.
    assert(cc::set_runtime_credentials(555, kHash));
    assert(cc::api_id() == 555);
    assert(std::string(cc::api_hash()) == kHash);
    assert(cc::credentials_configured());

    // Left as it was found: this binary also drives AppController, and a
    // lingering override would give those tests credentials they must not have.
    cc::clear_runtime_credentials();
    assert(cc::api_id() == cc::kApiId);
    assert(!cc::credentials_configured());
}

void test_login_qr_encoder() {
    const std::string url =
        "tg://login?token=AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
    tg3ds::ui::QrCode qr;
    std::string error;
    assert(tg3ds::ui::encode_login_qr(url, qr, error));
    assert(error.empty());
    assert(qr.dark(0, 0));
    assert(qr.dark(6, 6));
    assert(qr.dark(40, 0));
    assert(!qr.dark(-1, 0));

    // Independent reference: Python qrcode, Version 6, ECC M, mask 0,
    // byte-mode input. This catches placement, format and Reed-Solomon drift.
    std::uint64_t hash = 1469598103934665603ULL;
    for (const std::uint8_t module : qr.modules) {
        hash ^= module;
        hash *= 1099511628211ULL;
    }
    assert(hash == 0x2d515eaf92dd56a1ULL);

    tg3ds::ui::QrCode generic;
    assert(tg3ds::ui::encode_qr_payload("https://example.com", generic,
                                         error));
    assert(generic.dark(0, 0));

    std::string oversized(107, 'x');
    assert(!tg3ds::ui::encode_login_qr(oversized, qr, error));
    assert(!error.empty());
}

void test_dialog_cache() {
    using tg3ds::app::cache::DialogCacheSnapshot;
    using tg3ds::mtproto::ApiMediaKind;
    using tg3ds::mtproto::ApiPeerKind;

    DialogCacheSnapshot original;
    tg3ds::mtproto::ApiContact contact;
    contact.peer = {tg3ds::mtproto::ApiPeerKind::User, 123, -456};
    contact.title = "Ada Lovelace";
    contact.mutual = true;
    contact.from_dialogs = true;
    contact.photo.known=true;contact.photo.id=987;contact.photo.dc_id=4;
    contact.photo.preview=std::make_shared<const std::vector<std::uint8_t>>(std::initializer_list<std::uint8_t>{1,2,3});
    original.contacts.push_back(contact);
    tg3ds::mtproto::ApiContact channel;
    channel.peer = {tg3ds::mtproto::ApiPeerKind::Channel, 999, 888};
    channel.title = "Release notes";
    channel.from_dialogs = true;
    channel.writable = false;
    channel.broadcast = true;
    original.contacts.push_back(channel);
    original.recent_dialog_peers = {contact.peer, channel.peer};
    original.recent_dialog_user_ids = {123};
    original.top_peer_user_ids = {123};
    original.histories.resize(3);
    original.history_loaded = {true, true, false};
    original.history_complete = {false, true, false};
    original.unread_counts = {0, 2, 4};
    original.dialog_previews.resize(3);
    original.has_update_state = true;
    original.update_state = {120, 3, 1700000001, 9, 6};
    original.channel_update_states = {{999, 321}, {1001, 44}};
    original.read_inbox_max_ids = {11, 73, 19};
    original.server_read_inbox_max_ids = {11, 70, 19};
    original.read_outbox_max_ids = {9, 68, 17};

    tg3ds::mtproto::ApiMessage message;
    message.id = 77;
    message.timestamp = 1700000000;
    message.outgoing = true;
    message.media_unread = true;
    message.pinned = true;
    message.no_forwards = true;
    message.forwarded = true;
    message.reactions = {
        {tg3ds::mtproto::ApiReactionKind::Emoji,
         std::string("\xF0\x9F\x91\x8D", 4), 0, 7, true},
        {tg3ds::mtproto::ApiReactionKind::CustomEmoji, "", -765, 2, false},
        {tg3ds::mtproto::ApiReactionKind::Paid, "", 0, 1, false},
    };
    message.entities = {
        {tg3ds::mtproto::ApiTextEntityKind::TextUrl, 0, 7,
         "https://example.com", 0},
        {tg3ds::mtproto::ApiTextEntityKind::CustomEmoji, 1, 1, "", 765},
    };
    message.peer = {tg3ds::mtproto::ApiPeerType::User, 123};
    message.sender = message.peer;
    message.sender_title = "Ada Lovelace";
    message.media = "Photo";
    message.text = "caption";
    message.reply_to_message_id = 76;
    message.media_info.kind = ApiMediaKind::Photo;
    message.media_info.id = 9001;
    message.media_info.access_hash = -9002;
    message.media_info.dc_id = 2;
    message.media_info.size = 42000;
    message.media_info.width = 320;
    message.media_info.height = 240;
    message.media_info.full_size_type = "x";
    message.media_info.thumbnail_type = "m";
    message.media_info.file_reference = {1, 2, 3, 4};
    message.media_info.thumbnail = {0xff, 0xd8, 0xff, 0xd9};
    original.histories[1].push_back(message);
    original.dialog_previews[1] = message;

    const std::string path = "/tmp/telegram-3ds-dialog-cache-unit.tgs";
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
    std::remove((path + ".bak").c_str());
    std::remove((path + ".bak.tmp").c_str());
    std::remove((path + ".recover.tmp").c_str());
    std::string error;
    assert(tg3ds::app::cache::save_dialog_cache(path, 42, original, error));

    DialogCacheSnapshot restored;
    assert(tg3ds::app::cache::load_dialog_cache(path, 42, restored, error));
    assert(restored.contacts.size() == 2);
    assert(restored.contacts[0].title == "Ada Lovelace");
    assert(restored.contacts[0].photo.known && restored.contacts[0].photo.id==987 && restored.contacts[0].photo.dc_id==4);
    assert(restored.contacts[0].photo.preview && *restored.contacts[0].photo.preview==*contact.photo.preview);
    assert(restored.contacts[1].peer.kind ==
           tg3ds::mtproto::ApiPeerKind::Channel);
    assert(!restored.contacts[1].writable);
    assert(restored.contacts[1].broadcast);
    assert(restored.recent_dialog_peers.size() == 2);
    assert(restored.recent_dialog_peers[1].kind ==
           tg3ds::mtproto::ApiPeerKind::Channel);
    assert(restored.histories.size() == 3);
    assert(restored.history_loaded[1]);
    assert(restored.history_complete[1]);
    assert(restored.unread_counts[1] == 2);
    assert(restored.histories[1][0].media_info.kind == ApiMediaKind::Photo);
    assert(restored.histories[1][0].media_info.file_reference ==
           message.media_info.file_reference);
    assert(restored.histories[1][0].media_info.full_size_type == "x");
    assert(restored.histories[1][0].media_info.thumbnail ==
           message.media_info.thumbnail);
    assert(restored.histories[1][0].sender_title == "Ada Lovelace");
    assert(restored.histories[1][0].media_unread);
    assert(restored.histories[1][0].pinned);
    assert(restored.histories[1][0].no_forwards);
    assert(restored.histories[1][0].forwarded);
    assert(restored.histories[1][0].reactions.size() == 3);
    assert(restored.histories[1][0].reactions[0].chosen);
    assert(restored.histories[1][0].reactions[0].count == 7);
    assert(restored.histories[1][0].reactions[1].custom_emoji_id == -765);
    assert(restored.histories[1][0].reactions[2].kind ==
           tg3ds::mtproto::ApiReactionKind::Paid);
    assert(restored.histories[1][0].entities.size() == 2);
    assert(restored.histories[1][0].entities[0].kind ==
           tg3ds::mtproto::ApiTextEntityKind::TextUrl);
    assert(restored.histories[1][0].entities[0].data ==
           "https://example.com");
    assert(restored.histories[1][0].entities[1].related_id == 765);
    assert(restored.histories[1][0].reply_to_message_id == 76);
    assert(restored.dialog_previews[1].text == "caption");
    assert(restored.dialog_previews[1].no_forwards);
    assert(restored.dialog_previews[1].forwarded);
    assert(restored.dialog_previews[1].reactions.size() == 3);
    assert(restored.dialog_previews[1].entities.size() == 2);
    assert(restored.dialog_previews[1].reply_to_message_id == 76);
    assert(restored.has_update_state);
    assert(restored.update_state.pts == 120);
    assert(restored.update_state.qts == 3);
    assert(restored.update_state.date == 1700000001);
    assert(restored.update_state.seq == 9);
    assert(restored.update_state.unread_count == 6);
    assert(restored.channel_update_states.size() == 2);
    assert(restored.channel_update_states[0].channel_id == 999);
    assert(restored.channel_update_states[0].pts == 321);
    assert(restored.channel_update_states[1].channel_id == 1001);
    assert(restored.channel_update_states[1].pts == 44);
    assert(restored.read_inbox_max_ids == original.read_inbox_max_ids);
    assert(restored.server_read_inbox_max_ids ==
           original.server_read_inbox_max_ids);
    assert(restored.read_outbox_max_ids == original.read_outbox_max_ids);

    DialogCacheSnapshot newer = original;
    newer.unread_counts[1] = 7;
    newer.update_state.pts = 121;
    assert(tg3ds::app::cache::save_dialog_cache(path, 42, newer, error));

    const auto damage_generation = [](const std::string& generation) {
        std::vector<std::uint8_t> damaged;
        {
            std::ifstream input(generation, std::ios::binary);
            damaged.assign(std::istreambuf_iterator<char>(input),
                           std::istreambuf_iterator<char>());
        }
        assert(!damaged.empty());
        damaged[damaged.size() / 2] ^= 0x01U;
        std::ofstream output(generation,
                             std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(damaged.data()),
                     static_cast<std::streamsize>(damaged.size()));
    };
    damage_generation(path);
    restored = {};
    assert(tg3ds::app::cache::load_dialog_cache(path, 42, restored, error));
    // The previous complete generation is restored rather than presenting an
    // empty inbox or accepting the newer generation's cursor without data.
    assert(restored.unread_counts[1] == 2);
    assert(restored.update_state.pts == 120);

    damage_generation(path);
    damage_generation(path + ".bak");
    restored = {};
    assert(!tg3ds::app::cache::load_dialog_cache(path, 42, restored, error));
    assert(restored.histories.empty());
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
    std::remove((path + ".bak").c_str());
    std::remove((path + ".bak.tmp").c_str());
    std::remove((path + ".recover.tmp").c_str());

    // A v1 cache from the previous build remains readable and is promoted to
    // the generic peer ordering in memory instead of forcing a cold sync.
    std::vector<std::uint8_t> legacy{
        'T', 'G', '3', 'D', 'S', 'D', 'C', '1'};
    const auto append_cache_string = [](std::vector<std::uint8_t>& out,
                                        const std::string& value) {
        append_le(out, static_cast<std::uint32_t>(value.size()));
        out.insert(out.end(), value.begin(), value.end());
    };
    const auto append_empty_v1_message = [&](std::vector<std::uint8_t>& out) {
        append_le(out, std::int32_t{0});   // id
        append_le(out, std::int32_t{0});   // timestamp
        append_le(out, std::uint32_t{0});  // flags
        append_le(out, std::uint32_t{0});  // peer kind: None
        append_le(out, std::int64_t{0});
        append_le(out, std::uint32_t{0});  // sender kind: None
        append_le(out, std::int64_t{0});
        append_cache_string(out, "");      // media label
        append_cache_string(out, "");      // text
        append_le(out, std::uint32_t{0});  // media kind
        append_le(out, std::int64_t{0});   // media id
        append_le(out, std::int64_t{0});   // access hash
        append_le(out, std::int32_t{0});   // dc
        append_le(out, std::int64_t{0});   // size
        append_le(out, std::int32_t{0});   // width
        append_le(out, std::int32_t{0});   // height
        append_le(out, std::int32_t{0});   // duration
        append_cache_string(out, "");      // mime
        append_cache_string(out, "");      // filename
        append_cache_string(out, "");      // sticker alt
        append_cache_string(out, "");      // thumbnail type
        append_le(out, std::int32_t{0});
        append_le(out, std::int32_t{0});
        append_le(out, std::int32_t{0});
        append_le(out, std::uint32_t{0});  // waveform
        append_le(out, std::uint32_t{0});  // file reference
        append_le(out, std::uint32_t{0});  // thumbnail
    };
    append_le(legacy, std::uint32_t{1});
    append_le(legacy, std::int64_t{42});
    append_le(legacy, std::uint32_t{1});   // contacts
    append_le(legacy, std::uint32_t{1});   // ApiPeerKind::User
    append_le(legacy, std::int64_t{123});
    append_le(legacy, std::int64_t{-456});
    append_cache_string(legacy, "Ada Lovelace");
    append_le(legacy, std::uint32_t{2});   // from_dialogs
    append_le(legacy, std::uint32_t{1});   // recent users
    append_le(legacy, std::int64_t{123});
    append_le(legacy, std::uint32_t{0});   // top peers
    append_le(legacy, std::uint32_t{2});   // histories
    for (int history = 0; history < 2; ++history) {
        append_le(legacy, std::uint32_t{0});
        append_le(legacy, std::uint8_t{0});
        append_le(legacy, std::uint8_t{0});
        append_le(legacy, std::uint16_t{0});
        append_le(legacy, std::int32_t{0});
        append_empty_v1_message(legacy);
    }
    tg3ds::mtproto::Sha256Digest legacy_digest{};
    assert(tg3ds::mtproto::sha256_digest(
        legacy.data(), legacy.size(), legacy_digest));
    legacy.insert(legacy.end(), legacy_digest.begin(), legacy_digest.end());
    {
        std::ofstream legacy_file(path, std::ios::binary | std::ios::trunc);
        legacy_file.write(reinterpret_cast<const char*>(legacy.data()),
                          static_cast<std::streamsize>(legacy.size()));
    }
    restored = {};
    assert(tg3ds::app::cache::load_dialog_cache(path, 42, restored, error));
    assert(restored.contacts.size() == 1);
    assert(restored.recent_dialog_peers.size() == 1);
    assert(restored.recent_dialog_peers[0].kind == ApiPeerKind::User);
    assert(!restored.has_update_state);
    assert(restored.read_inbox_max_ids ==
           std::vector<std::int32_t>({0, 0}));
    assert(restored.server_read_inbox_max_ids ==
           std::vector<std::int32_t>({0, 0}));
    assert(restored.read_outbox_max_ids ==
           std::vector<std::int32_t>({0, 0}));
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

void test_outbox_store() {
    using tg3ds::MessageState;
    using tg3ds::app::outbox::Record;
    using tg3ds::mtproto::ApiPeerKind;

    Record original;
    original.active = true;
    original.account_id = 42;
    original.text = "five messages in a row";
    original.random_id = -900100200300;
    original.peer = {ApiPeerKind::User, 123, -456};
    original.state = MessageState::Unknown;
    original.error = "Delivery not confirmed after restart";
    original.after_id = 77;

    const std::vector<std::uint8_t> data =
        tg3ds::app::outbox::serialize(original);
    assert(!data.empty());
    Record parsed;
    std::string error;
    assert(tg3ds::app::outbox::parse(data, 42, parsed, error));
    assert(parsed.active);
    assert(parsed.account_id == 42);
    assert(parsed.text == original.text);
    assert(parsed.random_id == original.random_id);
    assert(parsed.peer.kind == ApiPeerKind::User);
    assert(parsed.peer.user_id == 123);
    assert(parsed.peer.access_hash == -456);
    assert(parsed.state == MessageState::Unknown);
    assert(parsed.error == original.error);
    assert(parsed.after_id == 77);

    // The outbox is account-bound and checksummed; neither a different login
    // nor a damaged SD record may yield a retryable message.
    parsed = {};
    assert(!tg3ds::app::outbox::parse(data, 43, parsed, error));
    assert(!parsed.active);
    std::vector<std::uint8_t> damaged = data;
    damaged[damaged.size() / 2] ^= 0x01U;
    assert(!tg3ds::app::outbox::parse(damaged, 42, parsed, error));
    assert(!parsed.active);

    const std::string path = "/tmp/telegram-3ds-outbox-unit.tgs";
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
    std::remove((path + ".bak").c_str());
    std::remove((path + ".bak.tmp").c_str());
    std::remove((path + ".recover.tmp").c_str());
    std::remove((path + ".corrupt").c_str());
    Record loaded;
    assert(tg3ds::app::outbox::load(path, 42, loaded, error));
    assert(!loaded.active);
    assert(tg3ds::app::outbox::save(path, original, error));
    assert(tg3ds::app::outbox::load(path, 42, loaded, error));
    assert(loaded.active && loaded.random_id == original.random_id);

    // A production queue reader migrates the previous single-record format.
    tg3ds::app::outbox::Records migrated;
    assert(tg3ds::app::outbox::load(path, 42, migrated, error));
    assert(migrated.size() == 1);
    assert(migrated.front().random_id == original.random_id);

    // The v7 queue keeps reply targets. The old single-record format rejects
    // them rather than silently sending a plain message after a restart.
    Record reply = original;
    reply.random_id = -900100200399;
    reply.reply_to_message_id = 76;
    assert(tg3ds::app::outbox::serialize(reply).empty());
    const std::vector<std::uint8_t> reply_data =
        tg3ds::app::outbox::serialize(tg3ds::app::outbox::Records{reply});
    assert(!reply_data.empty());
    tg3ds::app::outbox::Records parsed_replies;
    assert(tg3ds::app::outbox::parse(reply_data, 42, parsed_replies, error));
    assert(parsed_replies.size() == 1);
    assert(parsed_replies.front().reply_to_message_id == 76);
    reply.reply_to_message_id = -1;
    assert(tg3ds::app::outbox::serialize(
               tg3ds::app::outbox::Records{reply})
               .empty());

    // Custom emoji are part of the logical message, not a transient picker
    // decoration. The v10 queue retains their UTF-16 ranges and document ids;
    // the legacy single-record codec refuses to erase them silently.
    Record rich = original;
    rich.text = "go 🔥";
    rich.random_id = -900100200400;
    tg3ds::mtproto::ApiTextEntity rich_entity;
    rich_entity.kind = tg3ds::mtproto::ApiTextEntityKind::CustomEmoji;
    rich_entity.offset = 3;
    rich_entity.length = 2;
    rich_entity.data = "🔥";
    rich_entity.related_id = 7001;
    rich.entities.push_back(rich_entity);
    assert(tg3ds::app::outbox::serialize(rich).empty());
    const std::vector<std::uint8_t> rich_data =
        tg3ds::app::outbox::serialize(tg3ds::app::outbox::Records{rich});
    assert(!rich_data.empty());
    assert(rich_data[7] == 'C');
    tg3ds::app::outbox::Records parsed_rich;
    assert(tg3ds::app::outbox::parse(rich_data, 42, parsed_rich, error));
    assert(parsed_rich.size() == 1);
    assert(parsed_rich.front().entities.size() == 1);
    assert(parsed_rich.front().entities.front().offset == 3);
    assert(parsed_rich.front().entities.front().length == 2);
    assert(parsed_rich.front().entities.front().data == "🔥");
    assert(parsed_rich.front().entities.front().related_id == 7001);
    Record bad_rich = rich;
    bad_rich.entities.front().data = "❤️";
    assert(tg3ds::app::outbox::serialize(
               tg3ds::app::outbox::Records{bad_rich})
               .empty());

    // A valid v8 record has neither the entity count nor the topic route. It
    // remains readable and is promoted to v10 on the next persistence pass.
    std::vector<std::uint8_t> legacy_v8 =
        tg3ds::app::outbox::serialize(
            tg3ds::app::outbox::Records{original});
    assert(legacy_v8.size() > 8 + 4 + 8 + 4 + 4 + 32);
    legacy_v8[7] = '8';
    legacy_v8[8] = 8;
    legacy_v8[9] = legacy_v8[10] = legacy_v8[11] = 0;
    legacy_v8.resize(legacy_v8.size() - 32);
    // Everything the current format has that v8 did not, for a record with no
    // entities: the entity count (4), the topic route (4) and the forward's
    // drop_author (4). This number is the delta between v8 and *today's*
    // version, so it moves whenever a field is added.
    legacy_v8.erase(legacy_v8.end() - 12, legacy_v8.end());
    tg3ds::mtproto::Sha256Digest legacy_v8_digest{};
    assert(tg3ds::mtproto::sha256_digest(
        legacy_v8.data(), legacy_v8.size(), legacy_v8_digest));
    legacy_v8.insert(legacy_v8.end(), legacy_v8_digest.begin(),
                     legacy_v8_digest.end());
    tg3ds::app::outbox::Records parsed_v8;
    assert(tg3ds::app::outbox::parse(legacy_v8, 42, parsed_v8, error));
    assert(parsed_v8.size() == 1);
    assert(parsed_v8.front().text == original.text);
    assert(parsed_v8.front().entities.empty());

    // A media forward has no duplicate upload/text payload.  Its original
    // source and random_id must survive a restart together.
    Record forward = original;
    forward.text.clear();
    forward.random_id = -900100200401;
    forward.peer = {ApiPeerKind::Self, 0, 0};
    forward.is_forward = true;
    forward.forward_from_peer = {ApiPeerKind::User, 123, -456};
    forward.forward_message_id = 91;
    forward.forward_media_kind = tg3ds::mtproto::ApiMediaKind::Photo;
    const std::vector<std::uint8_t> forward_data =
        tg3ds::app::outbox::serialize(tg3ds::app::outbox::Records{forward});
    assert(!forward_data.empty());
    tg3ds::app::outbox::Records parsed_forwards;
    assert(tg3ds::app::outbox::parse(forward_data, 42, parsed_forwards,
                                     error));
    assert(parsed_forwards.size() == 1);
    assert(parsed_forwards.front().is_forward);
    assert(parsed_forwards.front().text.empty());
    assert(parsed_forwards.front().random_id == forward.random_id);
    assert(parsed_forwards.front().peer.kind == ApiPeerKind::Self);
    assert(parsed_forwards.front().forward_from_peer.kind ==
           ApiPeerKind::User);
    assert(parsed_forwards.front().forward_from_peer.user_id == 123);
    assert(parsed_forwards.front().forward_from_peer.access_hash == -456);
    assert(parsed_forwards.front().forward_message_id == 91);
    assert(parsed_forwards.front().forward_media_kind ==
           tg3ds::mtproto::ApiMediaKind::Photo);
    forward.forward_message_id = 0;
    assert(tg3ds::app::outbox::serialize(
               tg3ds::app::outbox::Records{forward})
               .empty());

    Record second = original;
    second.text = "second";
    second.random_id = -900100200301;
    second.state = MessageState::Queued;
    second.error.clear();
    second.after_id = 78;
    second.peer = {ApiPeerKind::Chat, 800, 0};
    Record third = second;
    third.text = "third";
    third.random_id = -900100200302;
    third.state = MessageState::Failed;
    third.error = "Telegram rejected the request";
    third.peer = {ApiPeerKind::Channel, 900, -901};
    tg3ds::app::outbox::Records queue{original, second, third};
    const std::vector<std::uint8_t> queue_data =
        tg3ds::app::outbox::serialize(queue);
    assert(!queue_data.empty());
    tg3ds::app::outbox::Records parsed_queue;
    assert(tg3ds::app::outbox::parse(queue_data, 42, parsed_queue, error));
    assert(parsed_queue.size() == 3);
    assert(parsed_queue[0].text == original.text);
    assert(parsed_queue[1].state == MessageState::Queued);
    assert(parsed_queue[1].peer.kind == ApiPeerKind::Chat);
    assert(parsed_queue[2].peer.kind == ApiPeerKind::Channel);
    assert(parsed_queue[2].error == third.error);
    assert(!tg3ds::app::outbox::parse(queue_data, 43, parsed_queue, error));
    assert(parsed_queue.empty());
    std::vector<std::uint8_t> damaged_queue = queue_data;
    damaged_queue[damaged_queue.size() / 2] ^= 0x01U;
    assert(!tg3ds::app::outbox::parse(
        damaged_queue, 42, parsed_queue, error));
    assert(parsed_queue.empty());

    tg3ds::app::outbox::Records duplicate{original, original};
    assert(tg3ds::app::outbox::serialize(duplicate).empty());
    assert(tg3ds::app::outbox::save(path, queue, error));
    tg3ds::app::outbox::Records loaded_queue;
    assert(tg3ds::app::outbox::load(path, 42, loaded_queue, error));
    assert(loaded_queue.size() == 3);
    assert(loaded_queue[2].random_id == third.random_id);

    Record photo = second;
    photo.text.clear();
    photo.random_id = -900100200303;
    photo.peer = {ApiPeerKind::Self, 0, 0};
    photo.media_kind = tg3ds::MediaKind::Photo;
    photo.local_path = "/tmp/outgoing-photo.bin";
    photo.file_name = "IMG_0001.JPG";
    photo.mime_type = "image/jpeg";
    photo.md5_checksum = "0123456789abcdef0123456789abcdef";
    photo.file_size = 200000;
    photo.file_id = 9911;
    photo.uploaded_parts = 1;
    photo.total_parts = 2;
    tg3ds::app::outbox::Records with_photo{original, photo};
    const std::vector<std::uint8_t> photo_data =
        tg3ds::app::outbox::serialize(with_photo);
    assert(!photo_data.empty());
    assert(tg3ds::app::outbox::parse(photo_data, 42, parsed_queue, error));
    assert(parsed_queue.size() == 2);
    assert(parsed_queue[1].media_kind == tg3ds::MediaKind::Photo);
    assert(parsed_queue[1].local_path == photo.local_path);
    assert(parsed_queue[1].file_name == photo.file_name);
    assert(parsed_queue[1].mime_type == "image/jpeg");
    assert(parsed_queue[1].md5_checksum == photo.md5_checksum);
    assert(parsed_queue[1].file_size == photo.file_size);
    assert(parsed_queue[1].file_id == photo.file_id);
    assert(parsed_queue[1].uploaded_parts == 1);
    assert(parsed_queue[1].total_parts == 2);
    Record captioned_photo = photo;
    captioned_photo.random_id = -900100200307;
    captioned_photo.text = "go 🔥";
    captioned_photo.entities.push_back(rich_entity);
    const std::vector<std::uint8_t> captioned_photo_data =
        tg3ds::app::outbox::serialize(
            tg3ds::app::outbox::Records{captioned_photo});
    assert(!captioned_photo_data.empty());
    assert(tg3ds::app::outbox::parse(captioned_photo_data, 42, parsed_queue,
                                     error));
    assert(parsed_queue.size() == 1);
    assert(parsed_queue.front().entities.size() == 1);
    assert(parsed_queue.front().entities.front().related_id == 7001);
    Record preparing = photo;
    preparing.random_id = -900100200304;
    preparing.state = MessageState::Queued;
    preparing.source_path = "/tmp/IMG_0001.JPG";
    preparing.md5_checksum.clear();
    preparing.uploaded_parts = 0;
    const std::vector<std::uint8_t> preparing_data =
        tg3ds::app::outbox::serialize(
            tg3ds::app::outbox::Records{preparing});
    assert(!preparing_data.empty());
    assert(tg3ds::app::outbox::parse(preparing_data, 42, parsed_queue,
                                     error));
    assert(parsed_queue.size() == 1);
    assert(parsed_queue.front().source_path == preparing.source_path);
    assert(parsed_queue.front().md5_checksum.empty());
    preparing.uploaded_parts = 1;
    assert(tg3ds::app::outbox::serialize(
               tg3ds::app::outbox::Records{preparing}).empty());
    photo.state = MessageState::Unknown;
    assert(tg3ds::app::outbox::serialize(
               tg3ds::app::outbox::Records{photo}).empty());
    photo.uploaded_parts = photo.total_parts;
    assert(!tg3ds::app::outbox::serialize(
                tg3ds::app::outbox::Records{photo}).empty());

    Record voice = second;
    voice.text.clear();
    voice.random_id = -900100200305;
    voice.peer = {ApiPeerKind::Self, 0, 0};
    voice.media_kind = tg3ds::MediaKind::Voice;
    voice.local_path = "/tmp/voice-305.ogg";
    voice.file_name = "voice-305.ogg";
    voice.mime_type = "audio/ogg";
    voice.md5_checksum = "fedcba9876543210fedcba9876543210";
    voice.file_size = 8192;
    voice.file_id = 9912;
    voice.uploaded_parts = 0;
    voice.total_parts = 1;
    voice.duration = 3;
    voice.waveform = tg3ds::app::voice_note::pack_waveform_5bit(
        std::vector<std::uint8_t>(100, 17));
    const std::vector<std::uint8_t> voice_data =
        tg3ds::app::outbox::serialize(
            tg3ds::app::outbox::Records{voice});
    assert(!voice_data.empty());
    assert(tg3ds::app::outbox::parse(voice_data, 42, parsed_queue, error));
    assert(parsed_queue.size() == 1);
    assert(parsed_queue.front().media_kind == tg3ds::MediaKind::Voice);
    assert(parsed_queue.front().duration == 3);
    assert(parsed_queue.front().waveform == voice.waveform);
    voice.waveform.clear();
    assert(tg3ds::app::outbox::serialize(
               tg3ds::app::outbox::Records{voice}).empty());

    // Stickers are remote document references, never fake local uploads. The
    // queue must keep the exact reference across a restart so a burst can be
    // retried without asking Telegram for the picker again.
    Record sticker = second;
    sticker.text.clear();
    sticker.random_id = -900100200306;
    sticker.peer = {ApiPeerKind::Self, 0, 0};
    sticker.media_kind = tg3ds::MediaKind::Sticker;
    sticker.remote_media.kind = tg3ds::mtproto::ApiMediaKind::Sticker;
    sticker.remote_media.id = 8181;
    sticker.remote_media.access_hash = -8182;
    sticker.remote_media.file_reference = {7, 8, 9, 10};
    sticker.remote_media.sticker_alt = "\xf0\x9f\x98\x80";
    const std::vector<std::uint8_t> sticker_data =
        tg3ds::app::outbox::serialize(
            tg3ds::app::outbox::Records{sticker});
    assert(!sticker_data.empty());
    assert(tg3ds::app::outbox::parse(sticker_data, 42, parsed_queue, error));
    assert(parsed_queue.size() == 1);
    assert(parsed_queue.front().media_kind == tg3ds::MediaKind::Sticker);
    assert(parsed_queue.front().remote_media.kind ==
           tg3ds::mtproto::ApiMediaKind::Sticker);
    assert(parsed_queue.front().remote_media.id == 8181);
    assert(parsed_queue.front().remote_media.access_hash == -8182);
    assert(parsed_queue.front().remote_media.file_reference ==
           sticker.remote_media.file_reference);
    assert(parsed_queue.front().remote_media.sticker_alt ==
           sticker.remote_media.sticker_alt);
    Record no_sticker_reference = sticker;
    no_sticker_reference.remote_media.file_reference.clear();
    assert(tg3ds::app::outbox::serialize(
               tg3ds::app::outbox::Records{no_sticker_reference})
               .empty());

    // Every replacement keeps one checksummed previous generation. A damaged
    // live file is preserved for diagnosis and repaired from that backup
    // before the records are returned to the controller.
    assert(tg3ds::app::outbox::save(path, queue, error));
    tg3ds::app::outbox::Records next_generation{second, third};
    assert(tg3ds::app::outbox::save(path, next_generation, error));
    {
        std::ofstream damaged_primary(path,
                                      std::ios::binary | std::ios::trunc);
        damaged_primary << "damaged live generation";
        assert(damaged_primary.good());
    }
    tg3ds::app::outbox::LoadStatus load_status =
        tg3ds::app::outbox::LoadStatus::Unrecoverable;
    loaded_queue.clear();
    assert(tg3ds::app::outbox::load(path, 42, loaded_queue, error,
                                    &load_status));
    assert(load_status == tg3ds::app::outbox::LoadStatus::Recovered);
    assert(loaded_queue.size() == queue.size());
    assert(loaded_queue.front().random_id == original.random_id);
    std::ifstream preserved_corrupt(path + ".corrupt", std::ios::binary);
    assert(preserved_corrupt.good());

    // If both generations are damaged, load fails closed and leaves both
    // files in place. A later send must not overwrite either one.
    assert(tg3ds::app::outbox::save(path, next_generation, error));
    {
        std::ofstream damaged_primary(path,
                                      std::ios::binary | std::ios::trunc);
        damaged_primary << "broken primary";
        assert(damaged_primary.good());
        std::ofstream damaged_backup(path + ".bak",
                                     std::ios::binary | std::ios::trunc);
        damaged_backup << "broken backup";
        assert(damaged_backup.good());
    }
    loaded_queue.clear();
    load_status = tg3ds::app::outbox::LoadStatus::Missing;
    assert(!tg3ds::app::outbox::load(path, 42, loaded_queue, error,
                                     &load_status));
    assert(load_status == tg3ds::app::outbox::LoadStatus::Unrecoverable);
    assert(loaded_queue.empty());
    std::ifstream kept_primary(path, std::ios::binary);
    std::ifstream kept_backup(path + ".bak", std::ios::binary);
    assert(kept_primary.good() && kept_backup.good());

    Record cleared;
    assert(tg3ds::app::outbox::save(path, cleared, error));
    assert(tg3ds::app::outbox::load(path, 42, loaded, error));
    assert(!loaded.active);
    std::ifstream missing(path, std::ios::binary);
    assert(!missing);
    std::ifstream missing_backup(path + ".bak", std::ios::binary);
    assert(!missing_backup);
    std::ifstream missing_corrupt(path + ".corrupt", std::ios::binary);
    assert(!missing_corrupt);
}

void test_forum_topic_outbox() {
    using tg3ds::MessageState;
    using tg3ds::app::outbox::Record;
    using tg3ds::app::outbox::Records;
    using tg3ds::mtproto::ApiPeerKind;

    Record topic;
    topic.active = true;
    topic.account_id = 42;
    topic.text = "topic payload";
    topic.random_id = -22001;
    topic.peer = {ApiPeerKind::Channel, 9200, -92000};
    topic.state = MessageState::Queued;
    topic.after_id = 202;
    topic.reply_to_message_id = 202;
    topic.topic_id = 22;

    Record general = topic;
    general.text = "general payload";
    general.random_id = -22002;
    general.reply_to_message_id = 0;
    general.topic_id = 1;

    const std::vector<std::uint8_t> encoded =
        tg3ds::app::outbox::serialize(Records{topic, general});
    assert(!encoded.empty());
    assert(encoded[7] == 'C');
    assert(encoded[8] == 12 && encoded[9] == 0 && encoded[10] == 0 &&
           encoded[11] == 0);
    Records parsed;
    std::string error;
    assert(tg3ds::app::outbox::parse(encoded, 42, parsed, error));
    assert(parsed.size() == 2);
    assert(parsed[0].topic_id == 22);
    assert(parsed[0].reply_to_message_id == 202);
    assert(parsed[1].topic_id == 1);

    const std::string path = "/tmp/telegram-3ds-topic-outbox-unit.tgs";
    for (const std::string& suffix :
         {std::string{}, std::string{".tmp"}, std::string{".bak"},
          std::string{".bak.tmp"}, std::string{".recover.tmp"},
          std::string{".replace-old"}, std::string{".corrupt"}}) {
        (void)std::remove((path + suffix).c_str());
    }
    assert(tg3ds::app::outbox::save(path, Records{topic, general}, error));
    Records loaded;
    assert(tg3ds::app::outbox::load(path, 42, loaded, error));
    assert(loaded.size() == 2);
    assert(loaded[0].topic_id == 22 && loaded[1].topic_id == 1);

    // A v9 queue had no topic field. It must remain readable as the ordinary
    // route instead of consuming four checksum bytes as a made-up topic id.
    Record legacy = topic;
    legacy.topic_id = 0;
    std::vector<std::uint8_t> legacy_v9 =
        tg3ds::app::outbox::serialize(Records{legacy});
    assert(legacy_v9.size() > 36);
    legacy_v9.resize(legacy_v9.size() - 32);
    // v9 is v8 plus the entities, so everything after them comes off: the
    // topic route (4) and the forward's drop_author (4). Another trailing
    // field means another four here.
    legacy_v9.erase(legacy_v9.end() - 8, legacy_v9.end());
    legacy_v9[7] = '9';
    legacy_v9[8] = 9;
    legacy_v9[9] = legacy_v9[10] = legacy_v9[11] = 0;
    tg3ds::mtproto::Sha256Digest digest{};
    assert(tg3ds::mtproto::sha256_digest(
        legacy_v9.data(), legacy_v9.size(), digest));
    legacy_v9.insert(legacy_v9.end(), digest.begin(), digest.end());
    Records migrated;
    assert(tg3ds::app::outbox::parse(legacy_v9, 42, migrated, error));
    assert(migrated.size() == 1);
    assert(migrated[0].topic_id == 0);
    assert(migrated[0].reply_to_message_id == 202);

    // A route is accepted only for a channel and cannot be silently erased by
    // the legacy single-record codec or attached to a forward.
    assert(tg3ds::app::outbox::serialize(topic).empty());
    Record wrong_peer = topic;
    wrong_peer.peer = {ApiPeerKind::User, 7, -70};
    assert(tg3ds::app::outbox::serialize(Records{wrong_peer}).empty());
    Record negative_topic = topic;
    negative_topic.topic_id = -1;
    assert(tg3ds::app::outbox::serialize(Records{negative_topic}).empty());
    Record forward = topic;
    forward.text.clear();
    forward.reply_to_message_id = 0;
    forward.is_forward = true;
    forward.forward_from_peer = {ApiPeerKind::User, 7, -70};
    forward.forward_message_id = 12;
    assert(tg3ds::app::outbox::serialize(Records{forward}).empty());

    tg3ds::app::outbox::Records empty;
    assert(tg3ds::app::outbox::save(path, empty, error));
}

void test_upload_files() {
    namespace upload = tg3ds::app::upload;
    const std::string source_path = "/tmp/telegram-3ds-upload-source.jpg";
    const std::string staged_path = "/tmp/telegram-3ds-upload-staged.bin";
    const std::string incremental_path =
        "/tmp/telegram-3ds-upload-incremental.bin";
    const std::string cancelled_path =
        "/tmp/telegram-3ds-upload-cancelled.bin";
    std::remove(source_path.c_str());
    std::remove(staged_path.c_str());
    std::remove((staged_path + ".part").c_str());
    std::remove(incremental_path.c_str());
    std::remove((incremental_path + ".part").c_str());
    std::remove(cancelled_path.c_str());
    std::remove((cancelled_path + ".part").c_str());
    const std::vector<std::uint8_t> source_bytes = {
        0xff, 0xd8, 0xff, 'a', 'b', 'c', 0xff, 0xd9};
    {
        std::ofstream output(source_path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(source_bytes.data()),
                     static_cast<std::streamsize>(source_bytes.size()));
        assert(output.good());
    }
    upload::SourceFile source;
    std::string error;
    assert(upload::inspect(source_path, source, error));
    assert(source.photo);
    assert(source.name == "telegram-3ds-upload-source.jpg");
    assert(source.mime_type == "image/jpeg");
    assert(source.size == 8);
    assert(upload::part_count(source.size) == 1);
    upload::StagingJob incremental;
    assert(!incremental.begin(source_path, incremental_path,
                              source.size + 1, true, error));
    assert(incremental.begin(source_path, incremental_path, source.size,
                             true, error));
    assert(incremental.active());
    assert(incremental.step(3, error) == upload::StageStep::InProgress);
    assert(incremental.copied_bytes() == 3);
    assert(std::ifstream(incremental_path, std::ios::binary).fail());
    assert(std::ifstream(incremental_path + ".part", std::ios::binary).good());
    assert(incremental.step(3, error) == upload::StageStep::InProgress);
    assert(incremental.step(16, error) == upload::StageStep::Complete);
    assert(!incremental.active());
    assert(incremental.copied_bytes() == source.size);
    assert(incremental.md5_digest() ==
           "813e38b764211de9872538f1b56fd7c0");
    upload::SourceFile incremental_file;
    assert(upload::inspect(incremental_path, incremental_file, error));
    assert(incremental_file.size == source.size);
    assert(std::ifstream(incremental_path + ".part", std::ios::binary).fail());

    upload::ChecksumJob verifier;
    assert(!verifier.begin(incremental_path, source.size + 1, error));
    assert(verifier.begin(incremental_path, source.size, error));
    assert(verifier.active());
    assert(verifier.step(3, error) == upload::StageStep::InProgress);
    assert(verifier.processed_bytes() == 3);
    assert(verifier.total_bytes() == source.size);
    assert(verifier.step(32, error) == upload::StageStep::Complete);
    assert(!verifier.active());
    assert(verifier.md5_digest() ==
           "813e38b764211de9872538f1b56fd7c0");

    // Size and mtime are only hints. A complete pass must notice replacement
    // bytes even when the staged object keeps exactly the same length.
    std::vector<std::uint8_t> replaced_bytes = source_bytes;
    replaced_bytes.back() ^= 0x01U;
    {
        std::ofstream output(incremental_path,
                             std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(replaced_bytes.data()),
                     static_cast<std::streamsize>(replaced_bytes.size()));
        assert(output.good());
    }
    assert(verifier.begin(incremental_path, source.size, error));
    assert(verifier.step(32, error) == upload::StageStep::Complete);
    assert(verifier.md5_digest() !=
           "813e38b764211de9872538f1b56fd7c0");

    assert(upload::stage(source_path, incremental_path, error));
    assert(verifier.begin(incremental_path, source.size, error));
    assert(verifier.step(3, error) == upload::StageStep::InProgress);
    {
        std::fstream output(incremental_path,
                            std::ios::binary | std::ios::in | std::ios::out);
        output.seekp(static_cast<std::streamoff>(source.size - 1));
        output.put(static_cast<char>(source_bytes.back() ^ 0x01U));
        output.flush();
        assert(output.good());
    }
    assert(verifier.step(32, error) == upload::StageStep::Complete);
    assert(verifier.md5_digest() !=
           "813e38b764211de9872538f1b56fd7c0");

    // Growth after begin() must fail at EOF instead of hashing only the old
    // prefix and treating it as the original upload.
    assert(upload::stage(source_path, incremental_path, error));
    assert(verifier.begin(incremental_path, source.size, error));
    assert(verifier.step(3, error) == upload::StageStep::InProgress);
    {
        std::ofstream output(incremental_path,
                             std::ios::binary | std::ios::app);
        output.put('x');
        assert(output.good());
    }
    assert(verifier.step(32, error) == upload::StageStep::Failed);
    assert(!verifier.active());
    assert(upload::stage(source_path, incremental_path, error));

    upload::StagingJob cancelled;
    assert(cancelled.begin(source_path, cancelled_path, source.size, true,
                           error));
    assert(cancelled.step(2, error) == upload::StageStep::InProgress);
    cancelled.cancel();
    assert(!cancelled.active());
    assert(std::ifstream(cancelled_path, std::ios::binary).fail());
    assert(std::ifstream(cancelled_path + ".part", std::ios::binary).fail());

    assert(upload::stage(source_path, staged_path, error));
    upload::SourceFile staged;
    assert(upload::inspect(staged_path, staged, error));
    assert(staged.size == source.size);
    std::vector<std::uint8_t> part;
    assert(upload::read_part(staged_path, 0, 5, part, error));
    assert(part == std::vector<std::uint8_t>({0xff, 0xd8, 0xff, 'a', 'b'}));
    assert(upload::read_part(staged_path, 5, 128, part, error));
    assert(part == std::vector<std::uint8_t>({'c', 0xff, 0xd9}));
    assert(!upload::read_part(staged_path, 8, 128, part, error));
    std::string digest;
    assert(upload::md5_hex(staged_path, digest, error));
    assert(digest == "813e38b764211de9872538f1b56fd7c0");
    std::remove(source_path.c_str());
    std::remove(staged_path.c_str());
    std::remove(incremental_path.c_str());
}

void test_voice_waveform() {
    using namespace tg3ds::app::voice_note;
    std::vector<std::uint8_t> samples;
    samples.reserve(kWaveformSamples);
    for (std::size_t index = 0; index < kWaveformSamples; ++index) {
        samples.push_back(static_cast<std::uint8_t>(index % 32U));
    }
    const std::vector<std::uint8_t> packed = pack_waveform_5bit(samples);
    assert(packed.size() == kMaximumPackedWaveformBytes);
    assert(unpack_waveform_5bit(packed) == samples);
    assert(pack_waveform_5bit({}).empty());
    assert(pack_waveform_5bit(std::vector<std::uint8_t>(101, 1)).empty());
    assert(unpack_waveform_5bit(
               std::vector<std::uint8_t>(kMaximumPackedWaveformBytes + 1, 0))
               .empty());

    std::vector<std::uint16_t> peaks(250, 1000);
    peaks[125] = 10000;
    const std::vector<std::uint8_t> normalized = normalize_waveform(peaks);
    assert(normalized.size() == kWaveformSamples);
    assert(*std::max_element(normalized.begin(), normalized.end()) == 31);
    assert(normalize_waveform({}).empty());
}

void append_tl_string(std::vector<std::uint8_t>& output,
                      const std::string& value) {
    assert(value.size() < 254);
    output.push_back(static_cast<std::uint8_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
    while (output.size() % 4 != 0) {
        output.push_back(0);
    }
}

std::string hex32(std::uint32_t value) {
    char buffer[11];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(value));
    return buffer;
}

struct RecordingVisitor : tg3ds::mtproto::TlVisitor {
    std::vector<std::string> events;

    bool begin_object(std::uint32_t constructor, std::size_t depth,
                      std::uint32_t parent, std::uint16_t field) override {
        events.push_back("begin " + hex32(constructor) + " d" +
                         std::to_string(depth) + " p" + hex32(parent) + " f" +
                         std::to_string(field));
        return true;
    }
    void end_object(std::uint32_t constructor, std::size_t) override {
        events.push_back("end " + hex32(constructor));
    }
    void on_integer(std::uint32_t constructor, std::uint16_t field,
                    std::int64_t value) override {
        events.push_back("int " + hex32(constructor) + " f" +
                         std::to_string(field) + " = " + std::to_string(value));
    }
    void on_string(std::uint32_t constructor, std::uint16_t field,
                   const std::string& value) override {
        events.push_back("str " + hex32(constructor) + " f" +
                         std::to_string(field) + " = " + value);
    }

    bool saw(const std::string& event) const {
        return std::find(events.begin(), events.end(), event) != events.end();
    }
};

void test_tl_walker() {
    namespace schema = tg3ds::mtproto::tl_schema;
    using tg3ds::mtproto::TlReader;

    // updateShortMessage with out=true and one bold entity.
    std::vector<std::uint8_t> update;
    append_le(update, schema::ctor::updateShortMessage);
    append_le(update, std::uint32_t{(1U << 1U) | (1U << 7U)});
    append_le(update, std::int32_t{5});            // id
    append_le(update, std::int64_t{777});          // user_id
    append_tl_string(update, "hi");                // message
    append_le(update, std::int32_t{10});           // pts
    append_le(update, std::int32_t{1});            // pts_count
    append_le(update, std::int32_t{1700000000});   // date
    append_le(update, std::uint32_t{0x1cb5c415U}); // entities vector
    append_le(update, std::int32_t{1});
    append_le(update, std::uint32_t{0xbd610bc9U}); // messageEntityBold
    append_le(update, std::int32_t{0});
    append_le(update, std::int32_t{2});

    {
        TlReader reader(update);
        RecordingVisitor visitor;
        std::string error;
        assert(tg3ds::mtproto::walk_object(reader, schema::type::Updates,
                                            &visitor, error));
        assert(error.empty());
        assert(reader.remaining() == 0);
        const std::string ctor = hex32(schema::ctor::updateShortMessage);
        assert(visitor.events.front() == "begin " + ctor + " d0 p0x00000000 f0");
        assert(visitor.saw("int " + ctor + " f" +
                           std::to_string(schema::field::updateShortMessage_flags) +
                           " = 130"));
        assert(visitor.saw("int " + ctor + " f1 = 1"));  // out:flags.1?true
        assert(visitor.saw("int " + ctor + " f" +
                           std::to_string(schema::field::updateShortMessage_id) +
                           " = 5"));
        assert(visitor.saw("int " + ctor + " f" +
                           std::to_string(schema::field::updateShortMessage_user_id) +
                           " = 777"));
        assert(visitor.saw("str " + ctor + " f" +
                           std::to_string(schema::field::updateShortMessage_message) +
                           " = hi"));
        assert(visitor.saw("int " + ctor + " f" +
                           std::to_string(schema::field::updateShortMessage_date) +
                           " = 1700000000"));
        assert(visitor.saw("begin 0xbd610bc9 d1 p" + ctor + " f" +
                           std::to_string(schema::field::updateShortMessage_id + 9)));
        assert(visitor.saw("int 0xbd610bc9 f1 = 2"));
        assert(visitor.events.back() == "end " + ctor);
    }

    // The same bytes are not a Message.
    {
        TlReader reader(update);
        std::string error;
        assert(!tg3ds::mtproto::walk_object(reader, schema::type::Message,
                                             nullptr, error));
        assert(error == "constructor does not match the expected type");
    }

    // Truncation and unknown constructors are reported, never guessed.
    {
        std::vector<std::uint8_t> truncated(update.begin(), update.end() - 6);
        TlReader reader(truncated);
        std::string error;
        assert(!tg3ds::mtproto::walk_object(reader, schema::kAnyType, nullptr,
                                             error));
        assert(!error.empty());

        std::vector<std::uint8_t> unknown = update;
        unknown[update.size() - 12] ^= 0xffU;  // corrupt the entity constructor
        TlReader unknown_reader(unknown);
        assert(!tg3ds::mtproto::walk_object(unknown_reader, schema::kAnyType,
                                             nullptr, error));
        assert(error.rfind("unknown constructor", 0) == 0);

        std::vector<std::uint8_t> huge = update;
        huge[update.size() - 16] = 0x7f;  // vector count far beyond the payload
        TlReader huge_reader(huge);
        assert(!tg3ds::mtproto::walk_object(huge_reader, schema::kAnyType,
                                             nullptr, error));
        assert(error == "vector count exceeds the payload");
    }

    // messageService with a pinned-message action and a user peer.
    std::vector<std::uint8_t> service;
    append_le(service, schema::ctor::messageService);
    append_le(service, std::uint32_t{0});
    append_le(service, std::int32_t{9});
    append_le(service, schema::ctor::peerUser);
    append_le(service, std::int64_t{42});
    append_le(service, std::int32_t{1700000001});
    append_le(service, schema::ctor::messageActionPinMessage);
    {
        TlReader reader(service);
        RecordingVisitor visitor;
        std::string error;
        assert(tg3ds::mtproto::walk_object(reader, schema::type::Message,
                                            &visitor, error));
        const std::string ctor = hex32(schema::ctor::messageService);
        assert(visitor.saw("begin " + hex32(schema::ctor::peerUser) + " d1 p" +
                           ctor + " f" +
                           std::to_string(schema::field::messageService_peer_id)));
        assert(visitor.saw("int " + hex32(schema::ctor::peerUser) + " f0 = 42"));
        assert(visitor.saw("begin " + hex32(schema::ctor::messageActionPinMessage) +
                           " d1 p" + ctor + " f" +
                           std::to_string(schema::field::messageService_action)));
        assert(reader.remaining() == 0);
    }

    // Vectors of objects walk element by element.
    std::vector<std::uint8_t> peers;
    append_le(peers, std::uint32_t{0x1cb5c415U});
    append_le(peers, std::int32_t{2});
    append_le(peers, schema::ctor::peerUser);
    append_le(peers, std::int64_t{1});
    append_le(peers, schema::ctor::peerChannel);
    append_le(peers, std::int64_t{2});
    {
        TlReader reader(peers);
        RecordingVisitor visitor;
        std::string error;
        assert(tg3ds::mtproto::walk_object_vector(reader, schema::type::Peer,
                                                   &visitor, error));
        assert(visitor.saw("int " + hex32(schema::ctor::peerChannel) + " f0 = 2"));
        assert(reader.remaining() == 0);
    }
}

void test_updates_parser() {
    namespace schema = tg3ds::mtproto::tl_schema;

    // updateShortMessage: an incoming private message with a reply target.
    std::vector<std::uint8_t> short_message;
    append_le(short_message, schema::ctor::updateShortMessage);
    append_le(short_message, std::uint32_t{1U << 3U});  // reply_to
    append_le(short_message, std::int32_t{501});
    append_le(short_message, std::int64_t{777});
    append_tl_string(short_message, "ping");
    append_le(short_message, std::int32_t{90});
    append_le(short_message, std::int32_t{1});
    append_le(short_message, std::int32_t{1700000100});
    append_le(short_message, schema::ctor::messageReplyHeader);
    append_le(short_message, std::uint32_t{1U << 4U});
    append_le(short_message, std::int32_t{499});
    tg3ds::mtproto::UpdatesResult parsed;
    std::string error;
    assert(tg3ds::mtproto::parse_updates(short_message, parsed, error));
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind == tg3ds::mtproto::ApiUpdateKind::NewMessage);
    assert(parsed.updates[0].message.id == 501);
    assert(parsed.updates[0].message.text == "ping");
    assert(!parsed.updates[0].message.outgoing);
    assert(parsed.updates[0].message.peer.type == tg3ds::mtproto::ApiPeerType::User);
    assert(parsed.updates[0].message.peer.id == 777);
    assert(parsed.updates[0].message.sender.id == 777);
    assert(parsed.updates[0].message.reply_to_message_id == 499);
    assert(parsed.updates[0].pts == 90);

    // Basic-group pushes use a distinct top-level Updates constructor. They
    // must materialize as chat messages rather than silently advancing past
    // the group event.
    std::vector<std::uint8_t> short_chat_message;
    append_le(short_chat_message, schema::ctor::updateShortChatMessage);
    append_le(short_chat_message, std::uint32_t{0});
    append_le(short_chat_message, std::int32_t{502});
    append_le(short_chat_message, std::int64_t{778});
    append_le(short_chat_message, std::int64_t{55});
    append_tl_string(short_chat_message, "group ping");
    append_le(short_chat_message, std::int32_t{91});
    append_le(short_chat_message, std::int32_t{1});
    append_le(short_chat_message, std::int32_t{1700000120});
    assert(tg3ds::mtproto::parse_updates(short_chat_message, parsed, error));
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::NewMessage);
    assert(parsed.updates[0].message.id == 502);
    assert(parsed.updates[0].message.text == "group ping");
    assert(parsed.updates[0].message.peer.type ==
           tg3ds::mtproto::ApiPeerType::Chat);
    assert(parsed.updates[0].message.peer.id == 55);
    assert(parsed.updates[0].message.sender.type ==
           tg3ds::mtproto::ApiPeerType::User);
    assert(parsed.updates[0].message.sender.id == 778);
    assert(parsed.updates[0].pts == 91);
    assert(parsed.updates[0].pts_count == 1);

    // Consuming attached media is a stateful update. It must carry its ids so
    // the controller can update the durable message projection before pts.
    std::vector<std::uint8_t> unread_contents;
    append_le(unread_contents, schema::ctor::updateShort);
    append_le(unread_contents, schema::ctor::updateReadMessagesContents);
    append_le(unread_contents, std::uint32_t{0});
    append_le(unread_contents, std::uint32_t{0x1cb5c415U});
    append_le(unread_contents, std::int32_t{1});
    append_le(unread_contents, std::int32_t{502});
    append_le(unread_contents, std::int32_t{92});
    append_le(unread_contents, std::int32_t{1});
    append_le(unread_contents, std::int32_t{1700000130});
    assert(tg3ds::mtproto::parse_updates(unread_contents, parsed, error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::ReadMessageContents);
    assert((parsed.updates[0].message_ids ==
            std::vector<std::int32_t>{502}));
    assert(parsed.updates[0].pts == 92);
    assert(parsed.updates[0].pts_count == 1);

    // Pin state is equally part of the cursor ledger, for both account and
    // independent channel id namespaces.
    std::vector<std::uint8_t> pinned_messages;
    append_le(pinned_messages, schema::ctor::updateShort);
    append_le(pinned_messages, schema::ctor::updatePinnedMessages);
    append_le(pinned_messages, std::uint32_t{1});  // pinned
    append_le(pinned_messages, schema::ctor::peerUser);
    append_le(pinned_messages, std::int64_t{777});
    append_le(pinned_messages, std::uint32_t{0x1cb5c415U});
    append_le(pinned_messages, std::int32_t{2});
    append_le(pinned_messages, std::int32_t{501});
    append_le(pinned_messages, std::int32_t{502});
    append_le(pinned_messages, std::int32_t{93});
    append_le(pinned_messages, std::int32_t{1});
    append_le(pinned_messages, std::int32_t{1700000140});
    assert(tg3ds::mtproto::parse_updates(pinned_messages, parsed, error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::PinnedMessages);
    assert(parsed.updates[0].pinned);
    assert(parsed.updates[0].peer.type ==
           tg3ds::mtproto::ApiPeerType::User);
    assert(parsed.updates[0].peer.id == 777);
    assert((parsed.updates[0].message_ids ==
            std::vector<std::int32_t>{501, 502}));

    std::vector<std::uint8_t> unpinned_channel;
    append_le(unpinned_channel, schema::ctor::updateShort);
    append_le(unpinned_channel,
              schema::ctor::updatePinnedChannelMessages);
    append_le(unpinned_channel, std::uint32_t{0});  // unpinned
    append_le(unpinned_channel, std::int64_t{7001});
    append_le(unpinned_channel, std::uint32_t{0x1cb5c415U});
    append_le(unpinned_channel, std::int32_t{1});
    append_le(unpinned_channel, std::int32_t{880});
    append_le(unpinned_channel, std::int32_t{44});
    append_le(unpinned_channel, std::int32_t{1});
    append_le(unpinned_channel, std::int32_t{1700000145});
    assert(tg3ds::mtproto::parse_updates(unpinned_channel, parsed, error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::PinnedMessages);
    assert(parsed.updates[0].channel_scoped);
    assert(parsed.updates[0].channel_id == 7001);
    assert(!parsed.updates[0].pinned);
    assert((parsed.updates[0].message_ids ==
            std::vector<std::int32_t>{880}));

    std::vector<std::uint8_t> folders;
    append_le(folders, schema::ctor::updateShort);
    append_le(folders, schema::ctor::updateFolderPeers);
    append_le(folders, std::uint32_t{0x1cb5c415U});
    append_le(folders, std::int32_t{2});
    append_le(folders, schema::ctor::folderPeer);
    append_le(folders, schema::ctor::peerUser);
    append_le(folders, std::int64_t{777});
    append_le(folders, std::int32_t{1});
    append_le(folders, schema::ctor::folderPeer);
    append_le(folders, schema::ctor::peerChannel);
    append_le(folders, std::int64_t{7001});
    append_le(folders, std::int32_t{0});
    append_le(folders, std::int32_t{94});
    append_le(folders, std::int32_t{1});
    append_le(folders, std::int32_t{1700000148});
    assert(tg3ds::mtproto::parse_updates(folders, parsed, error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::FolderPeers);
    assert(parsed.updates[0].folder_peers.size() == 2);
    assert(parsed.updates[0].folder_peers[0].peer.type ==
           tg3ds::mtproto::ApiPeerType::User);
    assert(parsed.updates[0].folder_peers[0].peer.id == 777);
    assert(parsed.updates[0].folder_peers[0].folder_id == 1);
    assert(parsed.updates[0].folder_peers[1].peer.type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert(parsed.updates[0].folder_peers[1].folder_id == 0);
    assert(parsed.updates[0].pts == 94);

    std::vector<std::uint8_t> channel_web_page;
    append_le(channel_web_page, schema::ctor::updateShort);
    append_le(channel_web_page, schema::ctor::updateChannelWebPage);
    append_le(channel_web_page, std::int64_t{7001});
    append_le(channel_web_page, std::uint32_t{0x211a1788U});
    append_le(channel_web_page, std::uint32_t{0});
    append_le(channel_web_page, std::int64_t{12345});
    append_le(channel_web_page, std::int32_t{45});
    append_le(channel_web_page, std::int32_t{1});
    append_le(channel_web_page, std::int32_t{1700000149});
    assert(tg3ds::mtproto::parse_updates(channel_web_page, parsed, error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::WebPage);
    assert(parsed.updates[0].channel_scoped);
    assert(parsed.updates[0].channel_id == 7001);
    assert(parsed.updates[0].pts == 45);

    std::vector<std::uint8_t> read_channel_contents;
    append_le(read_channel_contents, schema::ctor::updateShort);
    append_le(read_channel_contents,
              schema::ctor::updateChannelReadMessagesContents);
    append_le(read_channel_contents, std::uint32_t{0});
    append_le(read_channel_contents, std::int64_t{7001});
    append_le(read_channel_contents, std::uint32_t{0x1cb5c415U});
    append_le(read_channel_contents, std::int32_t{1});
    append_le(read_channel_contents, std::int32_t{880});
    append_le(read_channel_contents, std::int32_t{1700000147});
    assert(tg3ds::mtproto::parse_updates(read_channel_contents, parsed,
                                         error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::ReadMessageContents);
    assert(parsed.updates[0].channel_scoped);
    assert(parsed.updates[0].peer.type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert((parsed.updates[0].message_ids ==
            std::vector<std::int32_t>{880}));

    // Telegram can hide an old channel range without per-message deletions.
    // The boundary is inclusive: available_min_id is the greatest unavailable
    // message id, despite its historical wire name.
    std::vector<std::uint8_t> channel_available_messages;
    append_le(channel_available_messages, schema::ctor::updateShort);
    append_le(channel_available_messages,
              schema::ctor::updateChannelAvailableMessages);
    append_le(channel_available_messages, std::int64_t{7001});
    append_le(channel_available_messages, std::int32_t{879});
    append_le(channel_available_messages, std::int32_t{1700000148});
    assert(tg3ds::mtproto::parse_updates(channel_available_messages, parsed,
                                         error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::ChannelAvailableMessages);
    assert(parsed.updates[0].channel_scoped);
    assert(parsed.updates[0].channel_id == 7001);
    assert(parsed.updates[0].peer.type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert(parsed.updates[0].available_min_id == 879);

    // A channel gap notification carries its own independent channel/pts
    // ledger. It must never be mistaken for the account-wide pts stream.
    std::vector<std::uint8_t> channel_too_long;
    append_le(channel_too_long, schema::ctor::updateShort);
    append_le(channel_too_long, schema::ctor::updateChannelTooLong);
    append_le(channel_too_long, std::uint32_t{1});  // pts present
    append_le(channel_too_long, std::int64_t{7001});
    append_le(channel_too_long, std::int32_t{42});
    append_le(channel_too_long, std::int32_t{1700000150});
    assert(tg3ds::mtproto::parse_updates(channel_too_long, parsed, error));
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::ChannelTooLong);
    assert(parsed.updates[0].channel_scoped);
    assert(parsed.updates[0].channel_id == 7001);
    assert(parsed.updates[0].pts == 42);

    // Read watermarks are peer-scoped data, not merely transient badge
    // changes. Keep both the server max id and the remaining unread count.
    std::vector<std::uint8_t> read_inbox;
    append_le(read_inbox, schema::ctor::updateShort);
    append_le(read_inbox, schema::ctor::updateReadHistoryInbox);
    append_le(read_inbox, std::uint32_t{0});
    append_le(read_inbox, schema::ctor::peerUser);
    append_le(read_inbox, std::int64_t{777});
    append_le(read_inbox, std::int32_t{505});
    append_le(read_inbox, std::int32_t{3});
    append_le(read_inbox, std::int32_t{95});
    append_le(read_inbox, std::int32_t{1});
    append_le(read_inbox, std::int32_t{1700000175});
    assert(tg3ds::mtproto::parse_updates(read_inbox, parsed, error));
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::ReadInbox);
    assert(parsed.updates[0].peer.type ==
           tg3ds::mtproto::ApiPeerType::User);
    assert(parsed.updates[0].peer.id == 777);
    assert(parsed.updates[0].max_id == 505);
    assert(parsed.updates[0].still_unread_count == 3);
    assert(parsed.updates[0].pts == 95);
    assert(parsed.updates[0].pts_count == 1);

    std::vector<std::uint8_t> read_channel_outbox;
    append_le(read_channel_outbox, schema::ctor::updateShort);
    append_le(read_channel_outbox, schema::ctor::updateReadChannelOutbox);
    append_le(read_channel_outbox, std::int64_t{7001});
    append_le(read_channel_outbox, std::int32_t{506});
    append_le(read_channel_outbox, std::int32_t{1700000180});
    assert(tg3ds::mtproto::parse_updates(read_channel_outbox, parsed, error));
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::ReadOutbox);
    assert(parsed.updates[0].channel_scoped);
    assert(parsed.updates[0].peer.type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert(parsed.updates[0].peer.id == 7001);
    assert(parsed.updates[0].max_id == 506);

    // updateShortSentMessage confirms our own send with id and date only.
    std::vector<std::uint8_t> sent;
    append_le(sent, schema::ctor::updateShortSentMessage);
    append_le(sent, std::uint32_t{2});
    append_le(sent, std::int32_t{502});
    append_le(sent, std::int32_t{91});
    append_le(sent, std::int32_t{1});
    append_le(sent, std::int32_t{1700000200});
    assert(tg3ds::mtproto::parse_updates(sent, parsed, error));
    assert(parsed.sent_confirmation);
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].message.id == 502);
    assert(parsed.updates[0].message.outgoing);
    const tg3ds::mtproto::ApiPeerRef expected_peer{
        tg3ds::mtproto::ApiPeerType::User, 777};
    tg3ds::mtproto::SendConfirmationResult receipt =
        tg3ds::mtproto::match_send_confirmation(
            parsed, -1234567, expected_peer, "sent text");
    assert(receipt.confirmed);
    assert(receipt.payload_complete);
    assert(receipt.message.id == 502);
    assert(receipt.message.outgoing);
    assert(receipt.message.peer.id == 777);
    assert(receipt.message.text == "sent text");

    // QR acceptance is delivered as updateLoginToken inside updateShort. It
    // carries no payload; the client reacts by exporting the login token
    // again on the same encrypted connection.
    std::vector<std::uint8_t> qr_accepted;
    append_le(qr_accepted, schema::ctor::updateShort);
    append_le(qr_accepted, schema::ctor::updateLoginToken);
    append_le(qr_accepted, std::int32_t{1700000250});
    assert(tg3ds::mtproto::parse_updates(qr_accepted, parsed, error));
    assert(parsed.login_token_changed);

    // updates container: a random-id acknowledgement, a full message from
    // another device, a user record, and a delete notification.
    std::vector<std::uint8_t> container;
    append_le(container, schema::ctor::updates);
    append_le(container, std::uint32_t{0x1cb5c415U});  // updates
    append_le(container, std::int32_t{3});
    append_le(container, schema::ctor::updateMessageID);
    append_le(container, std::int32_t{503});
    append_le(container, std::int64_t{-1234567});
    append_le(container, schema::ctor::updateNewMessage);
    append_le(container, schema::ctor::message);
    append_le(container, std::uint32_t{2U | (1U << 9U) | (1U << 20U)});
    // out, media, reactions
    append_le(container, std::uint32_t{0});
    append_le(container, std::int32_t{503});
    append_le(container, schema::ctor::peerUser);
    append_le(container, std::int64_t{1462824});
    append_le(container, std::int32_t{1700000300});
    append_tl_string(container, "caption");
    append_le(container, schema::ctor::messageMediaGeo);
    append_le(container, std::uint32_t{0x1117dd5fU});  // geoPointEmpty
    append_le(container, std::uint32_t{0x0a339f0bU});  // messageReactions
    append_le(container, std::uint32_t{0});             // flags
    append_le(container, std::uint32_t{0x1cb5c415U});  // results
    append_le(container, std::int32_t{2});
    append_le(container, std::uint32_t{0xa3d1cb80U});  // reactionCount
    append_le(container, std::uint32_t{1});             // chosen_order present
    append_le(container, std::int32_t{0});
    append_le(container, std::uint32_t{0x1b2286b8U});  // reactionEmoji
    append_tl_string(container, std::string("\xF0\x9F\x91\x8D", 4));
    append_le(container, std::int32_t{4});
    append_le(container, std::uint32_t{0xa3d1cb80U});  // reactionCount
    append_le(container, std::uint32_t{0});
    append_le(container, std::uint32_t{0x8935fc73U});  // reactionCustomEmoji
    append_le(container, std::int64_t{-9001});
    append_le(container, std::int32_t{2});
    append_le(container, std::int32_t{92});             // pts
    append_le(container, std::int32_t{1});
    append_le(container, schema::ctor::updateDeleteMessages);
    append_le(container, std::uint32_t{0x1cb5c415U});
    append_le(container, std::int32_t{2});
    append_le(container, std::int32_t{400});
    append_le(container, std::int32_t{401});
    append_le(container, std::int32_t{93});
    append_le(container, std::int32_t{2});
    append_le(container, std::uint32_t{0x1cb5c415U});  // users
    append_le(container, std::int32_t{1});
    append_le(container, schema::ctor::user);
    append_le(container, std::uint32_t{1U | 2U | (1U << 10U)});  // access_hash, first_name, self
    append_le(container, std::uint32_t{0});
    append_le(container, std::int64_t{1462824});
    append_le(container, std::int64_t{99});
    append_tl_string(container, "Me");
    append_le(container, std::uint32_t{0x1cb5c415U});  // chats
    append_le(container, std::int32_t{0});
    append_le(container, std::int32_t{1700000300});   // date
    append_le(container, std::int32_t{7});            // seq
    assert(tg3ds::mtproto::parse_updates(container, parsed, error));
    assert(parsed.updates.size() == 3);
    assert(parsed.updates[0].kind == tg3ds::mtproto::ApiUpdateKind::MessageId);
    assert(parsed.updates[0].message_id == 503);
    assert(parsed.updates[0].random_id == -1234567);
    assert(parsed.updates[1].kind == tg3ds::mtproto::ApiUpdateKind::NewMessage);
    assert(parsed.updates[1].message.id == 503);
    assert(parsed.updates[1].message.outgoing);
    assert(parsed.updates[1].message.media == "Location");
    assert(parsed.updates[1].message.text == "caption");
    assert(parsed.updates[1].message.peer.id == 1462824);
    assert(parsed.updates[1].message.reactions.size() == 2);
    assert(parsed.updates[1].message.reactions[0].chosen);
    assert(parsed.updates[1].message.reactions[0].count == 4);
    assert(parsed.updates[1].message.reactions[1].custom_emoji_id == -9001);
    assert(parsed.updates[1].pts == 92);
    assert(parsed.updates[2].kind == tg3ds::mtproto::ApiUpdateKind::DeleteMessages);
    assert((parsed.updates[2].message_ids == std::vector<std::int32_t>{400, 401}));
    assert(parsed.users.size() == 1);
    assert(parsed.users[0].self);
    assert(parsed.users[0].title() == "Me");
    assert(parsed.seq_start == 7);
    assert(parsed.seq == 7);
    assert(!parsed.sent_confirmation);
    receipt = tg3ds::mtproto::match_send_confirmation(
        parsed, -1234567,
        {tg3ds::mtproto::ApiPeerType::User, 1462824}, "caption");
    assert(receipt.confirmed);
    assert(receipt.payload_complete);
    assert(receipt.message.id == 503);
    assert(receipt.message.text == "caption");
    assert(!tg3ds::mtproto::match_send_confirmation(
                parsed, -7654321,
                {tg3ds::mtproto::ApiPeerType::User, 1462824}, "different")
                .confirmed);

    // Reactions also arrive as their own update after another client taps a
    // message. This must be a known, bounded update rather than an
    // "unhandled" change that forces the client to distrust its cache.
    std::vector<std::uint8_t> reaction_update;
    append_le(reaction_update, schema::ctor::updates);
    append_le(reaction_update, std::uint32_t{0x1cb5c415U});
    append_le(reaction_update, std::int32_t{1});
    append_le(reaction_update, std::uint32_t{0x1e297bfaU});
    append_le(reaction_update, std::uint32_t{0});
    append_le(reaction_update, schema::ctor::peerChannel);
    append_le(reaction_update, std::int64_t{7001});
    append_le(reaction_update, std::int32_t{881});
    append_le(reaction_update, std::uint32_t{0x0a339f0bU});
    append_le(reaction_update, std::uint32_t{0});
    append_le(reaction_update, std::uint32_t{0x1cb5c415U});
    append_le(reaction_update, std::int32_t{1});
    append_le(reaction_update, std::uint32_t{0xa3d1cb80U});
    append_le(reaction_update, std::uint32_t{0});
    append_le(reaction_update, std::uint32_t{0x523da4ebU});  // paid
    append_le(reaction_update, std::int32_t{3});
    append_le(reaction_update, std::uint32_t{0x1cb5c415U});
    append_le(reaction_update, std::int32_t{0});  // users
    append_le(reaction_update, std::uint32_t{0x1cb5c415U});
    append_le(reaction_update, std::int32_t{0});  // chats
    append_le(reaction_update, std::int32_t{1700000310});
    append_le(reaction_update, std::int32_t{8});
    assert(tg3ds::mtproto::parse_updates(reaction_update, parsed, error));
    assert(!parsed.has_unhandled);
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::MessageReactions);
    assert(parsed.updates[0].peer.type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert(parsed.updates[0].peer.id == 7001);
    assert(parsed.updates[0].message_id == 881);
    assert(parsed.updates[0].reactions.size() == 1);
    assert(parsed.updates[0].reactions[0].kind ==
           tg3ds::mtproto::ApiReactionKind::Paid);
    assert(parsed.updates[0].reactions[0].count == 3);

    // An equal-looking outgoing message may have been sent from another
    // Telegram client. Without this request's random_id mapping it must not
    // drain the durable 3DS outbox.
    tg3ds::mtproto::UpdatesResult lookalike = parsed;
    lookalike.updates.erase(lookalike.updates.begin());
    assert(!tg3ds::mtproto::match_send_confirmation(
                lookalike, -1234567,
                {tg3ds::mtproto::ApiPeerType::User, 1462824}, "caption")
                .confirmed);

    // Telegram may send updateMessageID without echoing the full Message.
    // The exact random_id is enough to create a truthful local confirmation.
    tg3ds::mtproto::UpdatesResult mapping_only;
    mapping_only.date = 1700000350;
    tg3ds::mtproto::ApiUpdate mapping;
    mapping.kind = tg3ds::mtproto::ApiUpdateKind::MessageId;
    mapping.message_id = 504;
    mapping.random_id = -999;
    mapping_only.updates.push_back(mapping);
    receipt = tg3ds::mtproto::match_send_confirmation(
        mapping_only, -999,
        {tg3ds::mtproto::ApiPeerType::User, 777}, "mapped");
    assert(receipt.confirmed);
    assert(receipt.payload_complete);
    assert(receipt.message.id == 504);
    assert(receipt.message.peer.id == 777);
    assert(receipt.message.text == "mapped");
    assert(receipt.message.timestamp == 1700000350);

    // The same exact mapping confirms a photo upload, but cannot stand in for
    // the missing MessageMediaPhoto payload. The controller refreshes history
    // instead of rendering a fake text-only confirmation.
    receipt = tg3ds::mtproto::match_send_confirmation(
        mapping_only, -999,
        {tg3ds::mtproto::ApiPeerType::User, 777}, "photo caption",
        tg3ds::mtproto::ApiMediaKind::Photo);
    assert(receipt.confirmed);
    assert(!receipt.payload_complete);

    // Channel posts use their own update constructors and carry Chat records
    // alongside the message. Signed post_author remains readable offline.
    std::vector<std::uint8_t> channel_update;
    append_le(channel_update, schema::ctor::updates);
    append_le(channel_update, std::uint32_t{0x1cb5c415U});
    append_le(channel_update, std::int32_t{1});
    append_le(channel_update, schema::ctor::updateNewChannelMessage);
    append_le(channel_update, schema::ctor::message);
    append_le(channel_update, std::uint32_t{1U << 16U});  // post_author
    append_le(channel_update, std::uint32_t{0});           // flags2
    append_le(channel_update, std::int32_t{504});
    append_le(channel_update, schema::ctor::peerChannel);
    append_le(channel_update, std::int64_t{1000});
    append_le(channel_update, std::int32_t{1700000400});
    append_tl_string(channel_update, "Shipped");
    append_tl_string(channel_update, "Release bot");
    append_le(channel_update, std::int32_t{94});
    append_le(channel_update, std::int32_t{1});
    append_le(channel_update, std::uint32_t{0x1cb5c415U});  // users
    append_le(channel_update, std::int32_t{0});
    append_le(channel_update, std::uint32_t{0x1cb5c415U});  // chats
    append_le(channel_update, std::int32_t{1});
    append_le(channel_update, schema::ctor::channel);
    append_le(channel_update, std::uint32_t{(1U << 5U) | (1U << 13U)});
    append_le(channel_update, std::uint32_t{0});
    append_le(channel_update, std::int64_t{1000});
    append_le(channel_update, std::int64_t{-1001});
    append_tl_string(channel_update, "Announcements");
    append_le(channel_update, std::uint32_t{0x37c1011cU});
    append_le(channel_update, std::int32_t{1700000400});
    append_le(channel_update, std::int32_t{1700000400});
    append_le(channel_update, std::int32_t{8});
    assert(tg3ds::mtproto::parse_updates(channel_update, parsed, error));
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind == tg3ds::mtproto::ApiUpdateKind::NewMessage);
    assert(parsed.updates[0].message.peer.type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert(parsed.updates[0].message.sender_title == "Release bot");
    assert(parsed.updates[0].channel_scoped);
    assert(parsed.chats.size() == 1);
    assert(parsed.chats[0].title == "Announcements");
    assert(parsed.chats[0].broadcast);

    // Service bodies are not updates.
    std::vector<std::uint8_t> ack;
    append_le(ack, std::uint32_t{0x62d6b459U});
    assert(!tg3ds::mtproto::parse_updates(ack, parsed, error));
    assert(!tg3ds::mtproto::is_updates_constructor(0x62d6b459U));
    assert(tg3ds::mtproto::is_updates_constructor(schema::ctor::updates));
    assert(tg3ds::mtproto::is_updates_constructor(schema::ctor::updateShortMessage));
}

void test_update_difference_protocol() {
    namespace schema = tg3ds::mtproto::tl_schema;
    using tg3ds::mtproto::DifferenceKind;
    using tg3ds::mtproto::TlReader;
    using tg3ds::mtproto::UpdateState;

    const std::vector<std::uint8_t> get_state =
        tg3ds::mtproto::make_get_updates_state();
    TlReader state_request(get_state);
    std::uint32_t constructor = 0;
    assert(state_request.get_u32(constructor) && constructor == 0xedd4882aU);
    assert(state_request.remaining() == 0);

    UpdateState cursor{90, 2, 1700000100, 7, 4};
    const std::vector<std::uint8_t> get_difference =
        tg3ds::mtproto::make_get_updates_difference(cursor);
    TlReader difference_request(get_difference);
    std::uint32_t flags = 0;
    std::int32_t value = 0;
    assert(difference_request.get_u32(constructor) &&
           constructor == 0x19c2f763U);
    assert(difference_request.get_u32(flags) && flags == 7U);
    assert(difference_request.get_i32(value) && value == 90);
    assert(difference_request.get_i32(value) && value == 100);
    assert(difference_request.get_i32(value) && value == 1000);
    assert(difference_request.get_i32(value) && value == 1700000100);
    assert(difference_request.get_i32(value) && value == 2);
    assert(difference_request.get_i32(value) && value == 100);
    assert(difference_request.remaining() == 0);
    assert(tg3ds::mtproto::make_get_updates_difference({}).empty());

    std::vector<std::uint8_t> state_body;
    append_le(state_body, schema::ctor::updates_state);
    append_le(state_body, std::int32_t{100});
    append_le(state_body, std::int32_t{3});
    append_le(state_body, std::int32_t{1700000200});
    append_le(state_body, std::int32_t{8});
    append_le(state_body, std::int32_t{5});
    UpdateState parsed_state;
    std::string error;
    assert(tg3ds::mtproto::parse_update_state(state_body, parsed_state,
                                               error));
    assert(parsed_state.pts == 100);
    assert(parsed_state.qts == 3);
    assert(parsed_state.date == 1700000200);
    assert(parsed_state.seq == 8);
    assert(parsed_state.unread_count == 5);

    std::vector<std::uint8_t> affected_body;
    append_le(affected_body, schema::ctor::messages_affectedMessages);
    append_le(affected_body, std::int32_t{101});
    append_le(affected_body, std::int32_t{1});
    tg3ds::mtproto::AffectedMessagesResult affected;
    assert(tg3ds::mtproto::parse_affected_messages(
        affected_body, affected, error));
    assert(affected.pts == 101);
    assert(affected.pts_count == 1);

    bool bool_result = false;
    std::vector<std::uint8_t> bool_true;
    append_le(bool_true, std::uint32_t{0x997275b5U});
    assert(tg3ds::mtproto::parse_bool_result(bool_true, bool_result, error));
    assert(bool_result);
    std::vector<std::uint8_t> bool_false;
    append_le(bool_false, std::uint32_t{0xbc799737U});
    assert(tg3ds::mtproto::parse_bool_result(bool_false, bool_result, error));
    assert(!bool_result);
    assert(!tg3ds::mtproto::parse_bool_result({0, 0, 0, 0}, bool_result,
                                              error));

    std::vector<std::uint8_t> empty;
    append_le(empty, schema::ctor::updates_differenceEmpty);
    append_le(empty, std::int32_t{1700000300});
    append_le(empty, std::int32_t{9});
    tg3ds::mtproto::DifferenceResult parsed;
    assert(tg3ds::mtproto::parse_updates_difference(empty, parsed, error));
    assert(parsed.kind == DifferenceKind::Empty);
    assert(parsed.date == 1700000300);
    assert(parsed.seq == 9);

    std::vector<std::uint8_t> complete;
    append_le(complete, schema::ctor::updates_difference);
    append_le(complete, std::uint32_t{0x1cb5c415U});  // new_messages
    append_le(complete, std::int32_t{1});
    append_le(complete, schema::ctor::message);
    append_le(complete, std::uint32_t{0});             // flags
    append_le(complete, std::uint32_t{0});             // flags2
    append_le(complete, std::int32_t{601});
    append_le(complete, schema::ctor::peerUser);
    append_le(complete, std::int64_t{777});
    append_le(complete, std::int32_t{1700000400});
    append_tl_string(complete, "caught up");
    append_le(complete, std::uint32_t{0x1cb5c415U});  // encrypted messages
    append_le(complete, std::int32_t{0});
    append_le(complete, std::uint32_t{0x1cb5c415U});  // other_updates
    append_le(complete, std::int32_t{1});
    append_le(complete, schema::ctor::updateDeleteMessages);
    append_le(complete, std::uint32_t{0x1cb5c415U});
    append_le(complete, std::int32_t{1});
    append_le(complete, std::int32_t{500});
    append_le(complete, std::int32_t{101});
    append_le(complete, std::int32_t{1});
    append_le(complete, std::uint32_t{0x1cb5c415U});  // chats
    append_le(complete, std::int32_t{0});
    append_le(complete, std::uint32_t{0x1cb5c415U});  // users
    append_le(complete, std::int32_t{0});
    append_le(complete, schema::ctor::updates_state);
    append_le(complete, std::int32_t{101});
    append_le(complete, std::int32_t{3});
    append_le(complete, std::int32_t{1700000400});
    append_le(complete, std::int32_t{10});
    append_le(complete, std::int32_t{6});
    assert(tg3ds::mtproto::parse_updates_difference(complete, parsed, error));
    assert(parsed.kind == DifferenceKind::Complete);
    assert(parsed.new_messages.size() == 1);
    assert(parsed.new_messages[0].id == 601);
    assert(parsed.new_messages[0].peer.id == 777);
    assert(parsed.new_messages[0].text == "caught up");
    assert(parsed.other_updates.size() == 1);
    assert(parsed.other_updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::DeleteMessages);
    assert(parsed.other_updates[0].message_ids ==
           std::vector<std::int32_t>({500}));
    assert(parsed.state.pts == 101);
    assert(parsed.state.seq == 10);

    std::vector<std::uint8_t> too_long;
    append_le(too_long, schema::ctor::updates_differenceTooLong);
    append_le(too_long, std::int32_t{5000});
    assert(tg3ds::mtproto::parse_updates_difference(too_long, parsed, error));
    assert(parsed.kind == DifferenceKind::TooLong);
    assert(parsed.too_long_pts == 5000);
}

void test_channel_difference_protocol() {
    namespace schema = tg3ds::mtproto::tl_schema;
    using tg3ds::mtproto::ApiInputPeer;
    using tg3ds::mtproto::ApiPeerKind;
    using tg3ds::mtproto::ChannelDifferenceKind;
    using tg3ds::mtproto::TlReader;

    const ApiInputPeer channel{ApiPeerKind::Channel, 7001, -8002};
    const std::vector<std::uint8_t> request =
        tg3ds::mtproto::make_get_channel_difference(channel, 41);
    TlReader reader(request);
    std::uint32_t constructor = 0;
    std::uint32_t flags = 0;
    std::int64_t long_value = 0;
    std::int32_t value = 0;
    assert(reader.get_u32(constructor) && constructor == 0x03173d78U);
    assert(reader.get_u32(flags) && flags == 0);
    assert(reader.get_u32(constructor) && constructor == 0xf35aec28U);
    assert(reader.get_i64(long_value) && long_value == 7001);
    assert(reader.get_i64(long_value) && long_value == -8002);
    assert(reader.get_u32(constructor) && constructor == 0x94d42ee7U);
    assert(reader.get_i32(value) && value == 41);
    assert(reader.get_i32(value) && value == 100);
    assert(reader.remaining() == 0);
    assert(tg3ds::mtproto::make_get_channel_difference({}, 41).empty());
    assert(tg3ds::mtproto::make_get_channel_difference(channel, 0).empty());

    std::string error;
    tg3ds::mtproto::ChannelDifferenceResult parsed;
    std::vector<std::uint8_t> empty;
    append_le(empty, schema::ctor::updates_channelDifferenceEmpty);
    append_le(empty, std::uint32_t{1});  // final
    append_le(empty, std::int32_t{42});
    assert(tg3ds::mtproto::parse_channel_difference(empty, parsed, error));
    assert(parsed.kind == ChannelDifferenceKind::Empty);
    assert(parsed.final);
    assert(parsed.pts == 42);

    std::vector<std::uint8_t> complete;
    append_le(complete, schema::ctor::updates_channelDifference);
    append_le(complete, std::uint32_t{1});  // final
    append_le(complete, std::int32_t{45});
    append_le(complete, std::uint32_t{0x1cb5c415U});  // new_messages
    append_le(complete, std::int32_t{1});
    append_le(complete, schema::ctor::message);
    append_le(complete, std::uint32_t{0});  // flags
    append_le(complete, std::uint32_t{0});  // flags2
    append_le(complete, std::int32_t{900});
    append_le(complete, schema::ctor::peerChannel);
    append_le(complete, std::int64_t{7001});
    append_le(complete, std::int32_t{1700000500});
    append_tl_string(complete, "channel catch-up");
    append_le(complete, std::uint32_t{0x1cb5c415U});  // other_updates
    append_le(complete, std::int32_t{1});
    append_le(complete, schema::ctor::updateDeleteChannelMessages);
    append_le(complete, std::int64_t{7001});
    append_le(complete, std::uint32_t{0x1cb5c415U});
    append_le(complete, std::int32_t{1});
    append_le(complete, std::int32_t{899});
    append_le(complete, std::int32_t{45});
    append_le(complete, std::int32_t{1});
    append_le(complete, std::uint32_t{0x1cb5c415U});  // chats
    append_le(complete, std::int32_t{0});
    append_le(complete, std::uint32_t{0x1cb5c415U});  // users
    append_le(complete, std::int32_t{0});
    assert(tg3ds::mtproto::parse_channel_difference(complete, parsed, error));
    assert(parsed.kind == ChannelDifferenceKind::Complete);
    assert(parsed.final);
    assert(parsed.pts == 45);
    assert(parsed.new_messages.size() == 1);
    assert(parsed.new_messages[0].peer.id == 7001);
    assert(parsed.new_messages[0].text == "channel catch-up");
    assert(parsed.other_updates.size() == 1);
    assert(parsed.other_updates[0].channel_scoped);
    assert(parsed.other_updates[0].channel_id == 7001);
    assert(parsed.other_updates[0].message_ids ==
           std::vector<std::int32_t>({899}));

    std::vector<std::uint8_t> too_long;
    append_le(too_long, schema::ctor::updates_channelDifferenceTooLong);
    append_le(too_long, std::uint32_t{1});  // final
    append_le(too_long, schema::ctor::dialog);
    append_le(too_long, std::uint32_t{1});  // flags: pts present
    append_le(too_long, schema::ctor::peerChannel);
    append_le(too_long, std::int64_t{7001});
    append_le(too_long, std::int32_t{900});  // top_message
    append_le(too_long, std::int32_t{890});  // read inbox
    append_le(too_long, std::int32_t{900});  // read outbox
    append_le(too_long, std::int32_t{10});   // unread
    append_le(too_long, std::int32_t{0});    // unread mentions
    append_le(too_long, std::int32_t{0});    // unread reactions
    append_le(too_long, std::int32_t{0});    // unread poll votes
    append_le(too_long, std::uint32_t{0x99622c0cU});
    append_le(too_long, std::uint32_t{0});    // notify flags
    append_le(too_long, std::int32_t{99});    // pts
    append_le(too_long, std::uint32_t{0x1cb5c415U});  // messages
    append_le(too_long, std::int32_t{0});
    append_le(too_long, std::uint32_t{0x1cb5c415U});  // chats
    append_le(too_long, std::int32_t{0});
    append_le(too_long, std::uint32_t{0x1cb5c415U});  // users
    append_le(too_long, std::int32_t{0});
    assert(tg3ds::mtproto::parse_channel_difference(too_long, parsed, error));
    assert(parsed.kind == ChannelDifferenceKind::TooLong);
    assert(parsed.dialog_peer.id == 7001);
    assert(parsed.dialog_top_message == 900);
    assert(parsed.dialog_pts == 99);
    assert(parsed.dialog_read_inbox_max_id == 890);
    assert(parsed.dialog_read_outbox_max_id == 900);
    assert(parsed.dialog_unread_count == 10);
}

void test_contact_search() {
    assert(tg3ds::fold_contact_search("HELLO") == "hello");
    assert(tg3ds::fold_contact_search("АБВПРИВЕТ ЁЖ") ==
           "абвпривет ёж");
    assert(tg3ds::fold_contact_search("İSMET") == "ismet");
    assert(tg3ds::matches_contact_filter("Привет, Рая", "РАЯ"));
    assert(tg3ds::matches_contact_filter("Ёлка", "ёл"));
    assert(tg3ds::matches_contact_filter("İsmet", "ism"));
    assert(!tg3ds::matches_contact_filter("Мария", "олег"));
}

void test_tl() {
    tg3ds::mtproto::TlWriter writer;
    writer.put_u32(0x78563412);
    writer.put_i64(-2);
    writer.put_string("telegram");
    const std::vector<std::uint8_t> bytes = writer.take();

    tg3ds::mtproto::TlReader reader(bytes);
    std::uint32_t u32 = 0;
    std::int64_t i64 = 0;
    std::string text;
    assert(reader.get_u32(u32) && u32 == 0x78563412);
    assert(reader.get_i64(i64) && i64 == -2);
    assert(reader.get_string(text) && text == "telegram");
    assert(reader.ok() && reader.remaining() == 0);

    std::vector<std::uint8_t> large(300);
    for (std::size_t i = 0; i < large.size(); ++i) {
        large[i] = static_cast<std::uint8_t>(i);
    }
    tg3ds::mtproto::TlWriter large_writer;
    large_writer.put_bytes(large);
    const std::vector<std::uint8_t> encoded = large_writer.take();
    assert(encoded.size() == 304);
    assert(encoded[0] == 254 && encoded[1] == 44 && encoded[2] == 1);
    tg3ds::mtproto::TlReader large_reader(encoded);
    std::vector<std::uint8_t> decoded;
    assert(large_reader.get_bytes(decoded) && decoded == large);
}

void test_compression() {
    // gzip("hello"), kept static so this verifies the real decoder format.
    const std::vector<std::uint8_t> packed = from_hex(
        "1f8b0800000000000003cb48cdc9c9070086a6103605000000");
    std::vector<std::uint8_t> unpacked;
    std::string error;
    assert(tg3ds::mtproto::unpack_gzip_packed(packed, unpacked, error));
    assert(std::string(unpacked.begin(), unpacked.end()) == "hello");
}

void test_telegram_api_slice() {
    const std::vector<std::uint8_t> logout =
        tg3ds::mtproto::make_auth_log_out();
    tg3ds::mtproto::TlReader logout_reader(logout);
    std::uint32_t logout_constructor = 0;
    assert(logout_reader.get_u32(logout_constructor));
    assert(logout_constructor == 0x3e72ba19U);
    assert(logout_reader.remaining() == 0);
    tg3ds::mtproto::TlWriter logout_result;
    logout_result.put_u32(0xc3a2835fU);  // auth.loggedOut
    logout_result.put_u32(1U);
    logout_result.put_bytes({1, 2, 3});
    std::string logout_error;
    assert(tg3ds::mtproto::parse_auth_logged_out(
        logout_result.take(), logout_error));
    assert(!tg3ds::mtproto::parse_auth_logged_out({0, 0, 0, 0},
                                                   logout_error));

    const std::vector<std::uint8_t> history =
        tg3ds::mtproto::make_get_history_for_self(99, 123);
    tg3ds::mtproto::TlReader history_reader(history);
    std::uint32_t constructor = 0;
    std::uint32_t peer = 0;
    std::int32_t ignored = 0;
    std::int64_t hash = 1;
    assert(history_reader.get_u32(constructor) && constructor == 0x4423e6c5U);
    assert(history_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(history_reader.get_i32(ignored) && ignored == 123);  // offset_id
    assert(history_reader.get_i32(ignored) && ignored == 0);  // offset_date
    assert(history_reader.get_i32(ignored) && ignored == 0);  // add_offset
    assert(history_reader.get_i32(ignored) && ignored == 99);  // limit
    assert(history_reader.get_i32(ignored) && ignored == 0);  // max_id
    assert(history_reader.get_i32(ignored) && ignored == 0);  // min_id
    assert(history_reader.get_i64(hash) && hash == 0);
    assert(history_reader.ok() && history_reader.remaining() == 0);

    const std::vector<std::uint8_t> send =
        tg3ds::mtproto::make_send_message_to_self("test", 7);
    tg3ds::mtproto::TlReader send_reader(send);
    std::string text;
    std::int64_t random_id = 0;
    assert(send_reader.get_u32(constructor) && constructor == 0xfef48f62U);
    assert(send_reader.get_i32(ignored) && ignored == 0);
    assert(send_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(send_reader.get_string(text) && text == "test");
    assert(send_reader.get_i64(random_id) && random_id == 7);

    const std::vector<std::uint8_t> reply_send =
        tg3ds::mtproto::make_send_message_to_peer({}, "reply", 8, 42);
    tg3ds::mtproto::TlReader reply_send_reader(reply_send);
    std::uint32_t reply_flags = 0;
    assert(reply_send_reader.get_u32(constructor) &&
           constructor == 0xfef48f62U);
    assert(reply_send_reader.get_u32(reply_flags) && reply_flags == 1U);
    assert(reply_send_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(reply_send_reader.get_u32(constructor) &&
           constructor == 0x3bd4b7c2U);  // inputReplyToMessage
    assert(reply_send_reader.get_u32(reply_flags) && reply_flags == 0U);
    assert(reply_send_reader.get_i32(ignored) && ignored == 42);
    assert(reply_send_reader.get_string(text) && text == "reply");
    assert(reply_send_reader.get_i64(random_id) && random_id == 8);
    assert(reply_send_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_send_message_to_peer({}, "no", 8, -1)
               .empty());

    // Telegram entity ranges are UTF-16 units. Keep both an astral emoji and
    // a BMP+variation-selector sequence on the wire so byte/codepoint offsets
    // cannot accidentally pass this test.
    const std::string rich_text = "A🔥B❤️";
    tg3ds::mtproto::ApiTextEntity fire_entity;
    fire_entity.kind = tg3ds::mtproto::ApiTextEntityKind::CustomEmoji;
    fire_entity.offset = 1;
    fire_entity.length = 2;
    fire_entity.data = "🔥";
    fire_entity.related_id = 7001;
    tg3ds::mtproto::ApiTextEntity heart_entity;
    heart_entity.kind = tg3ds::mtproto::ApiTextEntityKind::CustomEmoji;
    heart_entity.offset = 4;
    heart_entity.length = 2;
    heart_entity.data = "❤️";
    heart_entity.related_id = 7002;
    const std::vector<tg3ds::mtproto::ApiTextEntity> rich_entities{
        fire_entity, heart_entity};
    assert(tg3ds::mtproto::valid_outgoing_text_entities(rich_text,
                                                        rich_entities));
    const std::vector<std::uint8_t> rich_send =
        tg3ds::mtproto::make_send_message_to_peer(
            {}, rich_text, 9, 42, rich_entities);
    tg3ds::mtproto::TlReader rich_send_reader(rich_send);
    std::uint32_t entity_count = 0;
    std::int64_t entity_id = 0;
    assert(rich_send_reader.get_u32(constructor) &&
           constructor == 0xfef48f62U);
    assert(rich_send_reader.get_u32(reply_flags) && reply_flags == 9U);
    assert(rich_send_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(rich_send_reader.get_u32(constructor) &&
           constructor == 0x3bd4b7c2U);
    assert(rich_send_reader.get_u32(reply_flags) && reply_flags == 0U);
    assert(rich_send_reader.get_i32(ignored) && ignored == 42);
    assert(rich_send_reader.get_string(text) && text == rich_text);
    assert(rich_send_reader.get_i64(random_id) && random_id == 9);
    assert(rich_send_reader.get_u32(constructor) &&
           constructor == 0x1cb5c415U);
    assert(rich_send_reader.get_u32(entity_count) && entity_count == 2U);
    assert(rich_send_reader.get_u32(constructor) &&
           constructor == 0xc8cf05f8U);
    assert(rich_send_reader.get_i32(ignored) && ignored == 1);
    assert(rich_send_reader.get_i32(ignored) && ignored == 2);
    assert(rich_send_reader.get_i64(entity_id) && entity_id == 7001);
    assert(rich_send_reader.get_u32(constructor) &&
           constructor == 0xc8cf05f8U);
    assert(rich_send_reader.get_i32(ignored) && ignored == 4);
    assert(rich_send_reader.get_i32(ignored) && ignored == 2);
    assert(rich_send_reader.get_i64(entity_id) && entity_id == 7002);
    assert(rich_send_reader.remaining() == 0);

    std::vector<tg3ds::mtproto::ApiTextEntity> invalid_entities =
        rich_entities;
    invalid_entities.front().data = "❤️";
    assert(!tg3ds::mtproto::valid_outgoing_text_entities(
        rich_text, invalid_entities));
    invalid_entities = rich_entities;
    invalid_entities.front().offset = 2;  // middle of the surrogate pair
    assert(!tg3ds::mtproto::valid_outgoing_text_entities(
        rich_text, invalid_entities));
    invalid_entities = rich_entities;
    invalid_entities.back().offset = 1;  // overlap / unsorted
    assert(!tg3ds::mtproto::valid_outgoing_text_entities(
        rich_text, invalid_entities));
    invalid_entities = rich_entities;
    invalid_entities.front().kind = tg3ds::mtproto::ApiTextEntityKind::Bold;
    assert(!tg3ds::mtproto::valid_outgoing_text_entities(
        rich_text, invalid_entities));
    invalid_entities.assign(tg3ds::mtproto::kMaxOutgoingTextEntities + 1,
                            fire_entity);
    assert(!tg3ds::mtproto::valid_outgoing_text_entities(
        rich_text, invalid_entities));
    assert(tg3ds::mtproto::make_send_message_to_peer(
               {}, rich_text, 10, 0, invalid_entities)
               .empty());

    // Server edits are never applied optimistically. Keep the exact
    // editMessage wire shape covered here, including the bit that makes the
    // message field present: a missing bit produces a valid-looking RPC that
    // silently edits nothing.
    const tg3ds::mtproto::ApiInputPeer direct_peer{
        tg3ds::mtproto::ApiPeerKind::User, 123, -456};
    const std::vector<std::uint8_t> edit_request =
        tg3ds::mtproto::make_edit_message(direct_peer, 44, "edited text");
    tg3ds::mtproto::TlReader edit_reader(edit_request);
    std::int64_t peer_id = 0;
    std::uint32_t edit_flags = 0;
    assert(edit_reader.get_u32(constructor) && constructor == 0xb106e66cU);
    assert(edit_reader.get_u32(edit_flags) &&
           edit_flags == ((1U << 11U) | (1U << 3U)));
    assert(edit_reader.get_u32(constructor) && constructor == 0xdde8a54cU);
    assert(edit_reader.get_i64(peer_id) && peer_id == 123);
    assert(edit_reader.get_i64(peer_id) && peer_id == -456);
    assert(edit_reader.get_i32(ignored) && ignored == 44);
    assert(edit_reader.get_string(text) && text == "edited text");
    assert(edit_reader.get_u32(constructor) && constructor == 0x1cb5c415U);
    assert(edit_reader.get_i32(ignored) && ignored == 0);
    assert(edit_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_edit_message(direct_peer, 0, "no").empty());
    // Empty caption is legal; the controller distinguishes it from an empty
    // ordinary text message. The explicit empty entity vector clears styling.
    assert(!tg3ds::mtproto::make_edit_message(direct_peer, 44, {}).empty());

    // A forward carries the source peer/id and a stable random_id instead of
    // turning the original into a new text payload.
    const std::vector<std::uint8_t> forward_request =
        tg3ds::mtproto::make_forward_message(direct_peer, 44, {}, -99);
    tg3ds::mtproto::TlReader forward_reader(forward_request);
    std::uint32_t forward_flags = 0;
    assert(forward_reader.get_u32(constructor) &&
           constructor == 0x13704a7cU);
    assert(forward_reader.get_u32(forward_flags) && forward_flags == 0U);
    assert(forward_reader.get_u32(constructor) &&
           constructor == 0xdde8a54cU);  // inputPeerUser
    assert(forward_reader.get_i64(peer_id) && peer_id == 123);
    assert(forward_reader.get_i64(peer_id) && peer_id == -456);
    assert(forward_reader.get_u32(constructor) &&
           constructor == 0x1cb5c415U);  // vector<int>
    assert(forward_reader.get_i32(ignored) && ignored == 1);
    assert(forward_reader.get_i32(ignored) && ignored == 44);
    assert(forward_reader.get_u32(constructor) &&
           constructor == 0x1cb5c415U);  // vector<long>
    assert(forward_reader.get_i32(ignored) && ignored == 1);
    assert(forward_reader.get_i64(random_id) && random_id == -99);
    assert(forward_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(forward_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_forward_message(direct_peer, 0, {}, -99)
               .empty());
    assert(tg3ds::mtproto::make_forward_message(direct_peer, 44, {}, 0)
               .empty());
    const tg3ds::mtproto::ApiInputPeer invalid_forward_peer{
        tg3ds::mtproto::ApiPeerKind::User, 123, 0};
    assert(tg3ds::mtproto::make_forward_message(
               invalid_forward_peer, 44, {}, -99)
               .empty());

    // Reactions use a real messages.sendReaction request. A selection carries
    // one reactionEmoji and add_to_recent; an empty selection removes the
    // current reaction without guessing from a stale local chip.
    const std::string thumbs_up("\xF0\x9F\x91\x8D", 4);
    const std::vector<std::uint8_t> reaction_request =
        tg3ds::mtproto::make_send_reaction(direct_peer, 44, thumbs_up);
    tg3ds::mtproto::TlReader reaction_reader(reaction_request);
    std::uint32_t reaction_flags = 0;
    assert(reaction_reader.get_u32(constructor) &&
           constructor == 0xd30d78d4U);
    assert(reaction_reader.get_u32(reaction_flags) && reaction_flags == 5U);
    assert(reaction_reader.get_u32(constructor) && constructor == 0xdde8a54cU);
    assert(reaction_reader.get_i64(peer_id) && peer_id == 123);
    assert(reaction_reader.get_i64(peer_id) && peer_id == -456);
    assert(reaction_reader.get_i32(ignored) && ignored == 44);
    assert(reaction_reader.get_u32(constructor) && constructor == 0x1cb5c415U);
    assert(reaction_reader.get_i32(ignored) && ignored == 1);
    assert(reaction_reader.get_u32(constructor) && constructor == 0x1b2286b8U);
    assert(reaction_reader.get_string(text) && text == thumbs_up);
    assert(reaction_reader.remaining() == 0);
    const std::vector<std::uint8_t> clear_reaction =
        tg3ds::mtproto::make_send_reaction(direct_peer, 45, {});
    tg3ds::mtproto::TlReader clear_reaction_reader(clear_reaction);
    assert(clear_reaction_reader.get_u32(constructor) &&
           constructor == 0xd30d78d4U);
    assert(clear_reaction_reader.get_u32(reaction_flags) &&
           reaction_flags == 0U);
    assert(clear_reaction_reader.get_u32(constructor) &&
           constructor == 0xdde8a54cU);
    assert(clear_reaction_reader.get_i64(peer_id) && peer_id == 123);
    assert(clear_reaction_reader.get_i64(peer_id) && peer_id == -456);
    assert(clear_reaction_reader.get_i32(ignored) && ignored == 45);
    assert(clear_reaction_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_send_reaction(direct_peer, 0, thumbs_up)
               .empty());
    assert(tg3ds::mtproto::make_send_reaction(
               direct_peer, 44, std::string(65, 'x'))
               .empty());

    // The non-channel endpoint deliberately has no peer on the wire. The
    // controller has already bound the id to its selected dialog; here we
    // assert the revoke flag and one-item vector instead of accidentally
    // emitting the old deleteHistory shape.
    const std::vector<std::uint8_t> delete_request =
        tg3ds::mtproto::make_delete_message(direct_peer, 44, true);
    tg3ds::mtproto::TlReader delete_reader(delete_request);
    std::uint32_t delete_flags = 0;
    assert(delete_reader.get_u32(constructor) && constructor == 0xe58e95d2U);
    assert(delete_reader.get_u32(delete_flags) && delete_flags == 1U);
    assert(delete_reader.get_u32(constructor) && constructor == 0x1cb5c415U);
    assert(delete_reader.get_i32(ignored) && ignored == 1);
    assert(delete_reader.get_i32(ignored) && ignored == 44);
    assert(delete_reader.remaining() == 0);
    const std::vector<std::uint8_t> delete_local_only =
        tg3ds::mtproto::make_delete_message(direct_peer, 45, false);
    tg3ds::mtproto::TlReader delete_local_reader(delete_local_only);
    assert(delete_local_reader.get_u32(constructor) &&
           constructor == 0xe58e95d2U);
    assert(delete_local_reader.get_u32(delete_flags) && delete_flags == 0U);
    assert(tg3ds::mtproto::make_delete_message(direct_peer, 0).empty());

    const std::vector<std::uint8_t> upload_bytes = {1, 2, 3, 4, 5};
    const std::vector<std::uint8_t> upload_part =
        tg3ds::mtproto::make_save_file_part(91, 1, 3, upload_bytes, false);
    tg3ds::mtproto::TlReader upload_reader(upload_part);
    assert(upload_reader.get_u32(constructor) && constructor == 0xb304a621U);
    assert(upload_reader.get_i64(random_id) && random_id == 91);
    assert(upload_reader.get_i32(ignored) && ignored == 1);
    std::vector<std::uint8_t> decoded_bytes;
    assert(upload_reader.get_bytes(decoded_bytes) && decoded_bytes == upload_bytes);
    assert(upload_reader.remaining() == 0);

    const std::vector<std::uint8_t> big_upload_part =
        tg3ds::mtproto::make_save_file_part(92, 2, 4, upload_bytes, true);
    tg3ds::mtproto::TlReader big_upload_reader(big_upload_part);
    assert(big_upload_reader.get_u32(constructor) &&
           constructor == 0xde7b673dU);
    assert(big_upload_reader.get_i64(random_id) && random_id == 92);
    assert(big_upload_reader.get_i32(ignored) && ignored == 2);
    assert(big_upload_reader.get_i32(ignored) && ignored == 4);
    assert(big_upload_reader.get_bytes(decoded_bytes) &&
           decoded_bytes == upload_bytes);
    assert(big_upload_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_save_file_part(0, 0, 1, upload_bytes, false)
               .empty());

    const std::string checksum = "0123456789abcdef0123456789abcdef";
    const std::vector<std::uint8_t> photo_send =
        tg3ds::mtproto::make_send_uploaded_media(
            {}, tg3ds::mtproto::ApiMediaKind::Photo, "caption", -71, 91, 3,
            "photo.jpg", "image/jpeg", checksum, false);
    tg3ds::mtproto::TlReader photo_send_reader(photo_send);
    std::uint32_t flags = 0;
    assert(photo_send_reader.get_u32(constructor) &&
           constructor == 0x330e77fU);
    assert(photo_send_reader.get_u32(flags) && flags == 0);
    assert(photo_send_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(photo_send_reader.get_u32(constructor) &&
           constructor == 0x7d8375daU);
    assert(photo_send_reader.get_u32(flags) && flags == 0);
    assert(photo_send_reader.get_u32(constructor) &&
           constructor == 0xf52ff27fU);
    assert(photo_send_reader.get_i64(random_id) && random_id == 91);
    assert(photo_send_reader.get_i32(ignored) && ignored == 3);
    assert(photo_send_reader.get_string(text) && text == "photo.jpg");
    assert(photo_send_reader.get_string(text) && text == checksum);
    assert(photo_send_reader.get_string(text) && text == "caption");
    assert(photo_send_reader.get_i64(random_id) && random_id == -71);
    assert(photo_send_reader.remaining() == 0);

    const std::vector<std::uint8_t> rich_photo_send =
        tg3ds::mtproto::make_send_uploaded_media(
            {}, tg3ds::mtproto::ApiMediaKind::Photo, rich_text, -75, 95, 1,
            "emoji.jpg", "image/jpeg", checksum, false, 0, rich_entities);
    tg3ds::mtproto::TlReader rich_photo_reader(rich_photo_send);
    assert(rich_photo_reader.get_u32(constructor) &&
           constructor == 0x330e77fU);
    assert(rich_photo_reader.get_u32(flags) && flags == (1U << 3U));
    assert(rich_photo_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(rich_photo_reader.get_u32(constructor) &&
           constructor == 0x7d8375daU);
    assert(rich_photo_reader.get_u32(flags) && flags == 0U);
    assert(rich_photo_reader.get_u32(constructor) &&
           constructor == 0xf52ff27fU);
    assert(rich_photo_reader.get_i64(random_id) && random_id == 95);
    assert(rich_photo_reader.get_i32(ignored) && ignored == 1);
    assert(rich_photo_reader.get_string(text) && text == "emoji.jpg");
    assert(rich_photo_reader.get_string(text) && text == checksum);
    assert(rich_photo_reader.get_string(text) && text == rich_text);
    assert(rich_photo_reader.get_i64(random_id) && random_id == -75);
    assert(rich_photo_reader.get_u32(constructor) &&
           constructor == 0x1cb5c415U);
    assert(rich_photo_reader.get_u32(entity_count) && entity_count == 2U);
    for (const tg3ds::mtproto::ApiTextEntity& expected : rich_entities) {
        assert(rich_photo_reader.get_u32(constructor) &&
               constructor == 0xc8cf05f8U);
        assert(rich_photo_reader.get_i32(ignored) &&
               ignored == expected.offset);
        assert(rich_photo_reader.get_i32(ignored) &&
               ignored == expected.length);
        assert(rich_photo_reader.get_i64(entity_id) &&
               entity_id == expected.related_id);
    }
    assert(rich_photo_reader.remaining() == 0);

    const std::vector<std::uint8_t> reply_photo_send =
        tg3ds::mtproto::make_send_uploaded_media(
            {}, tg3ds::mtproto::ApiMediaKind::Photo, "caption", -74, 94, 3,
            "reply-photo.jpg", "image/jpeg", checksum, false, 43);
    tg3ds::mtproto::TlReader reply_photo_reader(reply_photo_send);
    assert(reply_photo_reader.get_u32(constructor) &&
           constructor == 0x330e77fU);
    assert(reply_photo_reader.get_u32(flags) && flags == 1U);
    assert(reply_photo_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(reply_photo_reader.get_u32(constructor) &&
           constructor == 0x3bd4b7c2U);
    assert(reply_photo_reader.get_u32(flags) && flags == 0U);
    assert(reply_photo_reader.get_i32(ignored) && ignored == 43);

    const std::vector<std::uint8_t> file_send =
        tg3ds::mtproto::make_send_uploaded_media(
            {}, tg3ds::mtproto::ApiMediaKind::File, "", -72, 92, 4,
            "notes.txt", "text/plain", "", true);
    tg3ds::mtproto::TlReader file_send_reader(file_send);
    assert(file_send_reader.get_u32(constructor) &&
           constructor == 0x330e77fU);
    assert(file_send_reader.get_u32(flags) && flags == 0);
    assert(file_send_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(file_send_reader.get_u32(constructor) &&
           constructor == 0x037c9330U);
    assert(file_send_reader.get_u32(flags) && flags == (1U << 4U));
    assert(file_send_reader.get_u32(constructor) &&
           constructor == 0xfa4f0bb5U);
    assert(file_send_reader.get_i64(random_id) && random_id == 92);
    assert(file_send_reader.get_i32(ignored) && ignored == 4);
    assert(file_send_reader.get_string(text) && text == "notes.txt");
    assert(file_send_reader.get_string(text) && text == "text/plain");
    assert(file_send_reader.get_u32(constructor) &&
           constructor == 0x1cb5c415U);
    assert(file_send_reader.get_i32(ignored) && ignored == 1);
    assert(file_send_reader.get_u32(constructor) &&
           constructor == 0x15590068U);
    assert(file_send_reader.get_string(text) && text == "notes.txt");
    assert(file_send_reader.get_string(text) && text.empty());
    assert(file_send_reader.get_i64(random_id) && random_id == -72);
    assert(file_send_reader.remaining() == 0);

    const std::vector<std::uint8_t> packed_waveform =
        tg3ds::app::voice_note::pack_waveform_5bit(
            std::vector<std::uint8_t>(100, 12));
    const std::vector<std::uint8_t> voice_send =
        tg3ds::mtproto::make_send_uploaded_voice(
            {}, "", -73, 93, 2, "voice-93.ogg", checksum, 4,
            packed_waveform);
    tg3ds::mtproto::TlReader voice_send_reader(voice_send);
    assert(voice_send_reader.get_u32(constructor) &&
           constructor == 0x330e77fU);
    assert(voice_send_reader.get_u32(flags) && flags == 0);
    assert(voice_send_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(voice_send_reader.get_u32(constructor) &&
           constructor == 0x037c9330U);
    assert(voice_send_reader.get_u32(flags) && flags == 0);
    assert(voice_send_reader.get_u32(constructor) &&
           constructor == 0xf52ff27fU);
    assert(voice_send_reader.get_i64(random_id) && random_id == 93);
    assert(voice_send_reader.get_i32(ignored) && ignored == 2);
    assert(voice_send_reader.get_string(text) && text == "voice-93.ogg");
    assert(voice_send_reader.get_string(text) && text == checksum);
    assert(voice_send_reader.get_string(text) && text == "audio/ogg");
    assert(voice_send_reader.get_u32(constructor) &&
           constructor == 0x1cb5c415U);
    assert(voice_send_reader.get_i32(ignored) && ignored == 1);
    assert(voice_send_reader.get_u32(constructor) &&
           constructor == 0x9852f9c6U);
    assert(voice_send_reader.get_u32(flags) &&
           flags == ((1U << 10U) | (1U << 2U)));
    assert(voice_send_reader.get_i32(ignored) && ignored == 4);
    assert(voice_send_reader.get_bytes(decoded_bytes) &&
           decoded_bytes == packed_waveform);
    assert(voice_send_reader.get_string(text) && text.empty());
    assert(voice_send_reader.get_i64(random_id) && random_id == -73);
    assert(voice_send_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_send_uploaded_voice(
               {}, "", -73, 93, 2, "voice-93.ogg", checksum, 0,
               packed_waveform)
               .empty());

    const std::vector<std::uint8_t> read =
        tg3ds::mtproto::make_read_history({}, 73);
    tg3ds::mtproto::TlReader read_reader(read);
    assert(read_reader.get_u32(constructor) && constructor == 0x0e306d3aU);
    assert(read_reader.get_u32(peer) && peer == 0x7da07ec9U);
    assert(read_reader.get_i32(ignored) && ignored == 73);
    assert(read_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_read_history({}, 0).empty());

    tg3ds::mtproto::TlWriter response;
    response.put_u32(0x1d73e7eaU);  // messages.messages
    response.put_u32(0x1cb5c415U);
    response.put_i32(1);
    response.put_u32(0x7600b9d3U);  // message
    response.put_u32(2U | 4U | 256U | (1U << 3U) | (1U << 5U) |
                     (1U << 24U) | (1U << 26U));
    // out + fwd_from + from_id + reply_to + media_unread + pinned + noforwards
    response.put_u32(0);
    response.put_i32(42);
    response.put_u32(0x59511722U);
    response.put_i64(1);
    response.put_u32(0x59511722U);
    response.put_i64(1);
    response.put_u32(0x4e4df4bbU);  // messageFwdHeader
    response.put_u32(0);            // flags
    response.put_i32(1699990000);   // original date
    response.put_u32(0x1b97dd66U);  // messageReplyHeader
    response.put_u32(1U << 4U);     // reply_to_msg_id
    response.put_i32(41);
    response.put_i32(1700000000);
    response.put_string("Forwarded but readable");
    for (int index = 0; index < 3; ++index) {
        response.put_u32(0x1cb5c415U);
        response.put_i32(0);
    }

    tg3ds::mtproto::HistoryResult parsed;
    std::string error;
    assert(tg3ds::mtproto::parse_history_result(response.data(), parsed, error));
    assert(parsed.messages.size() == 1);
    assert(parsed.messages[0].id == 42);
    assert(parsed.messages[0].outgoing);
    assert(parsed.messages[0].media_unread);
    assert(parsed.messages[0].pinned);
    assert(parsed.messages[0].forwarded);
    assert(parsed.messages[0].no_forwards);
    assert(parsed.messages[0].reply_to_message_id == 41);
    assert(parsed.messages[0].text == "Forwarded but readable");

    const auto append_plain_message = [](tg3ds::mtproto::TlWriter& writer,
                                         std::int32_t id,
                                         const std::string& text) {
        writer.put_u32(0x7600b9d3U);  // message
        writer.put_u32(2U);           // out
        writer.put_u32(0);
        writer.put_i32(id);
        writer.put_u32(0x59511722U);  // peerUser
        writer.put_i64(1);
        writer.put_i32(1700000000 - id);
        writer.put_string(text);
    };

    tg3ds::mtproto::TlWriter window;
    window.put_u32(0x1d73e7eaU);  // messages.messages
    window.put_u32(0x1cb5c415U);
    window.put_i32(2);
    append_plain_message(window, 44, "Newest plain message");
    append_plain_message(window, 43, "Older plain message");
    for (int index = 0; index < 2; ++index) {
        window.put_u32(0x1cb5c415U);
        window.put_i32(0);
    }
    tg3ds::mtproto::HistoryResult parsed_window;
    error.clear();
    assert(tg3ds::mtproto::parse_history_result(window.take(), parsed_window,
                                                 error));
    assert(!parsed_window.requires_single_record);
    assert(parsed_window.messages.size() == 2);
    assert(parsed_window.messages[0].id == 44);
    assert(parsed_window.messages[1].id == 43);

    // Entities, media and other tails walk through the schema table, so a
    // rich message in front of another one decodes in a single pass.
    tg3ds::mtproto::TlWriter entity_window;
    entity_window.put_u32(0x1d73e7eaU);  // messages.messages
    entity_window.put_u32(0x1cb5c415U);
    entity_window.put_i32(2);
    entity_window.put_u32(0x7600b9d3U);  // message
    entity_window.put_u32((1U << 7U) | 2U);  // entities, out
    entity_window.put_u32(0);
    entity_window.put_i32(44);
    entity_window.put_u32(0x59511722U);  // peerUser
    entity_window.put_i64(1);
    entity_window.put_i32(1700000000);
    const std::string entity_text =
        std::string("A") + "\xF0\x9F\x98\x80" + " site";
    entity_window.put_string(entity_text);
    entity_window.put_u32(0x1cb5c415U);
    entity_window.put_i32(3);
    entity_window.put_u32(0xbd610bc9U);  // messageEntityBold
    entity_window.put_i32(0);
    entity_window.put_i32(3);             // A + astral emoji in UTF-16
    entity_window.put_u32(0x76a6d327U);  // messageEntityTextUrl
    entity_window.put_i32(4);
    entity_window.put_i32(4);
    entity_window.put_string("https://example.com/article");
    entity_window.put_u32(0xc8cf05f8U);  // messageEntityCustomEmoji
    entity_window.put_i32(1);
    entity_window.put_i32(2);
    entity_window.put_i64(987654321);
    append_plain_message(entity_window, 43, "Older plain message");
    for (int index = 0; index < 2; ++index) {
        entity_window.put_u32(0x1cb5c415U);
        entity_window.put_i32(0);
    }
    tg3ds::mtproto::HistoryResult rich;
    error.clear();
    assert(tg3ds::mtproto::parse_history_result(entity_window.take(), rich,
                                                 error));
    assert(!rich.requires_single_record);
    assert(rich.messages.size() == 2);
    assert(rich.messages[0].id == 44);
    assert(rich.messages[0].outgoing);
    assert(rich.messages[0].peer.type == tg3ds::mtproto::ApiPeerType::User);
    assert(rich.messages[0].peer.id == 1);
    assert(rich.messages[0].text == entity_text);
    assert(rich.messages[0].entities.size() == 3);
    assert(rich.messages[0].entities[0].kind ==
           tg3ds::mtproto::ApiTextEntityKind::Bold);
    assert(rich.messages[0].entities[0].length == 3);
    assert(rich.messages[0].entities[1].kind ==
           tg3ds::mtproto::ApiTextEntityKind::TextUrl);
    assert(rich.messages[0].entities[1].offset == 4);
    assert(rich.messages[0].entities[1].data ==
           "https://example.com/article");
    assert(rich.messages[0].entities[2].kind ==
           tg3ds::mtproto::ApiTextEntityKind::CustomEmoji);
    assert(rich.messages[0].entities[2].related_id == 987654321);
    assert(rich.messages[1].id == 43);

    // A window that stops mid-record cannot be trusted; the caller re-reads
    // one record at a time and nothing decoded so far leaks through.
    tg3ds::mtproto::TlWriter rich_window;
    rich_window.put_u32(0x1d73e7eaU);  // messages.messages
    rich_window.put_u32(0x1cb5c415U);
    rich_window.put_i32(2);
    rich_window.put_u32(0x7600b9d3U);  // message
    rich_window.put_u32(1U << 7U);     // entities after message text
    rich_window.put_u32(0);
    rich_window.put_i32(44);
    rich_window.put_u32(0x59511722U);
    rich_window.put_i64(1);
    rich_window.put_i32(1700000000);
    rich_window.put_string("Rich message");
    rich_window.put_u32(0x1cb5c415U);
    rich_window.put_i32(0);
    tg3ds::mtproto::HistoryResult fallback;
    error.clear();
    assert(tg3ds::mtproto::parse_history_result(rich_window.take(), fallback,
                                                 error));
    assert(fallback.requires_single_record);
    assert(fallback.messages.empty());
    assert(error.empty());

    // A photo keeps its Telegram identity and the cached PhotoSize bytes;
    // this is the payload the controller can render immediately after a
    // restart, before asking upload.getFile for another slice.
    tg3ds::mtproto::TlWriter photo_window;
    photo_window.put_u32(0x1d73e7eaU);  // messages.messages
    photo_window.put_u32(0x1cb5c415U);
    photo_window.put_i32(1);
    photo_window.put_u32(0x7600b9d3U);  // message
    photo_window.put_u32(2U | (1U << 9U));  // out + media
    photo_window.put_u32(0);             // flags2
    photo_window.put_i32(51);
    photo_window.put_u32(0x59511722U);  // peerUser
    photo_window.put_i64(7);
    photo_window.put_i32(1700000100);
    photo_window.put_string("holiday");
    photo_window.put_u32(0xe216eb63U);  // messageMediaPhoto
    photo_window.put_u32(1U);           // photo is present
    photo_window.put_u32(0xfb197a65U);  // photo
    photo_window.put_u32(0);            // photo flags
    photo_window.put_i64(9001);
    photo_window.put_i64(-9002);
    photo_window.put_bytes({1, 2, 3, 4});
    photo_window.put_i32(1700000000);
    photo_window.put_u32(0x1cb5c415U);  // sizes
    photo_window.put_i32(4);
    photo_window.put_u32(0x75c78e60U);  // photoSize
    photo_window.put_string("x");
    photo_window.put_i32(320);
    photo_window.put_i32(240);
    photo_window.put_i32(42000);
    photo_window.put_u32(0x021e1ad6U);  // photoCachedSize
    photo_window.put_string("m");
    photo_window.put_i32(80);
    photo_window.put_i32(60);
    photo_window.put_bytes({0xff, 0xd8, 0xff, 0xd9});
    photo_window.put_u32(0xfa3efb95U);  // photoSizeProgressive
    photo_window.put_string("y");
    photo_window.put_i32(640);
    photo_window.put_i32(480);
    photo_window.put_u32(0x1cb5c415U);
    photo_window.put_i32(2);
    photo_window.put_i32(45000);
    photo_window.put_i32(90000);
    photo_window.put_u32(0x75c78e60U);  // oversized original
    photo_window.put_string("w");
    photo_window.put_i32(2560);
    photo_window.put_i32(1920);
    photo_window.put_i32(1500000);
    photo_window.put_i32(2);            // dc_id
    photo_window.put_u32(0x1cb5c415U);  // chats
    photo_window.put_i32(0);
    photo_window.put_u32(0x1cb5c415U);  // users
    photo_window.put_i32(0);

    tg3ds::mtproto::HistoryResult photo_result;
    error.clear();
    assert(tg3ds::mtproto::parse_history_result(photo_window.take(),
                                                 photo_result, error));
    assert(photo_result.messages.size() == 1);
    const tg3ds::mtproto::ApiMessage& photo = photo_result.messages[0];
    assert(photo.media_info.kind == tg3ds::mtproto::ApiMediaKind::Photo);
    assert(photo.media_info.id == 9001);
    assert(photo.media_info.access_hash == -9002);
    assert(photo.media_info.dc_id == 2);
    assert(photo.media_info.file_reference ==
           std::vector<std::uint8_t>({1, 2, 3, 4}));
    assert(photo.media_info.width == 640);
    assert(photo.media_info.height == 480);
    assert(photo.media_info.size == 90000);
    assert(photo.media_info.full_size_type == "y");
    assert(photo.media_info.thumbnail_type == "m");
    assert(photo.media_info.thumbnail ==
           std::vector<std::uint8_t>({0xff, 0xd8, 0xff, 0xd9}));

    // Most Telegram photos do not carry an inline photoCachedSize. Preserve a
    // real remote size type instead of inventing "m", so the controller can
    // fetch an actual preview from the file's DC.
    tg3ds::mtproto::TlWriter remote_photo_window;
    remote_photo_window.put_u32(0x1d73e7eaU);  // messages.messages
    remote_photo_window.put_u32(0x1cb5c415U);
    remote_photo_window.put_i32(1);
    remote_photo_window.put_u32(0x7600b9d3U);  // message
    remote_photo_window.put_u32(2U | (1U << 9U));  // out + media
    remote_photo_window.put_u32(0);             // flags2
    remote_photo_window.put_i32(53);
    remote_photo_window.put_u32(0x59511722U);  // peerUser
    remote_photo_window.put_i64(7);
    remote_photo_window.put_i32(1700000103);
    remote_photo_window.put_string("remote preview");
    remote_photo_window.put_u32(0xe216eb63U);  // messageMediaPhoto
    remote_photo_window.put_u32(1U);           // photo is present
    remote_photo_window.put_u32(0xfb197a65U);  // photo
    remote_photo_window.put_u32(0);            // photo flags
    remote_photo_window.put_i64(9201);
    remote_photo_window.put_i64(-9202);
    remote_photo_window.put_bytes({8, 9, 10});
    remote_photo_window.put_i32(1700000103);
    remote_photo_window.put_u32(0x1cb5c415U);  // sizes
    remote_photo_window.put_i32(2);
    remote_photo_window.put_u32(0x75c78e60U);  // photoSize
    remote_photo_window.put_string("m");
    remote_photo_window.put_i32(160);
    remote_photo_window.put_i32(120);
    remote_photo_window.put_i32(18000);
    remote_photo_window.put_u32(0x75c78e60U);  // photoSize
    remote_photo_window.put_string("x");
    remote_photo_window.put_i32(1280);
    remote_photo_window.put_i32(960);
    remote_photo_window.put_i32(200000);
    remote_photo_window.put_i32(4);            // dc_id
    remote_photo_window.put_u32(0x1cb5c415U);  // chats
    remote_photo_window.put_i32(0);
    remote_photo_window.put_u32(0x1cb5c415U);  // users
    remote_photo_window.put_i32(0);

    tg3ds::mtproto::HistoryResult remote_photo_result;
    error.clear();
    assert(tg3ds::mtproto::parse_history_result(remote_photo_window.take(),
                                                 remote_photo_result, error));
    assert(remote_photo_result.messages.size() == 1);
    const tg3ds::mtproto::ApiMedia& remote_photo =
        remote_photo_result.messages[0].media_info;
    assert(remote_photo.dc_id == 4);
    assert(remote_photo.full_size_type == "x");
    assert(remote_photo.size == 200000);
    assert(remote_photo.thumbnail.empty());
    assert(remote_photo.thumbnail_type == "m");
    assert(remote_photo.thumbnail_width == 160);
    assert(remote_photo.thumbnail_height == 120);
    assert(remote_photo.thumbnail_size == 18000);

    tg3ds::mtproto::ApiMedia photo_request_media = photo.media_info;
    const std::vector<std::uint8_t> photo_request =
        tg3ds::mtproto::make_get_file_for_photo(
            photo_request_media, photo.media_info.full_size_type, 0, 65536);
    tg3ds::mtproto::TlReader photo_request_reader(photo_request);
    std::uint32_t photo_u32 = 0;
    std::int64_t photo_i64 = 0;
    assert(photo_request_reader.get_u32(constructor) &&
           constructor == 0xbe5335beU);
    assert(photo_request_reader.get_u32(photo_u32) && photo_u32 == 0);
    assert(photo_request_reader.get_u32(constructor) &&
           constructor == 0x40181ffeU);
    assert(photo_request_reader.get_i64(photo_i64) && photo_i64 == 9001);
    assert(photo_request_reader.get_i64(photo_i64) && photo_i64 == -9002);
    std::vector<std::uint8_t> file_reference;
    assert(photo_request_reader.get_bytes(file_reference) &&
           file_reference == photo.media_info.file_reference);
    assert(photo_request_reader.get_string(text) && text == "y");
    assert(photo_request_reader.get_i64(photo_i64) && photo_i64 == 0);
    assert(photo_request_reader.get_i32(ignored) && ignored == 65536);
    assert(photo_request_reader.remaining() == 0);

    tg3ds::mtproto::TlWriter file_response;
    file_response.put_u32(0x096a18d5U);  // upload.file
    file_response.put_u32(0x7efe0eU);    // storage.fileJpeg
    file_response.put_i32(1700000101);
    file_response.put_bytes({0xff, 0xd8, 0xff, 0xd9});
    tg3ds::mtproto::FileResult file;
    error.clear();
    const bool parsed_file =
        tg3ds::mtproto::parse_file_result(file_response.take(), file, error);
    assert(parsed_file);
    assert(!file.cdn_redirect);
    assert(file.bytes == std::vector<std::uint8_t>({0xff, 0xd8, 0xff, 0xd9}));

    // Documents carry the same useful preview information in their optional
    // thumbs vector. Voice is identified by both the media flag and the
    // DocumentAttributeAudio voice bit; waveform/duration must survive the
    // protocol boundary for the native playback card.
    tg3ds::mtproto::TlWriter voice_window;
    voice_window.put_u32(0x1d73e7eaU);  // messages.messages
    voice_window.put_u32(0x1cb5c415U);
    voice_window.put_i32(1);
    voice_window.put_u32(0x7600b9d3U);  // message
    voice_window.put_u32(2U | (1U << 9U));  // media
    voice_window.put_u32(0);             // flags2
    voice_window.put_i32(52);
    voice_window.put_u32(0x59511722U);  // peerUser
    voice_window.put_i64(7);
    voice_window.put_i32(1700000102);
    voice_window.put_string("voice caption");
    voice_window.put_u32(0x52d8ccd9U);  // messageMediaDocument
    voice_window.put_u32(1U | (1U << 8U));  // document + voice
    voice_window.put_u32(0x8fd4c4d8U);  // document
    voice_window.put_u32(1U);           // thumbs present
    voice_window.put_i64(9101);
    voice_window.put_i64(-9102);
    voice_window.put_bytes({5, 6, 7});
    voice_window.put_i32(1700000001);
    voice_window.put_string("audio/ogg");
    voice_window.put_i64(4096);
    voice_window.put_u32(0x1cb5c415U);  // thumbs
    voice_window.put_i32(1);
    voice_window.put_u32(0x021e1ad6U);  // photoCachedSize
    voice_window.put_string("m");
    voice_window.put_i32(96);
    voice_window.put_i32(96);
    voice_window.put_bytes({0xff, 0xd8, 0xff, 0xd9});
    voice_window.put_i32(2);            // dc_id
    voice_window.put_u32(0x1cb5c415U);  // attributes
    voice_window.put_i32(1);
    voice_window.put_u32(0x9852f9c6U);  // documentAttributeAudio
    voice_window.put_u32((1U << 10U) | (1U << 2U));  // voice + waveform
    voice_window.put_i32(7);
    voice_window.put_bytes({1, 3, 7, 15});
    voice_window.put_u32(0x1cb5c415U);  // chats
    voice_window.put_i32(0);
    voice_window.put_u32(0x1cb5c415U);  // users
    voice_window.put_i32(0);

    tg3ds::mtproto::HistoryResult voice_result;
    error.clear();
    assert(tg3ds::mtproto::parse_history_result(voice_window.take(),
                                                 voice_result, error));
    assert(voice_result.messages.size() == 1);
    const tg3ds::mtproto::ApiMessage& voice = voice_result.messages[0];
    assert(voice.media_info.kind == tg3ds::mtproto::ApiMediaKind::Voice);
    assert(voice.media_info.id == 9101);
    assert(voice.media_info.access_hash == -9102);
    assert(voice.media_info.mime_type == "audio/ogg");
    assert(voice.media_info.size == 4096);
    assert(voice.media_info.duration == 7);
    assert(voice.media_info.waveform == std::vector<std::uint8_t>({1, 3, 7, 15}));
    assert(voice.media_info.thumbnail ==
           std::vector<std::uint8_t>({0xff, 0xd8, 0xff, 0xd9}));
}

void test_recent_stickers_protocol() {
    std::uint32_t constructor = 0;
    std::uint32_t flags = 0;
    std::int64_t value = 0;
    std::string text;
    std::vector<std::uint8_t> bytes;

    const std::vector<std::uint8_t> request =
        tg3ds::mtproto::make_get_recent_stickers(123456789);
    tg3ds::mtproto::TlReader request_reader(request);
    assert(request_reader.get_u32(constructor) && constructor == 0x9da9403bU);
    assert(request_reader.get_u32(flags) && flags == 0);
    assert(request_reader.get_i64(value) && value == 123456789);
    assert(request_reader.remaining() == 0);

    tg3ds::mtproto::ApiMedia sticker;
    sticker.kind = tg3ds::mtproto::ApiMediaKind::Sticker;
    sticker.id = 7001;
    sticker.access_hash = -7002;
    sticker.file_reference = {4, 5, 6};
    const std::vector<std::uint8_t> send =
        tg3ds::mtproto::make_send_existing_sticker({}, sticker, -7003, 504);
    tg3ds::mtproto::TlReader send_reader(send);
    assert(send_reader.get_u32(constructor) && constructor == 0x0330e77fU);
    assert(send_reader.get_u32(flags) && flags == 1);
    assert(send_reader.get_u32(constructor) && constructor == 0x7da07ec9U);
    assert(send_reader.get_u32(constructor) && constructor == 0x3bd4b7c2U);
    assert(send_reader.get_u32(flags) && flags == 0);
    std::int32_t reply_id = 0;
    assert(send_reader.get_i32(reply_id) && reply_id == 504);
    assert(send_reader.get_u32(constructor) && constructor == 0xa8763ab5U);
    assert(send_reader.get_u32(flags) && flags == 0);
    assert(send_reader.get_u32(constructor) && constructor == 0x1abfb575U);
    assert(send_reader.get_i64(value) && value == sticker.id);
    assert(send_reader.get_i64(value) && value == sticker.access_hash);
    assert(send_reader.get_bytes(bytes) && bytes == sticker.file_reference);
    assert(send_reader.get_string(text) && text.empty());
    assert(send_reader.get_i64(value) && value == -7003);
    assert(send_reader.remaining() == 0);
    sticker.file_reference.clear();
    assert(tg3ds::mtproto::make_send_existing_sticker({}, sticker, -7003)
               .empty());

    // messages.recentStickers has an empty packs vector, one actual document,
    // and one date. This is deliberately a real document rather than a
    // messageMediaDocument wrapper: it is the object we later pass straight
    // to inputMediaDocument when the user chooses it.
    tg3ds::mtproto::TlWriter response;
    response.put_u32(0x88d37c56U);  // messages.recentStickers
    response.put_i64(918273645);
    response.put_u32(0x1cb5c415U);  // packs
    response.put_i32(0);
    response.put_u32(0x1cb5c415U);  // stickers
    response.put_i32(1);
    response.put_u32(0x8fd4c4d8U);  // document
    response.put_u32(1U);           // thumbs present
    response.put_i64(7001);
    response.put_i64(-7002);
    response.put_bytes({4, 5, 6});
    response.put_i32(1700000001);
    response.put_string("image/webp");
    response.put_i64(4096);
    response.put_u32(0x1cb5c415U);  // thumbs
    response.put_i32(1);
    response.put_u32(0x021e1ad6U);  // photoCachedSize
    response.put_string("m");
    response.put_i32(96);
    response.put_i32(96);
    response.put_bytes({0xff, 0xd8, 0xff, 0xd9});
    response.put_i32(2);            // dc_id
    response.put_u32(0x1cb5c415U);  // attributes
    response.put_i32(1);
    response.put_u32(0x6319d612U);  // documentAttributeSticker
    response.put_u32(0);            // no mask coordinates
    response.put_string("\xf0\x9f\x98\x80");
    response.put_u32(0xffb62b95U);  // inputStickerSetEmpty
    response.put_u32(0x1cb5c415U);  // dates
    response.put_i32(1);
    response.put_i32(1700000001);

    tg3ds::mtproto::RecentStickersResult parsed;
    std::string error;
    assert(tg3ds::mtproto::parse_recent_stickers_result(response.take(), parsed,
                                                         error));
    assert(!parsed.not_modified);
    assert(parsed.hash == 918273645);
    assert(parsed.stickers.size() == 1);
    const tg3ds::mtproto::ApiMedia& parsed_sticker = parsed.stickers.front();
    assert(parsed_sticker.kind == tg3ds::mtproto::ApiMediaKind::Sticker);
    assert(parsed_sticker.id == 7001);
    assert(parsed_sticker.access_hash == -7002);
    assert(parsed_sticker.file_reference == std::vector<std::uint8_t>({4, 5, 6}));
    assert(parsed_sticker.mime_type == "image/webp");
    assert(parsed_sticker.sticker_alt == "\xf0\x9f\x98\x80");
    assert(parsed_sticker.thumbnail ==
           std::vector<std::uint8_t>({0xff, 0xd8, 0xff, 0xd9}));

    tg3ds::mtproto::TlWriter not_modified;
    not_modified.put_u32(0x0b17f890U);  // messages.recentStickersNotModified
    error.clear();
    assert(tg3ds::mtproto::parse_recent_stickers_result(not_modified.take(),
                                                         parsed, error));
    assert(parsed.not_modified);
    assert(parsed.stickers.empty());

    // Installed packs stay an index until the user opens one. Verify both
    // hash-aware requests and the compact metadata/document split so the
    // picker never needs to fetch every pack at startup.
    const std::vector<std::uint8_t> all_packs_request =
        tg3ds::mtproto::make_get_all_stickers(445566);
    tg3ds::mtproto::TlReader all_packs_reader(all_packs_request);
    assert(all_packs_reader.get_u32(constructor) && constructor == 0xb8a0a1a8U);
    assert(all_packs_reader.get_i64(value) && value == 445566);
    assert(all_packs_reader.remaining() == 0);

    const std::vector<std::uint8_t> emoji_packs_request =
        tg3ds::mtproto::make_get_emoji_stickers(-445566);
    tg3ds::mtproto::TlReader emoji_packs_reader(emoji_packs_request);
    assert(emoji_packs_reader.get_u32(constructor) &&
           constructor == 0xfbfca18fU);
    assert(emoji_packs_reader.get_i64(value) && value == -445566);
    assert(emoji_packs_reader.remaining() == 0);

    tg3ds::mtproto::TlWriter all_packs_response;
    all_packs_response.put_u32(0xcdbbcebbU);  // messages.allStickers
    all_packs_response.put_i64(778899);
    all_packs_response.put_u32(0x1cb5c415U);  // sets
    all_packs_response.put_i32(1);
    all_packs_response.put_u32(0x2dd14edcU);  // stickerSet
    all_packs_response.put_u32((1U << 3U) | (1U << 7U));
    all_packs_response.put_i64(8101);
    all_packs_response.put_i64(-8102);
    all_packs_response.put_string("Test pack");
    all_packs_response.put_string("test_pack");
    all_packs_response.put_i32(42);
    all_packs_response.put_i32(8103);

    tg3ds::mtproto::AllStickersResult all_packs;
    error.clear();
    assert(tg3ds::mtproto::parse_all_stickers_result(all_packs_response.take(),
                                                      all_packs, error));
    assert(!all_packs.not_modified);
    assert(all_packs.hash == 778899);
    assert(all_packs.sets.size() == 1);
    const tg3ds::mtproto::ApiStickerSet& pack = all_packs.sets.front();
    assert(pack.id == 8101 && pack.access_hash == -8102);
    assert(pack.hash == 8103 && pack.count == 42);
    assert(pack.title == "Test pack" && pack.short_name == "test_pack");
    assert(pack.masks && pack.emojis && !pack.archived);

    const std::vector<std::uint8_t> pack_request =
        tg3ds::mtproto::make_get_sticker_set(pack, pack.hash);
    tg3ds::mtproto::TlReader pack_request_reader(pack_request);
    assert(pack_request_reader.get_u32(constructor) && constructor == 0xc8a0ec74U);
    assert(pack_request_reader.get_u32(constructor) && constructor == 0x9de7a269U);
    assert(pack_request_reader.get_i64(value) && value == pack.id);
    assert(pack_request_reader.get_i64(value) && value == pack.access_hash);
    std::int32_t int_value = 0;
    assert(pack_request_reader.get_i32(int_value) && int_value == pack.hash);
    assert(pack_request_reader.remaining() == 0);
    tg3ds::mtproto::ApiStickerSet invalid_pack;
    assert(tg3ds::mtproto::make_get_sticker_set(invalid_pack, 0).empty());

    tg3ds::mtproto::TlWriter pack_response;
    pack_response.put_u32(0x6e153f16U);  // messages.stickerSet
    pack_response.put_u32(0x2dd14edcU);  // stickerSet
    pack_response.put_u32(0);            // flags
    pack_response.put_i64(8101);
    pack_response.put_i64(-8102);
    pack_response.put_string("Test pack");
    pack_response.put_string("test_pack");
    pack_response.put_i32(42);
    pack_response.put_i32(8103);
    pack_response.put_u32(0x1cb5c415U);  // packs
    pack_response.put_i32(0);
    pack_response.put_u32(0x1cb5c415U);  // keywords
    pack_response.put_i32(0);
    pack_response.put_u32(0x1cb5c415U);  // documents
    pack_response.put_i32(1);
    pack_response.put_u32(0x8fd4c4d8U);  // document
    pack_response.put_u32(0);            // no thumbs
    pack_response.put_i64(8201);
    pack_response.put_i64(-8202);
    pack_response.put_bytes({8, 2, 0, 1});
    pack_response.put_i32(1700000002);
    pack_response.put_string("image/webp");
    pack_response.put_i64(4096);
    pack_response.put_i32(2);            // dc_id
    pack_response.put_u32(0x1cb5c415U);  // attributes
    pack_response.put_i32(1);
    pack_response.put_u32(0x6319d612U);  // documentAttributeSticker
    pack_response.put_u32(0);            // no mask coordinates
    pack_response.put_string("\xf0\x9f\x9a\x80");
    pack_response.put_u32(0xffb62b95U);  // inputStickerSetEmpty

    tg3ds::mtproto::StickerSetResult parsed_pack;
    error.clear();
    assert(tg3ds::mtproto::parse_sticker_set_result(pack_response.take(),
                                                     parsed_pack, error));
    assert(!parsed_pack.not_modified);
    assert(parsed_pack.set.id == 8101 && parsed_pack.set.hash == 8103);
    assert(parsed_pack.stickers.size() == 1);
    assert(parsed_pack.stickers.front().id == 8201);
    assert(parsed_pack.stickers.front().file_reference ==
           std::vector<std::uint8_t>({8, 2, 0, 1}));

    // The custom-emoji pack path reuses messages.getStickerSet but accepts
    // only documents carrying documentAttributeCustomEmoji. This protects
    // the text-entity composer from accidentally inserting a normal sticker.
    tg3ds::mtproto::TlWriter emoji_pack_response;
    emoji_pack_response.put_u32(0x6e153f16U);  // messages.stickerSet
    emoji_pack_response.put_u32(0x2dd14edcU);  // stickerSet
    emoji_pack_response.put_u32(1U << 7U);     // emojis
    emoji_pack_response.put_i64(8301);
    emoji_pack_response.put_i64(-8302);
    emoji_pack_response.put_string("Emoji pack");
    emoji_pack_response.put_string("emoji_pack");
    emoji_pack_response.put_i32(1);
    emoji_pack_response.put_i32(8303);
    emoji_pack_response.put_u32(0x1cb5c415U);  // packs
    emoji_pack_response.put_i32(0);
    emoji_pack_response.put_u32(0x1cb5c415U);  // keywords
    emoji_pack_response.put_i32(0);
    emoji_pack_response.put_u32(0x1cb5c415U);  // documents
    emoji_pack_response.put_i32(1);
    emoji_pack_response.put_u32(0x8fd4c4d8U);  // document
    emoji_pack_response.put_u32(0);            // no thumbs
    emoji_pack_response.put_i64(8401);
    emoji_pack_response.put_i64(-8402);
    emoji_pack_response.put_bytes({8, 4, 0, 1});
    emoji_pack_response.put_i32(1700000003);
    emoji_pack_response.put_string("image/webp");
    emoji_pack_response.put_i64(4096);
    emoji_pack_response.put_i32(2);            // dc_id
    emoji_pack_response.put_u32(0x1cb5c415U);  // attributes
    emoji_pack_response.put_i32(1);
    emoji_pack_response.put_u32(0xfd149899U);
    emoji_pack_response.put_u32(0);  // documentAttributeCustomEmoji flags
    emoji_pack_response.put_string("\xf0\x9f\x94\xa5");
    emoji_pack_response.put_u32(0xffb62b95U);  // inputStickerSetEmpty

    tg3ds::mtproto::StickerSetResult parsed_emoji_pack;
    error.clear();
    assert(tg3ds::mtproto::parse_sticker_set_result(
        emoji_pack_response.take(), parsed_emoji_pack, error, true));
    assert(parsed_emoji_pack.set.emojis);
    assert(parsed_emoji_pack.stickers.size() == 1);
    assert(parsed_emoji_pack.stickers.front().id == 8401);
    assert(parsed_emoji_pack.stickers.front().sticker_alt ==
           "\xf0\x9f\x94\xa5");

    tg3ds::mtproto::TlWriter all_packs_not_modified;
    all_packs_not_modified.put_u32(0xe86602c3U);
    error.clear();
    assert(tg3ds::mtproto::parse_all_stickers_result(
        all_packs_not_modified.take(), all_packs, error));
    assert(all_packs.not_modified && all_packs.sets.empty());
    tg3ds::mtproto::TlWriter pack_not_modified;
    pack_not_modified.put_u32(0xd3f924ebU);
    error.clear();
    assert(tg3ds::mtproto::parse_sticker_set_result(pack_not_modified.take(),
                                                     parsed_pack, error));
    assert(parsed_pack.not_modified && parsed_pack.stickers.empty());

    const std::vector<std::uint8_t> faved_request =
        tg3ds::mtproto::make_get_faved_stickers(987654321);
    tg3ds::mtproto::TlReader faved_request_reader(faved_request);
    assert(faved_request_reader.get_u32(constructor) &&
           constructor == 0x04f1aaa9U);
    assert(faved_request_reader.get_i64(value) && value == 987654321);
    assert(faved_request_reader.remaining() == 0);

    sticker.file_reference = {4, 5, 6};
    const std::vector<std::uint8_t> fave =
        tg3ds::mtproto::make_fave_sticker(sticker, false);
    tg3ds::mtproto::TlReader fave_reader(fave);
    assert(fave_reader.get_u32(constructor) && constructor == 0xb9ffc55bU);
    assert(fave_reader.get_u32(constructor) && constructor == 0x1abfb575U);
    assert(fave_reader.get_i64(value) && value == sticker.id);
    assert(fave_reader.get_i64(value) && value == sticker.access_hash);
    assert(fave_reader.get_bytes(bytes) && bytes == sticker.file_reference);
    assert(fave_reader.get_u32(constructor) && constructor == 0xbc799737U);
    assert(fave_reader.remaining() == 0);
    const std::vector<std::uint8_t> unfave =
        tg3ds::mtproto::make_fave_sticker(sticker, true);
    tg3ds::mtproto::TlReader unfave_reader(unfave);
    assert(unfave_reader.get_u32(constructor) && constructor == 0xb9ffc55bU);
    assert(unfave_reader.get_u32(constructor) && constructor == 0x1abfb575U);
    assert(unfave_reader.get_i64(value) && value == sticker.id);
    assert(unfave_reader.get_i64(value) && value == sticker.access_hash);
    assert(unfave_reader.get_bytes(bytes) && bytes == sticker.file_reference);
    assert(unfave_reader.get_u32(constructor) && constructor == 0x997275b5U);
    assert(unfave_reader.remaining() == 0);

    // messages.favedStickers has the same document payload as the recent
    // list but no date vector. The picker must preserve the live reference
    // and cached thumbnail just as it does for recents.
    tg3ds::mtproto::TlWriter faved_response;
    faved_response.put_u32(0x2cb51097U);  // messages.favedStickers
    faved_response.put_i64(1122334455);
    faved_response.put_u32(0x1cb5c415U);  // packs
    faved_response.put_i32(0);
    faved_response.put_u32(0x1cb5c415U);  // stickers
    faved_response.put_i32(1);
    faved_response.put_u32(0x8fd4c4d8U);  // document
    faved_response.put_u32(1U);           // thumbs present
    faved_response.put_i64(7001);
    faved_response.put_i64(-7002);
    faved_response.put_bytes({4, 5, 6});
    faved_response.put_i32(1700000001);
    faved_response.put_string("image/webp");
    faved_response.put_i64(4096);
    faved_response.put_u32(0x1cb5c415U);  // thumbs
    faved_response.put_i32(1);
    faved_response.put_u32(0x021e1ad6U);  // photoCachedSize
    faved_response.put_string("m");
    faved_response.put_i32(96);
    faved_response.put_i32(96);
    faved_response.put_bytes({0xff, 0xd8, 0xff, 0xd9});
    faved_response.put_i32(2);            // dc_id
    faved_response.put_u32(0x1cb5c415U);  // attributes
    faved_response.put_i32(1);
    faved_response.put_u32(0x6319d612U);  // documentAttributeSticker
    faved_response.put_u32(0);            // no mask coordinates
    faved_response.put_string("\xf0\x9f\x98\x80");
    faved_response.put_u32(0xffb62b95U);  // inputStickerSetEmpty

    tg3ds::mtproto::FavedStickersResult faved_parsed;
    error.clear();
    assert(tg3ds::mtproto::parse_faved_stickers_result(
        faved_response.take(), faved_parsed, error));
    assert(!faved_parsed.not_modified);
    assert(faved_parsed.hash == 1122334455);
    assert(faved_parsed.stickers.size() == 1);
    assert(faved_parsed.stickers.front().kind ==
           tg3ds::mtproto::ApiMediaKind::Sticker);
    assert(faved_parsed.stickers.front().file_reference ==
           std::vector<std::uint8_t>({4, 5, 6}));
    assert(faved_parsed.stickers.front().thumbnail ==
           std::vector<std::uint8_t>({0xff, 0xd8, 0xff, 0xd9}));

    tg3ds::mtproto::TlWriter faved_not_modified;
    faved_not_modified.put_u32(0x9e8fa6d3U);
    error.clear();
    assert(tg3ds::mtproto::parse_faved_stickers_result(
        faved_not_modified.take(), faved_parsed, error));
    assert(faved_parsed.not_modified);
    assert(faved_parsed.stickers.empty());

    // Custom emoji use a bare Vector<Document>, not a messages.* wrapper.
    // Verify the exact method wire, signed opaque ids, the custom-attribute
    // filter, and a cached thumbnail that the compact renderer can use
    // without pretending an animated document is static.
    const std::vector<std::uint8_t> custom_request =
        tg3ds::mtproto::make_get_custom_emoji_documents({-9301, 9302});
    tg3ds::mtproto::TlReader custom_request_reader(custom_request);
    assert(custom_request_reader.get_u32(constructor) &&
           constructor == 0xd9ab0f54U);
    assert(custom_request_reader.get_u32(constructor) &&
           constructor == 0x1cb5c415U);
    assert(custom_request_reader.get_i32(int_value) && int_value == 2);
    assert(custom_request_reader.get_i64(value) && value == -9301);
    assert(custom_request_reader.get_i64(value) && value == 9302);
    assert(custom_request_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_get_custom_emoji_documents({}).empty());
    assert(tg3ds::mtproto::make_get_custom_emoji_documents({1, 1}).empty());
    assert(tg3ds::mtproto::make_get_custom_emoji_documents({0}).empty());
    std::vector<std::int64_t> too_many_custom_ids(33, 1);
    for (std::size_t index = 0; index < too_many_custom_ids.size(); ++index) {
        too_many_custom_ids[index] = static_cast<std::int64_t>(index + 1);
    }
    assert(tg3ds::mtproto::make_get_custom_emoji_documents(
               too_many_custom_ids)
               .empty());

    tg3ds::mtproto::TlWriter custom_response;
    custom_response.put_u32(0x1cb5c415U);  // Vector<Document>
    custom_response.put_i32(2);
    custom_response.put_u32(0x8fd4c4d8U);  // document
    custom_response.put_u32(1U);           // thumbs present
    custom_response.put_i64(-9301);
    custom_response.put_i64(-9302);
    custom_response.put_bytes({9, 3, 0, 1});
    custom_response.put_i32(1700000003);
    custom_response.put_string("image/webp");
    custom_response.put_i64(2048);
    custom_response.put_u32(0x1cb5c415U);  // thumbs
    custom_response.put_i32(1);
    custom_response.put_u32(0x021e1ad6U);  // photoCachedSize
    custom_response.put_string("m");
    custom_response.put_i32(32);
    custom_response.put_i32(32);
    custom_response.put_bytes({0xff, 0xd8, 0xff, 0xd9});
    custom_response.put_i32(2);            // dc_id
    custom_response.put_u32(0x1cb5c415U);  // attributes
    custom_response.put_i32(1);
    custom_response.put_u32(0xfd149899U);  // documentAttributeCustomEmoji
    custom_response.put_u32(0);            // flags
    custom_response.put_string("\xf0\x9f\x94\xa5");
    custom_response.put_u32(0xffb62b95U);  // inputStickerSetEmpty
    // A normal sticker in this response must not be promoted to a custom
    // emoji just because it shares the Document wire shape.
    custom_response.put_u32(0x8fd4c4d8U);  // document
    custom_response.put_u32(0);            // no thumbs
    custom_response.put_i64(9302);
    custom_response.put_i64(-9303);
    custom_response.put_bytes({9, 3, 0, 2});
    custom_response.put_i32(1700000004);
    custom_response.put_string("image/webp");
    custom_response.put_i64(2048);
    custom_response.put_i32(2);            // dc_id
    custom_response.put_u32(0x1cb5c415U);  // attributes
    custom_response.put_i32(1);
    custom_response.put_u32(0x6319d612U);  // documentAttributeSticker
    custom_response.put_u32(0);            // no mask coordinates
    custom_response.put_string("\xf0\x9f\x98\x80");
    custom_response.put_u32(0xffb62b95U);  // inputStickerSetEmpty

    tg3ds::mtproto::CustomEmojiDocumentsResult custom_parsed;
    error.clear();
    assert(tg3ds::mtproto::parse_custom_emoji_documents_result(
        custom_response.take(), custom_parsed, error));
    assert(custom_parsed.documents.size() == 1);
    const tg3ds::mtproto::ApiMedia& custom = custom_parsed.documents.front();
    assert(custom.kind == tg3ds::mtproto::ApiMediaKind::Sticker);
    assert(custom.id == -9301 && custom.access_hash == -9302);
    assert(custom.file_reference == std::vector<std::uint8_t>({9, 3, 0, 1}));
    assert(custom.sticker_alt == "\xf0\x9f\x94\xa5");
    assert(custom.thumbnail ==
           std::vector<std::uint8_t>({0xff, 0xd8, 0xff, 0xd9}));

    tg3ds::mtproto::TlWriter too_many_custom_response;
    too_many_custom_response.put_u32(0x1cb5c415U);
    too_many_custom_response.put_i32(33);
    error.clear();
    assert(!tg3ds::mtproto::parse_custom_emoji_documents_result(
        too_many_custom_response.take(), custom_parsed, error));
    assert(custom_parsed.documents.empty());

    bool accepted = false;
    tg3ds::mtproto::TlWriter bool_true;
    bool_true.put_u32(0x997275b5U);
    assert(tg3ds::mtproto::parse_bool_result(bool_true.take(), accepted, error));
    assert(accepted);
    tg3ds::mtproto::TlWriter bool_false;
    bool_false.put_u32(0xbc799737U);
    assert(tg3ds::mtproto::parse_bool_result(bool_false.take(), accepted, error));
    assert(!accepted);
}

void test_archive_folder_protocol() {
    using tg3ds::mtproto::TlReader;
    namespace schema = tg3ds::mtproto::tl_schema;

    std::uint32_t constructor = 0;
    std::uint32_t flags = 0;
    std::int32_t integer = 0;
    std::int64_t wide = 0;
    const std::vector<std::uint8_t> first =
        tg3ds::mtproto::make_get_dialogs(1);
    TlReader first_reader(first);
    assert(first_reader.get_u32(constructor) &&
           constructor == 0xa0f4cb4fU);
    assert(first_reader.get_u32(flags) && flags == 2U);
    assert(first_reader.get_i32(integer) && integer == 1);
    assert(first_reader.get_i32(integer) && integer == 0);
    assert(first_reader.get_i32(integer) && integer == 0);
    assert(first_reader.get_u32(constructor) &&
           constructor == 0x7f3b18eaU);
    assert(first_reader.get_i32(integer) && integer == 100);
    assert(first_reader.get_i64(wide) && wide == 0);
    assert(first_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_get_dialogs(-1).empty());

    tg3ds::mtproto::ApiInputPeer offset;
    offset.kind = tg3ds::mtproto::ApiPeerKind::User;
    offset.user_id = 777;
    offset.access_hash = -778;
    const std::vector<std::uint8_t> page =
        tg3ds::mtproto::make_get_dialogs_page(
            1700000000, 55, offset, 100, true, 1);
    TlReader page_reader(page);
    assert(page_reader.get_u32(constructor) &&
           constructor == 0xa0f4cb4fU);
    assert(page_reader.get_u32(flags) && flags == 3U);
    assert(page_reader.get_i32(integer) && integer == 1);
    assert(page_reader.get_i32(integer) && integer == 1700000000);
    assert(page_reader.get_i32(integer) && integer == 55);
    assert(page_reader.get_u32(constructor) &&
           constructor == 0xdde8a54cU);  // inputPeerUser
    assert(page_reader.get_i64(wide) && wide == 777);
    assert(page_reader.get_i64(wide) && wide == -778);
    assert(page_reader.get_i32(integer) && integer == 100);
    assert(page_reader.get_i64(wide) && wide == 0);
    assert(page_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_get_dialogs_page(
               1700000000, 55, offset, 100, true, -1)
               .empty());

    // updateFolderPeers is the authoritative live transition between the
    // two built-in folder surfaces. Verify both directions in one update.
    std::vector<std::uint8_t> update;
    append_le(update, schema::ctor::updateShort);
    append_le(update, schema::ctor::updateFolderPeers);
    append_le(update, std::uint32_t{0x1cb5c415U});  // vector
    append_le(update, std::int32_t{2});
    append_le(update, schema::ctor::folderPeer);
    append_le(update, schema::ctor::peerUser);
    append_le(update, std::int64_t{777});
    append_le(update, std::int32_t{1});
    append_le(update, schema::ctor::folderPeer);
    append_le(update, schema::ctor::peerChannel);
    append_le(update, std::int64_t{7001});
    append_le(update, std::int32_t{0});
    append_le(update, std::int32_t{94});
    append_le(update, std::int32_t{1});
    append_le(update, std::int32_t{1700000148});
    tg3ds::mtproto::UpdatesResult parsed;
    std::string error;
    assert(tg3ds::mtproto::parse_updates(update, parsed, error));
    assert(parsed.updates.size() == 1);
    assert(parsed.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::FolderPeers);
    assert(parsed.updates[0].folder_peers.size() == 2);
    assert(parsed.updates[0].folder_peers[0].peer.id == 777);
    assert(parsed.updates[0].folder_peers[0].folder_id == 1);
    assert(parsed.updates[0].folder_peers[1].peer.id == 7001);
    assert(parsed.updates[0].folder_peers[1].folder_id == 0);
}

void test_pinned_dialog_protocol() {
    using tg3ds::mtproto::TlReader;
    namespace schema = tg3ds::mtproto::tl_schema;

    const tg3ds::mtproto::ApiInputPeer peer{
        tg3ds::mtproto::ApiPeerKind::User, 777, -778};
    const std::vector<std::uint8_t> pin =
        tg3ds::mtproto::make_toggle_dialog_pin(peer, true);
    TlReader reader(pin);
    std::uint32_t constructor = 0;
    std::uint32_t flags = 0;
    std::int64_t wide = 0;
    assert(reader.get_u32(constructor) && constructor == 0xa731e257U);
    assert(reader.get_u32(flags) && flags == 1U);
    assert(reader.get_u32(constructor) && constructor == 0xfcaafeb7U);
    assert(reader.get_u32(constructor) && constructor == 0xdde8a54cU);
    assert(reader.get_i64(wide) && wide == 777);
    assert(reader.get_i64(wide) && wide == -778);
    assert(reader.remaining() == 0);
    const std::vector<std::uint8_t> unpin =
        tg3ds::mtproto::make_toggle_dialog_pin(peer, false);
    TlReader unpin_reader(unpin);
    assert(unpin_reader.get_u32(constructor) && constructor == 0xa731e257U);
    assert(unpin_reader.get_u32(flags) && flags == 0U);

    // Initial getDialogs metadata carries pin state in dialog.flags.2.
    tg3ds::mtproto::TlWriter dialogs_response;
    dialogs_response.put_u32(0x15ba6c40U);  // messages.dialogs
    dialogs_response.put_u32(0x1cb5c415U);  // vector
    dialogs_response.put_i32(1);
    dialogs_response.put_u32(0xfc89f7f3U);  // dialog
    dialogs_response.put_u32(1U << 2U);      // pinned
    dialogs_response.put_u32(schema::ctor::peerUser);
    dialogs_response.put_i64(777);
    dialogs_response.put_i32(44);
    dialogs_response.put_i32(40);
    dialogs_response.put_i32(44);
    dialogs_response.put_i32(3);
    dialogs_response.put_i32(0);
    dialogs_response.put_i32(0);
    dialogs_response.put_i32(0);
    dialogs_response.put_u32(0x99622c0cU);  // peerNotifySettings
    dialogs_response.put_u32(0);
    for (int vector = 0; vector < 3; ++vector) {
        dialogs_response.put_u32(0x1cb5c415U);
        dialogs_response.put_i32(0);
    }
    tg3ds::mtproto::DialogsResult dialogs;
    std::string error;
    assert(tg3ds::mtproto::parse_dialogs_result(
        dialogs_response.take(), dialogs, error));
    assert(dialogs.dialogs.size() == 1);
    assert(dialogs.dialogs[0].pinned);

    // updateDialogPinned changes one peer in one built-in folder.
    std::vector<std::uint8_t> single;
    append_le(single, schema::ctor::updateShort);
    append_le(single, schema::ctor::updateDialogPinned);
    append_le(single, std::uint32_t{3});  // pinned + folder_id
    append_le(single, std::int32_t{1});
    append_le(single, schema::ctor::dialogPeer);
    append_le(single, schema::ctor::peerUser);
    append_le(single, std::int64_t{777});
    append_le(single, std::int32_t{1700000000});
    tg3ds::mtproto::UpdatesResult updates;
    assert(tg3ds::mtproto::parse_updates(single, updates, error));
    assert(updates.updates.size() == 1);
    assert(updates.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::DialogPinned);
    assert(updates.updates[0].pinned);
    assert(updates.updates[0].folder_id == 1);
    assert(updates.updates[0].peer.id == 777);

    // updatePinnedDialogs provides the exact pin order, including an
    // explicitly present empty vector when the folder has no pins.
    std::vector<std::uint8_t> ordered;
    append_le(ordered, schema::ctor::updateShort);
    append_le(ordered, schema::ctor::updatePinnedDialogs);
    append_le(ordered, std::uint32_t{3});  // order + folder_id
    append_le(ordered, std::int32_t{1});
    append_le(ordered, std::uint32_t{0x1cb5c415U});
    append_le(ordered, std::int32_t{2});
    append_le(ordered, schema::ctor::dialogPeer);
    append_le(ordered, schema::ctor::peerUser);
    append_le(ordered, std::int64_t{777});
    append_le(ordered, schema::ctor::dialogPeer);
    append_le(ordered, schema::ctor::peerChat);
    append_le(ordered, std::int64_t{778});
    append_le(ordered, std::int32_t{1700000001});
    updates = {};
    assert(tg3ds::mtproto::parse_updates(ordered, updates, error));
    assert(updates.updates.size() == 1);
    assert(updates.updates[0].kind ==
           tg3ds::mtproto::ApiUpdateKind::PinnedDialogs);
    assert(updates.updates[0].has_dialog_order);
    assert(updates.updates[0].folder_id == 1);
    assert(updates.updates[0].dialog_order.size() == 2);
    assert(updates.updates[0].dialog_order[0].id == 777);
    assert(updates.updates[0].dialog_order[1].id == 778);

    std::vector<std::uint8_t> empty;
    append_le(empty, schema::ctor::updateShort);
    append_le(empty, schema::ctor::updatePinnedDialogs);
    append_le(empty, std::uint32_t{1});  // present empty order, Inbox
    append_le(empty, std::uint32_t{0x1cb5c415U});
    append_le(empty, std::int32_t{0});
    append_le(empty, std::int32_t{1700000002});
    updates = {};
    assert(tg3ds::mtproto::parse_updates(empty, updates, error));
    assert(updates.updates.size() == 1);
    assert(updates.updates[0].has_dialog_order);
    assert(updates.updates[0].dialog_order.empty());
    assert(updates.updates[0].folder_id == 0);
}

void test_forum_topic_protocol() {
    using tg3ds::mtproto::TlReader;
    using tg3ds::mtproto::TlWriter;
    namespace schema = tg3ds::mtproto::tl_schema;

    const tg3ds::mtproto::ApiInputPeer forum{
        tg3ds::mtproto::ApiPeerKind::Channel, 9001, -90010};
    std::uint32_t constructor = 0;
    std::uint32_t flags = 0;
    std::int32_t integer = 0;
    std::int64_t wide = 0;

    const std::vector<std::uint8_t> topics_request =
        tg3ds::mtproto::make_get_forum_topics(
            forum, 1700000000, 500, 77, 500);
    TlReader topics_reader(topics_request);
    assert(topics_reader.get_u32(constructor) &&
           constructor == 0x3ba47bffU);
    assert(topics_reader.get_u32(flags) && flags == 0);
    assert(topics_reader.get_u32(constructor) &&
           constructor == 0x27bcbbfcU);  // inputPeerChannel
    assert(topics_reader.get_i64(wide) && wide == 9001);
    assert(topics_reader.get_i64(wide) && wide == -90010);
    assert(topics_reader.get_i32(integer) && integer == 1700000000);
    assert(topics_reader.get_i32(integer) && integer == 500);
    assert(topics_reader.get_i32(integer) && integer == 77);
    assert(topics_reader.get_i32(integer) && integer == 100);
    assert(topics_reader.remaining() == 0);

    const std::vector<std::uint8_t> replies_request =
        tg3ds::mtproto::make_get_topic_replies(forum, 77, 500, 400);
    TlReader replies_reader(replies_request);
    assert(replies_reader.get_u32(constructor) &&
           constructor == 0x22ddd30cU);
    assert(replies_reader.get_u32(constructor) &&
           constructor == 0x27bcbbfcU);
    assert(replies_reader.get_i64(wide) && wide == 9001);
    assert(replies_reader.get_i64(wide) && wide == -90010);
    assert(replies_reader.get_i32(integer) && integer == 77);
    assert(replies_reader.get_i32(integer) && integer == 400);
    assert(replies_reader.get_i32(integer) && integer == 0);
    assert(replies_reader.get_i32(integer) && integer == 0);
    assert(replies_reader.get_i32(integer) && integer == 100);
    assert(replies_reader.get_i32(integer) && integer == 0);
    assert(replies_reader.get_i32(integer) && integer == 0);
    assert(replies_reader.get_i64(wide) && wide == 0);
    assert(replies_reader.remaining() == 0);

    tg3ds::mtproto::ApiInputPeer user{
        tg3ds::mtproto::ApiPeerKind::User, 7, -70};
    assert(tg3ds::mtproto::make_get_forum_topics(user).empty());
    assert(tg3ds::mtproto::make_get_forum_topics(forum, -1).empty());
    assert(tg3ds::mtproto::make_get_topic_replies(forum, 0, 20).empty());
    assert(tg3ds::mtproto::make_get_topic_replies(forum, 77, 20, -1)
               .empty());

    TlWriter response;
    response.put_u32(schema::ctor::messages_forumTopics);
    response.put_u32(0);  // flags
    response.put_i32(1);  // count
    response.put_u32(0x1cb5c415U);  // topics
    response.put_i32(1);
    response.put_u32(schema::ctor::forumTopic);
    response.put_u32((1U << 0U) | (1U << 1U) | (1U << 3U));
    response.put_i32(77);
    response.put_i32(1700000000);
    response.put_u32(schema::ctor::peerChannel);
    response.put_i64(9001);
    response.put_string("Builds");
    response.put_i32(0x6fb9f0);
    response.put_i64(-7007);
    response.put_i32(500);
    response.put_i32(490);
    response.put_i32(480);
    response.put_i32(3);
    response.put_i32(1);
    response.put_i32(2);
    response.put_i32(0);  // unread poll votes
    response.put_u32(schema::ctor::peerUser);
    response.put_i64(7);
    response.put_u32(0x99622c0cU);  // peerNotifySettings
    response.put_u32(0);

    response.put_u32(0x1cb5c415U);  // messages
    response.put_i32(1);
    response.put_u32(schema::ctor::message);
    response.put_u32(1U << 3U);  // reply_to
    response.put_u32(0);         // flags2
    response.put_i32(500);
    response.put_u32(schema::ctor::peerChannel);
    response.put_i64(9001);
    response.put_u32(schema::ctor::messageReplyHeader);
    response.put_u32((1U << 1U) | (1U << 3U));
    response.put_i32(77);  // reply_to_top_id
    response.put_i32(1700000001);
    response.put_string("Topic preview");

    response.put_u32(0x1cb5c415U);  // chats
    response.put_i32(1);
    response.put_u32(schema::ctor::channel);
    response.put_u32((1U << 8U) | (1U << 13U) | (1U << 30U));
    response.put_u32(0);  // flags2
    response.put_i64(9001);
    response.put_i64(-90010);
    response.put_string("Project forum");
    response.put_u32(0x37c1011cU);  // chatPhotoEmpty
    response.put_i32(1700000000);
    response.put_u32(0x1cb5c415U);  // users
    response.put_i32(0);
    response.put_i32(42);  // pts

    tg3ds::mtproto::ForumTopicsResult parsed;
    std::string error;
    assert(tg3ds::mtproto::parse_forum_topics_result(
        response.take(), parsed, error));
    assert(parsed.total_count == 1 && parsed.pts == 42);
    assert(parsed.topics.size() == 1);
    assert(parsed.topics[0].id == 77);
    assert(parsed.topics[0].title == "Builds");
    assert(parsed.topics[0].my && parsed.topics[0].pinned);
    assert(parsed.topics[0].icon_emoji_id == -7007);
    assert(parsed.topics[0].preview.id == 500);
    assert(parsed.topics[0].preview.topic_id == 77);
    assert(parsed.topics[0].preview.text == "Topic preview");
    assert(parsed.chats.size() == 1 && parsed.chats[0].forum);

    // A response larger than the method's 100-topic contract is rejected
    // without exposing a partially trusted list to the controller.
    TlWriter oversized;
    oversized.put_u32(schema::ctor::messages_forumTopics);
    oversized.put_u32(0);
    oversized.put_i32(101);
    oversized.put_u32(0x1cb5c415U);
    oversized.put_i32(101);
    for (std::int32_t id = 1; id <= 101; ++id) {
        oversized.put_u32(0x023f109bU);  // forumTopicDeleted
        oversized.put_i32(id);
    }
    oversized.put_u32(0x1cb5c415U);
    oversized.put_i32(0);
    oversized.put_u32(0x1cb5c415U);
    oversized.put_i32(0);
    oversized.put_u32(0x1cb5c415U);
    oversized.put_i32(0);
    oversized.put_i32(42);
    parsed = {};
    error.clear();
    assert(!tg3ds::mtproto::parse_forum_topics_result(
        oversized.take(), parsed, error));
    assert(parsed.topics.empty());
}

void test_forum_topic_send_protocol() {
    using tg3ds::mtproto::TlReader;

    const tg3ds::mtproto::ApiInputPeer forum{
        tg3ds::mtproto::ApiPeerKind::Channel, 9200, -92000};
    const tg3ds::mtproto::ApiInputPeer user{
        tg3ds::mtproto::ApiPeerKind::User, 7, -70};
    const std::string checksum = "0123456789abcdef0123456789abcdef";

    const auto read_route = [&forum](TlReader& reader,
                                     std::uint32_t expected_method,
                                     std::uint32_t expected_method_flags,
                                     std::int32_t expected_reply,
                                     std::int32_t expected_top) {
        std::uint32_t constructor = 0;
        std::uint32_t flags = 0;
        std::int64_t wide = 0;
        std::int32_t integer = 0;
        assert(reader.get_u32(constructor) &&
               constructor == expected_method);
        assert(reader.get_u32(flags) && flags == expected_method_flags);
        assert(reader.get_u32(constructor) &&
               constructor == 0x27bcbbfcU);  // inputPeerChannel
        assert(reader.get_i64(wide) && wide == forum.user_id);
        assert(reader.get_i64(wide) && wide == forum.access_hash);
        if (expected_reply <= 0) return;
        assert(reader.get_u32(constructor) &&
               constructor == 0x3bd4b7c2U);  // inputReplyToMessage
        assert(reader.get_u32(flags) &&
               flags == (expected_top > 0 ? 1U : 0U));
        assert(reader.get_i32(integer) && integer == expected_reply);
        if (expected_top > 0) {
            assert(reader.get_i32(integer) && integer == expected_top);
        }
    };

    // A new message is routed by replying to the non-General topic root.
    const std::vector<std::uint8_t> topic_text =
        tg3ds::mtproto::make_send_message_to_peer(
            forum, "topic text", -22001, 0, {}, 22);
    TlReader topic_text_reader(topic_text);
    read_route(topic_text_reader, 0xfef48f62U, 1U, 22, 0);
    std::string text;
    std::int64_t wide = 0;
    assert(topic_text_reader.get_string(text) && text == "topic text");
    assert(topic_text_reader.get_i64(wide) && wide == -22001);
    assert(topic_text_reader.remaining() == 0);

    // A reply inside that topic carries both the concrete message and root.
    const std::vector<std::uint8_t> topic_reply =
        tg3ds::mtproto::make_send_message_to_peer(
            forum, "topic reply", -22002, 202, {}, 22);
    TlReader topic_reply_reader(topic_reply);
    read_route(topic_reply_reader, 0xfef48f62U, 1U, 202, 22);
    assert(topic_reply_reader.get_string(text) && text == "topic reply");
    assert(topic_reply_reader.get_i64(wide) && wide == -22002);
    assert(topic_reply_reader.remaining() == 0);

    // Topic 1 is General: a new message uses the ordinary channel route, and
    // an explicit reply does not invent a top_msg_id.
    const std::vector<std::uint8_t> general_text =
        tg3ds::mtproto::make_send_message_to_peer(
            forum, "general", -22003, 0, {}, 1);
    TlReader general_text_reader(general_text);
    read_route(general_text_reader, 0xfef48f62U, 0U, 0, 0);
    assert(general_text_reader.get_string(text) && text == "general");
    assert(general_text_reader.get_i64(wide) && wide == -22003);
    assert(general_text_reader.remaining() == 0);
    const std::vector<std::uint8_t> general_reply =
        tg3ds::mtproto::make_send_message_to_peer(
            forum, "general reply", -22004, 101, {}, 1);
    TlReader general_reply_reader(general_reply);
    read_route(general_reply_reader, 0xfef48f62U, 1U, 101, 0);
    assert(general_reply_reader.get_string(text) && text == "general reply");
    assert(general_reply_reader.get_i64(wide) && wide == -22004);
    assert(general_reply_reader.remaining() == 0);

    // Every composer payload uses the same route prefix before its media.
    const std::vector<std::uint8_t> photo =
        tg3ds::mtproto::make_send_uploaded_media(
            forum, tg3ds::mtproto::ApiMediaKind::Photo, "", -22005, 501, 1,
            "photo.jpg", "image/jpeg", checksum, false, 0, {}, 22);
    TlReader photo_reader(photo);
    read_route(photo_reader, 0x0330e77fU, 1U, 22, 0);
    std::uint32_t constructor = 0;
    assert(photo_reader.get_u32(constructor) &&
           constructor == 0x7d8375daU);  // inputMediaUploadedPhoto

    const std::vector<std::uint8_t> file =
        tg3ds::mtproto::make_send_uploaded_media(
            forum, tg3ds::mtproto::ApiMediaKind::File, "", -22006, 502, 1,
            "notes.txt", "text/plain", checksum, false, 0, {}, 22);
    TlReader file_reader(file);
    read_route(file_reader, 0x0330e77fU, 1U, 22, 0);
    assert(file_reader.get_u32(constructor) &&
           constructor == 0x037c9330U);  // inputMediaUploadedDocument

    const std::vector<std::uint8_t> voice =
        tg3ds::mtproto::make_send_uploaded_voice(
            forum, "", -22007, 503, 1, "voice.ogg", checksum, 3,
            {1, 2, 3}, 202, {}, 22);
    TlReader voice_reader(voice);
    read_route(voice_reader, 0x0330e77fU, 1U, 202, 22);
    assert(voice_reader.get_u32(constructor) &&
           constructor == 0x037c9330U);

    tg3ds::mtproto::ApiMedia sticker;
    sticker.kind = tg3ds::mtproto::ApiMediaKind::Sticker;
    sticker.id = 7001;
    sticker.access_hash = -7002;
    sticker.file_reference = {4, 5, 6};
    const std::vector<std::uint8_t> sticker_send =
        tg3ds::mtproto::make_send_existing_sticker(
            forum, sticker, -22008, 0, 22);
    TlReader sticker_reader(sticker_send);
    read_route(sticker_reader, 0x0330e77fU, 1U, 22, 0);
    assert(sticker_reader.get_u32(constructor) &&
           constructor == 0xa8763ab5U);  // inputMediaDocument

    // Topic routes are never valid on users/chats/self and negatives are not
    // normalized into an ordinary send.
    assert(tg3ds::mtproto::make_send_message_to_peer(
               user, "bad", -1, 0, {}, 22)
               .empty());
    assert(tg3ds::mtproto::make_send_message_to_peer(
               forum, "bad", -1, 0, {}, -1)
               .empty());
    assert(tg3ds::mtproto::make_send_uploaded_media(
               user, tg3ds::mtproto::ApiMediaKind::Photo, "", -2, 601, 1,
               "photo.jpg", "image/jpeg", checksum, false, 0, {}, 22)
               .empty());
    assert(tg3ds::mtproto::make_send_uploaded_voice(
               user, "", -3, 602, 1, "voice.ogg", checksum, 3,
               {1, 2, 3}, 0, {}, 22)
               .empty());
    assert(tg3ds::mtproto::make_send_existing_sticker(
               user, sticker, -4, 0, 22)
               .empty());
}

void test_telegram_contacts_slice() {
    const tg3ds::mtproto::ApiInputPeer peer{
        tg3ds::mtproto::ApiPeerKind::User, 123, -456};
    const std::vector<std::uint8_t> history =
        tg3ds::mtproto::make_get_history_for_peer(peer, 1);
    tg3ds::mtproto::TlReader history_reader(history);
    std::uint32_t constructor = 0;
    std::int64_t value = 0;
    std::int32_t ignored = 0;
    assert(history_reader.get_u32(constructor) && constructor == 0x4423e6c5U);
    assert(history_reader.get_u32(constructor) && constructor == 0xdde8a54cU);
    assert(history_reader.get_i64(value) && value == 123);
    assert(history_reader.get_i64(value) && value == -456);

    const std::vector<std::uint8_t> contacts_request =
        tg3ds::mtproto::make_get_contacts();
    tg3ds::mtproto::TlReader request_reader(contacts_request);
    assert(request_reader.get_u32(constructor) && constructor == 0x5dd69e12U);
    assert(request_reader.get_i64(value) && value == 0);
    assert(request_reader.remaining() == 0);

    tg3ds::mtproto::TlWriter response;
    response.put_u32(0xeae87e42U);  // contacts.contacts
    response.put_u32(0x1cb5c415U);
    response.put_i32(2);
    response.put_u32(0x145ade0bU);  // contact
    response.put_i64(123);
    response.put_u32(0x997275b5U);
    response.put_u32(0x145ade0bU);
    response.put_i64(456);
    response.put_u32(0xbc799737U);
    response.put_i32(0);  // saved_count
    response.put_u32(0x1cb5c415U);
    response.put_i32(2);
    response.put_u32(0xb1b8cc83U);  // user
    response.put_u32(1U | 2U | 4U);  // access_hash + first + last
    response.put_u32(0);
    response.put_i64(123);
    response.put_i64(-456);
    response.put_string("Ada");
    response.put_string("Lovelace");
    response.put_u32(0xd3bc4b7aU);  // userEmpty: no usable peer data
    response.put_i64(456);

    tg3ds::mtproto::ContactsResult parsed;
    std::string error;
    assert(tg3ds::mtproto::parse_contacts_result(response.take(), parsed,
                                                  error));
    assert(parsed.contacts.size() == 1);
    assert(parsed.contacts[0].peer.kind == tg3ds::mtproto::ApiPeerKind::User);
    assert(parsed.contacts[0].peer.user_id == 123);
    assert(parsed.contacts[0].peer.access_hash == -456);
    assert(parsed.contacts[0].title == "Ada Lovelace");
    assert(parsed.contacts[0].mutual);
    assert(parsed.unavailable_count == 1);

    const std::vector<std::uint8_t> search_request =
        tg3ds::mtproto::make_search_contacts("ada", 200);
    tg3ds::mtproto::TlReader search_request_reader(search_request);
    assert(search_request_reader.get_u32(constructor) &&
           constructor == 0x05f58d0fU);
    std::uint32_t search_flags = 0;
    assert(search_request_reader.get_u32(search_flags) && search_flags == 3U);
    std::string search_query;
    assert(search_request_reader.get_string(search_query) &&
           search_query == "ada");
    assert(search_request_reader.get_i32(ignored) && ignored == 50);
    assert(search_request_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_search_contacts({}, 40).empty());
    assert(tg3ds::mtproto::make_search_contacts("ada", 0).empty());
    assert(tg3ds::mtproto::make_search_contacts(
               std::string(257, 'a'), 40)
               .empty());
    assert(tg3ds::mtproto::make_search_contacts("\xf0\x28\x8c\x28", 40)
               .empty());

    tg3ds::mtproto::TlWriter search_response;
    search_response.put_u32(0xb3134d9dU);  // contacts.found
    search_response.put_u32(0x1cb5c415U);  // my_results
    search_response.put_i32(2);
    search_response.put_u32(0x59511722U);  // peerUser
    search_response.put_i64(123);
    search_response.put_u32(0xa2a5371eU);  // peerChannel
    search_response.put_i64(1000);
    search_response.put_u32(0x1cb5c415U);  // global results
    search_response.put_i32(2);
    search_response.put_u32(0x36c6019aU);  // peerChat
    search_response.put_i64(999);
    search_response.put_u32(0x59511722U);  // peerUser
    search_response.put_i64(777);
    search_response.put_u32(0x1cb5c415U);  // chats
    search_response.put_i32(2);
    search_response.put_u32(0x41cbf256U);  // chat
    search_response.put_u32(0);            // flags
    search_response.put_i64(999);
    search_response.put_string("Local group");
    search_response.put_u32(0x37c1011cU);  // chatPhotoEmpty
    search_response.put_i32(4);
    search_response.put_i32(1700000000);
    search_response.put_i32(1);
    search_response.put_u32(0xd49f34c6U);  // channel
    search_response.put_u32((1U << 5U) | (1U << 13U));
    search_response.put_u32(0);  // flags2
    search_response.put_i64(1000);
    search_response.put_i64(-1001);
    search_response.put_string("Global channel");
    search_response.put_u32(0x37c1011cU);  // chatPhotoEmpty
    search_response.put_i32(1700000000);
    search_response.put_u32(0x1cb5c415U);  // users
    search_response.put_i32(1);
    search_response.put_u32(0xb1b8cc83U);  // user
    search_response.put_u32(1U | 2U | 8U); // access hash, first, username
    search_response.put_u32(0);            // flags2
    search_response.put_i64(123);
    search_response.put_i64(-456);
    search_response.put_string("Ada");
    search_response.put_string("ada");

    tg3ds::mtproto::ContactSearchResult search_parsed;
    error.clear();
    assert(tg3ds::mtproto::parse_contact_search_result(
        search_response.take(), search_parsed, error));
    assert(search_parsed.my_results.size() == 2);
    assert(search_parsed.my_results[0].type ==
           tg3ds::mtproto::ApiPeerType::User);
    assert(search_parsed.my_results[0].id == 123);
    assert(search_parsed.my_results[1].type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert(search_parsed.my_results[1].id == 1000);
    assert(search_parsed.results.size() == 2);
    assert(search_parsed.results[0].type ==
           tg3ds::mtproto::ApiPeerType::Chat);
    assert(search_parsed.results[0].id == 999);
    assert(search_parsed.results[1].id == 777);
    assert(search_parsed.users.size() == 1);
    assert(search_parsed.users[0].title() == "Ada");
    assert(search_parsed.users[0].username == "ada");
    assert(search_parsed.chats.size() == 2);
    assert(search_parsed.chats[0].title == "Local group");
    assert(search_parsed.chats[1].title == "Global channel");
    assert(search_parsed.chats[1].broadcast);

    const std::vector<std::uint8_t> dialogs_request =
        tg3ds::mtproto::make_get_dialogs();
    tg3ds::mtproto::TlReader dialogs_request_reader(dialogs_request);
    assert(dialogs_request_reader.get_u32(constructor) &&
           constructor == 0xa0f4cb4fU);
    std::uint32_t flags = 0;
    assert(dialogs_request_reader.get_u32(flags) && flags == 2U);
    assert(dialogs_request_reader.get_i32(ignored) && ignored == 0);
    assert(dialogs_request_reader.get_i32(ignored) && ignored == 0);
    assert(dialogs_request_reader.get_i32(ignored) && ignored == 0);
    assert(dialogs_request_reader.get_u32(constructor) &&
           constructor == 0x7f3b18eaU);
    assert(dialogs_request_reader.get_i32(ignored) && ignored == 100);
    assert(dialogs_request_reader.get_i64(value) && value == 0);
    assert(dialogs_request_reader.remaining() == 0);

    tg3ds::mtproto::ApiInputPeer dialogs_offset;
    dialogs_offset.kind = tg3ds::mtproto::ApiPeerKind::Channel;
    dialogs_offset.user_id = 1000;
    dialogs_offset.access_hash = -1001;
    const std::vector<std::uint8_t> dialogs_page_request =
        tg3ds::mtproto::make_get_dialogs_page(
            1700000000, 44, dialogs_offset, 500, true);
    tg3ds::mtproto::TlReader dialogs_page_reader(dialogs_page_request);
    assert(dialogs_page_reader.get_u32(constructor) &&
           constructor == 0xa0f4cb4fU);
    assert(dialogs_page_reader.get_u32(flags) && flags == 3U);
    assert(dialogs_page_reader.get_i32(ignored) && ignored == 0);
    assert(dialogs_page_reader.get_i32(ignored) && ignored == 1700000000);
    assert(dialogs_page_reader.get_i32(ignored) && ignored == 44);
    assert(dialogs_page_reader.get_u32(constructor) &&
           constructor == 0x27bcbbfcU);
    assert(dialogs_page_reader.get_i64(value) && value == 1000);
    assert(dialogs_page_reader.get_i64(value) && value == -1001);
    assert(dialogs_page_reader.get_i32(ignored) && ignored == 100);
    assert(dialogs_page_reader.get_i64(value) && value == 0);
    assert(dialogs_page_reader.remaining() == 0);
    assert(tg3ds::mtproto::make_get_dialogs_page(
               0, 44, dialogs_offset, 100, true)
               .empty());

    const auto append_dialog = [](tg3ds::mtproto::TlWriter& writer,
                                  std::uint32_t peer_constructor,
                                  std::int64_t peer_id, bool with_draft) {
        writer.put_u32(0xfc89f7f3U);  // dialog (layer 224+)
        writer.put_u32(with_draft ? 2U : 0U);  // draft: flags.1
        writer.put_u32(peer_constructor);
        writer.put_i64(peer_id);
        writer.put_i32(44);  // top_message
        writer.put_i32(40);  // read_inbox_max_id
        writer.put_i32(44);  // read_outbox_max_id
        writer.put_i32(3);   // unread_count
        for (int field = 0; field < 3; ++field) {
            writer.put_i32(0);
        }
        writer.put_u32(0x99622c0cU);  // peerNotifySettings
        writer.put_u32(0);            // flags
        if (with_draft) {
            writer.put_u32(0x60fe3294U);  // draftMessage (current)
            writer.put_u32(0);            // flags
            writer.put_string("");       // text is deliberately ignored
            writer.put_i32(0);            // date
        }
    };
    tg3ds::mtproto::TlWriter dialogs_response;
    dialogs_response.put_u32(0x15ba6c40U);  // messages.dialogs
    dialogs_response.put_u32(0x1cb5c415U);
    dialogs_response.put_i32(3);
    append_dialog(dialogs_response, 0x59511722U, 123, true);  // peerUser
    append_dialog(dialogs_response, 0x36c6019aU, 999, false);  // peerChat
    append_dialog(dialogs_response, 0xa2a5371eU, 1000, false); // peerChannel
    // messages: the newest message of the private dialog
    dialogs_response.put_u32(0x1cb5c415U);
    dialogs_response.put_i32(1);
    dialogs_response.put_u32(0x7600b9d3U);  // message
    dialogs_response.put_u32(0);
    dialogs_response.put_u32(0);
    dialogs_response.put_i32(44);
    dialogs_response.put_u32(0x59511722U);  // peerUser 123
    dialogs_response.put_i64(123);
    dialogs_response.put_i32(1700000000);
    dialogs_response.put_string("Newest in dialog");
    // chats: an ordinary group and a read-only broadcast channel
    dialogs_response.put_u32(0x1cb5c415U);
    dialogs_response.put_i32(2);
    dialogs_response.put_u32(0x41cbf256U);  // chat
    dialogs_response.put_u32(0);            // flags
    dialogs_response.put_i64(999);
    dialogs_response.put_string("Project room");
    dialogs_response.put_u32(0x37c1011cU);  // chatPhotoEmpty
    dialogs_response.put_i32(4);            // participants_count
    dialogs_response.put_i32(1700000000);   // date
    dialogs_response.put_i32(1);            // version
    dialogs_response.put_u32(0xd49f34c6U);  // channel
    dialogs_response.put_u32((1U << 5U) | (1U << 13U));
    dialogs_response.put_u32(0);            // flags2
    dialogs_response.put_i64(1000);
    dialogs_response.put_i64(-1001);
    dialogs_response.put_string("Announcements");
    dialogs_response.put_u32(0x37c1011cU);  // chatPhotoEmpty
    dialogs_response.put_i32(1700000000);   // date
    // users: one full record with an access hash and a first name
    dialogs_response.put_u32(0x1cb5c415U);
    dialogs_response.put_i32(1);
    dialogs_response.put_u32(0xb1b8cc83U);  // user
    dialogs_response.put_u32(1U | 2U | (1U << 11U));  // access_hash, first_name, contact
    dialogs_response.put_u32(0);              // flags2
    dialogs_response.put_i64(123);
    dialogs_response.put_i64(777);
    dialogs_response.put_string("Ay\xc5\x9f" "e");

    tg3ds::mtproto::DialogsResult dialogs;
    error.clear();
    assert(tg3ds::mtproto::parse_dialogs_result(dialogs_response.take(), dialogs,
                                                 error));
    assert(!dialogs.not_modified);
    assert((dialogs.direct_user_ids == std::vector<std::int64_t>{123}));
    assert(dialogs.dialogs.size() == 3);
    assert(dialogs.dialogs[0].peer.type == tg3ds::mtproto::ApiPeerType::User);
    assert(dialogs.dialogs[0].peer.id == 123);
    assert(dialogs.dialogs[0].top_message == 44);
    assert(dialogs.dialogs[0].unread_count == 3);
    assert(dialogs.dialogs[0].read_inbox_max_id == 40);
    assert(dialogs.dialogs[1].peer.type == tg3ds::mtproto::ApiPeerType::Chat);
    assert(dialogs.dialogs[2].peer.type ==
           tg3ds::mtproto::ApiPeerType::Channel);
    assert(dialogs.chats.size() == 2);
    assert(dialogs.chats[0].peer.id == 999);
    assert(dialogs.chats[0].title == "Project room");
    assert(dialogs.chats[0].writable);
    assert(dialogs.chats[1].peer.id == 1000);
    assert(dialogs.chats[1].access_hash == -1001);
    assert(dialogs.chats[1].broadcast);
    assert(!dialogs.chats[1].writable);
    assert(dialogs.messages.size() == 1);
    assert(dialogs.messages[0].id == 44);
    assert(dialogs.messages[0].text == "Newest in dialog");
    assert(dialogs.users.size() == 1);
    assert(dialogs.users[0].id == 123);
    assert(dialogs.users[0].access_hash == 777);
    assert(dialogs.users[0].has_access_hash);
    assert(dialogs.users[0].contact);
    assert(dialogs.users[0].title() == "Ay\xc5\x9f" "e");

    tg3ds::mtproto::TlWriter dialogs_slice_response;
    dialogs_slice_response.put_u32(0x71e094f3U);  // messages.dialogsSlice
    dialogs_slice_response.put_i32(275);
    for (int vector = 0; vector < 4; ++vector) {
        dialogs_slice_response.put_u32(0x1cb5c415U);
        dialogs_slice_response.put_i32(0);
    }
    tg3ds::mtproto::DialogsResult dialogs_slice;
    error.clear();
    assert(tg3ds::mtproto::parse_dialogs_result(
        dialogs_slice_response.take(), dialogs_slice, error));
    assert(dialogs_slice.is_slice);
    assert(dialogs_slice.total_count == 275);
    assert(dialogs_slice.dialogs.empty());

    tg3ds::mtproto::TlWriter dialogs_not_modified_response;
    dialogs_not_modified_response.put_u32(0xf0e3e596U);  // messages.dialogsNotModified
    dialogs_not_modified_response.put_i32(0);
    tg3ds::mtproto::DialogsResult dialogs_not_modified;
    error.clear();
    assert(tg3ds::mtproto::parse_dialogs_result(
        dialogs_not_modified_response.take(), dialogs_not_modified, error));
    assert(dialogs_not_modified.not_modified);
    assert(!dialogs_not_modified.is_slice);
    assert(dialogs_not_modified.direct_user_ids.empty());

    const std::vector<std::uint8_t> top_peers_request =
        tg3ds::mtproto::make_get_top_peers();
    tg3ds::mtproto::TlReader top_request_reader(top_peers_request);
    assert(top_request_reader.get_u32(constructor) &&
           constructor == 0x973478b6U);
    assert(top_request_reader.get_u32(flags) && flags == 1U);
    assert(top_request_reader.get_i32(ignored) && ignored == 0);
    assert(top_request_reader.get_i32(ignored) && ignored == 12);
    assert(top_request_reader.get_i64(value) && value == 0);
    assert(top_request_reader.remaining() == 0);

    tg3ds::mtproto::TlWriter ranked_response;
    ranked_response.put_u32(0x70b772a8U);  // contacts.topPeers
    ranked_response.put_u32(0x1cb5c415U);
    ranked_response.put_i32(1);
    ranked_response.put_u32(0xfb834291U);  // topPeerCategoryPeers
    ranked_response.put_u32(0x0637b7edU);  // correspondents
    ranked_response.put_i32(1);
    ranked_response.put_u32(0x1cb5c415U);
    ranked_response.put_i32(1);
    ranked_response.put_u32(0xedcdc05bU);  // topPeer
    ranked_response.put_u32(0x59511722U);  // peerUser
    ranked_response.put_i64(123);
    ranked_response.put_i64(0);             // double rating bits
    ranked_response.put_u32(0x1cb5c415U);  // chats: empty
    ranked_response.put_i32(0);
    ranked_response.put_u32(0x1cb5c415U);  // users
    ranked_response.put_i32(1);
    ranked_response.put_u32(0xb1b8cc83U);  // user
    ranked_response.put_u32(1U);            // access_hash
    ranked_response.put_u32(0);
    ranked_response.put_i64(123);
    ranked_response.put_i64(-456);

    tg3ds::mtproto::TopPeersResult ranked;
    error.clear();
    assert(tg3ds::mtproto::parse_top_peers_result(ranked_response.take(),
                                                   ranked, error));
    assert(!ranked.disabled);
    assert((ranked.direct_user_ids == std::vector<std::int64_t>{123}));

    tg3ds::mtproto::TlWriter disabled_response;
    disabled_response.put_u32(0xb52c939dU);  // contacts.topPeersDisabled
    tg3ds::mtproto::TopPeersResult disabled;
    error.clear();
    assert(tg3ds::mtproto::parse_top_peers_result(disabled_response.take(),
                                                   disabled, error));
    assert(disabled.disabled);
    assert(disabled.direct_user_ids.empty());

    tg3ds::mtproto::TlWriter not_modified_response;
    not_modified_response.put_u32(0xde266ef5U);  // contacts.topPeersNotModified
    tg3ds::mtproto::TopPeersResult not_modified;
    error.clear();
    assert(tg3ds::mtproto::parse_top_peers_result(not_modified_response.take(),
                                                   not_modified, error));
    assert(not_modified.not_modified);
    assert(not_modified.direct_user_ids.empty());

    const tg3ds::mtproto::ApiInputPeer invalid{
        tg3ds::mtproto::ApiPeerKind::User, 123, 0};
    assert(tg3ds::mtproto::make_get_history_for_peer(invalid, 1).empty());
    assert(tg3ds::mtproto::make_send_message_to_peer(invalid, "no", 1).empty());

    const tg3ds::mtproto::ApiInputPeer group{
        tg3ds::mtproto::ApiPeerKind::Chat, 999, 0};
    const std::vector<std::uint8_t> group_history_request =
        tg3ds::mtproto::make_get_history_for_peer(group, 10);
    tg3ds::mtproto::TlReader group_history(group_history_request);
    assert(group_history.get_u32(constructor) && constructor == 0x4423e6c5U);
    assert(group_history.get_u32(constructor) && constructor == 0x35a95cb9U);
    assert(group_history.get_i64(value) && value == 999);

    const tg3ds::mtproto::ApiInputPeer channel{
        tg3ds::mtproto::ApiPeerKind::Channel, 1000, -1001};
    const std::vector<std::uint8_t> channel_send_request =
        tg3ds::mtproto::make_send_message_to_peer(channel, "hello", -77);
    tg3ds::mtproto::TlReader channel_send(channel_send_request);
    assert(channel_send.get_u32(constructor) && constructor == 0xfef48f62U);
    assert(channel_send.get_u32(flags) && flags == 0);
    assert(channel_send.get_u32(constructor) && constructor == 0x27bcbbfcU);
    assert(channel_send.get_i64(value) && value == 1000);
    assert(channel_send.get_i64(value) && value == -1001);

    const std::vector<std::uint8_t> channel_delete_request =
        tg3ds::mtproto::make_delete_message(channel, 45);
    tg3ds::mtproto::TlReader channel_delete(channel_delete_request);
    assert(channel_delete.get_u32(constructor) && constructor == 0x84c1fd4eU);
    assert(channel_delete.get_u32(constructor) && constructor == 0xf35aec28U);
    assert(channel_delete.get_i64(value) && value == 1000);
    assert(channel_delete.get_i64(value) && value == -1001);
    assert(channel_delete.get_u32(constructor) && constructor == 0x1cb5c415U);
    assert(channel_delete.get_i32(ignored) && ignored == 1);
    assert(channel_delete.get_i32(ignored) && ignored == 45);
    assert(channel_delete.remaining() == 0);
    const tg3ds::mtproto::ApiInputPeer invalid_channel{
        tg3ds::mtproto::ApiPeerKind::Channel, 1000, 0};
    assert(tg3ds::mtproto::make_delete_message(invalid_channel, 45).empty());

    const std::vector<std::uint8_t> channel_read_request =
        tg3ds::mtproto::make_read_history(channel, 44);
    tg3ds::mtproto::TlReader channel_read(channel_read_request);
    assert(channel_read.get_u32(constructor) && constructor == 0xcc104937U);
    assert(channel_read.get_u32(constructor) && constructor == 0xf35aec28U);
    assert(channel_read.get_i64(value) && value == 1000);
    assert(channel_read.get_i64(value) && value == -1001);
    assert(channel_read.get_i32(ignored) && ignored == 44);
    assert(channel_read.remaining() == 0);
}

void test_abridged() {
    const std::vector<std::uint8_t> payload(12, 0xa5);
    const std::vector<std::uint8_t> framed =
        tg3ds::mtproto::abridged_frame(payload);
    assert(framed.size() == 13 && framed[0] == 3);

    tg3ds::mtproto::AbridgedDecoder decoder;
    decoder.feed(framed.data(), 2);
    std::vector<std::uint8_t> decoded;
    assert(decoder.next_frame(decoded) ==
           tg3ds::mtproto::AbridgedReadResult::NeedMore);
    decoder.feed(framed.data() + 2, framed.size() - 2);
    assert(decoder.next(decoded) && decoded == payload);
    assert(decoder.buffered() == 0);

    const std::vector<std::uint8_t> large(127 * 4, 0x5a);
    const std::vector<std::uint8_t> large_frame =
        tg3ds::mtproto::abridged_frame(large);
    assert(large_frame.size() == large.size() + 4);
    assert(large_frame[0] == 0x7f && large_frame[1] == 0x7f);

    tg3ds::mtproto::AbridgedDecoder invalid_header;
    const std::uint8_t high_bit_header[] = {0x80};
    invalid_header.feed(high_bit_header, sizeof(high_bit_header));
    assert(invalid_header.next_frame(decoded) ==
           tg3ds::mtproto::AbridgedReadResult::Invalid);
    assert(invalid_header.failed());

    tg3ds::mtproto::AbridgedDecoder empty_frame;
    const std::uint8_t zero_words[] = {0x7f, 0, 0, 0};
    empty_frame.feed(zero_words, sizeof(zero_words));
    assert(empty_frame.next_frame(decoded) ==
           tg3ds::mtproto::AbridgedReadResult::Invalid);

    tg3ds::mtproto::AbridgedDecoder capped(16);
    const std::uint8_t declared_large[] = {5};
    const std::vector<std::uint8_t> too_large(20, 0);
    capped.feed(declared_large, sizeof(declared_large));
    capped.feed(too_large);
    assert(capped.failed());
}

void test_message_container() {
    const std::int64_t first_message_id = (1700000200LL << 32) | 1;
    const std::int64_t second_message_id = first_message_id + 4;
    const std::int64_t container_message_id = second_message_id + 4;
    const std::vector<std::uint8_t> first_body = {0x11, 0, 0, 0};
    const std::vector<std::uint8_t> second_body = {0x22, 0, 0, 0};

    const auto make_container =
        [&](std::int64_t first_id, std::int32_t first_size,
            const std::vector<std::uint8_t>& first_payload,
            std::int64_t second_id, std::int32_t count,
            bool trailing_byte) {
            tg3ds::mtproto::TlWriter writer;
            writer.put_u32(tg3ds::mtproto::kMsgContainerConstructor);
            writer.put_i32(count);
            if (count > 0) {
                writer.put_i64(first_id);
                writer.put_i32(1);
                writer.put_i32(first_size);
                writer.put_raw(first_payload);
            }
            if (count > 1) {
                writer.put_i64(second_id);
                writer.put_i32(0);
                writer.put_i32(static_cast<std::int32_t>(second_body.size()));
                writer.put_raw(second_body);
            }
            std::vector<std::uint8_t> result = writer.take();
            if (trailing_byte) {
                result.push_back(0xff);
            }
            return result;
        };

    std::string error;
    std::vector<tg3ds::mtproto::ContainerMessage> messages;
    assert(tg3ds::mtproto::parse_message_container(
        container_message_id,
        make_container(first_message_id,
                       static_cast<std::int32_t>(first_body.size()), first_body,
                       second_message_id, 2, false),
        messages, error));
    assert(error.empty());
    assert(messages.size() == 2);
    assert(messages[0].message_id == first_message_id);
    assert(messages[0].sequence_number == 1);
    assert(messages[0].body == first_body);
    assert(messages[1].message_id == second_message_id);
    assert(messages[1].sequence_number == 0);
    assert(messages[1].body == second_body);

    assert(!tg3ds::mtproto::parse_message_container(
        container_message_id - 1,
        make_container(first_message_id,
                       static_cast<std::int32_t>(first_body.size()), first_body,
                       second_message_id, 2, false),
        messages, error));
    assert(!tg3ds::mtproto::parse_message_container(
        container_message_id,
        make_container(container_message_id,
                       static_cast<std::int32_t>(first_body.size()), first_body,
                       second_message_id, 2, false),
        messages, error));
    assert(!tg3ds::mtproto::parse_message_container(
        container_message_id,
        make_container(first_message_id, 3, {0x11, 0, 0}, second_message_id,
                       2, false),
        messages, error));
    assert(!tg3ds::mtproto::parse_message_container(
        container_message_id,
        make_container(first_message_id,
                       static_cast<std::int32_t>(first_body.size()), first_body,
                       first_message_id, 2, false),
        messages, error));
    assert(!tg3ds::mtproto::parse_message_container(
        container_message_id,
        make_container(first_message_id,
                       static_cast<std::int32_t>(first_body.size()), first_body,
                       second_message_id, 2, true),
        messages, error));
    assert(!tg3ds::mtproto::parse_message_container(
        container_message_id,
        make_container(first_message_id,
                       static_cast<std::int32_t>(first_body.size()), first_body,
                       second_message_id,
                       static_cast<std::int32_t>(
                           tg3ds::mtproto::kMaxContainerMessages + 1),
                       false),
        messages, error));
}

void test_crypto_vector() {
    tg3ds::mtproto::AuthKey auth_key{};
    for (std::size_t i = 0; i < auth_key.size(); ++i) {
        auth_key[i] = static_cast<std::uint8_t>(i);
    }
    std::vector<std::uint8_t> plaintext(64);
    for (std::size_t i = 0; i < plaintext.size(); ++i) {
        plaintext[i] = static_cast<std::uint8_t>(i * 7 + 3);
    }

    const auto expected_auth_id =
        array_from_hex<8>("32d1586ea457dfc8");
    const auto expected_msg_key =
        array_from_hex<16>("2caeff69eac67b81810622b660da7a5c");
    const auto expected_key = array_from_hex<32>(
        "b0044862397094944c693184ea10ca6d"
        "8f4acb669c9e82500ae87e34d69a640f");
    const auto expected_iv = array_from_hex<32>(
        "15bbcb73f4f81ae18b74495a9a49d6d"
        "860d065c0a2fc0433e275b73ad82c1807");
    const std::vector<std::uint8_t> expected_cipher = from_hex(
        "7d9dc3b66f1c33c8ecaf2db029f57e46"
        "7f59cec277c75fd82caa1cd5d2badcd6"
        "e636decf5df40adb1d53959c1fc293e6"
        "38b5be91503b97351a132baa0b810725");

    assert(tg3ds::mtproto::derive_auth_key_id(auth_key) == expected_auth_id);
    const auto msg_key =
        tg3ds::mtproto::derive_msg_key(auth_key, plaintext, true);
    assert(msg_key == expected_msg_key);
    const auto material =
        tg3ds::mtproto::derive_aes_material(auth_key, msg_key, true);
    assert(material.key == expected_key && material.iv == expected_iv);

    std::vector<std::uint8_t> ciphertext;
    assert(tg3ds::mtproto::aes_ige_encrypt(
        material.key, material.iv, plaintext, ciphertext));
    assert(ciphertext == expected_cipher);
    std::vector<std::uint8_t> decrypted;
    assert(tg3ds::mtproto::aes_ige_decrypt(
        material.key, material.iv, ciphertext, decrypted));
    assert(decrypted == plaintext);
}

void test_session_state() {
    tg3ds::mtproto::SessionState state;
    state.reset(0x12345678);
    assert(state.initialized());
    const std::int64_t first_id = state.next_outgoing_message_id(1700000000123456LL);
    const std::int64_t second_id = state.next_outgoing_message_id(1700000000123456LL);
    assert((first_id & 3) == 0 && second_id > first_id);
    assert(state.next_sequence_number(false) == 0);
    assert(state.next_sequence_number(true) == 1);
    assert(state.next_sequence_number(false) == 2);
    assert(state.next_sequence_number(true) == 3);
    const std::int64_t incoming_id = (1700000001LL << 32) | 1;
    assert(state.classify_incoming_message_id(incoming_id) ==
           tg3ds::mtproto::IncomingMessageIdDisposition::Accepted);
    assert(state.accept_incoming_message_id(incoming_id) ==
           tg3ds::mtproto::IncomingMessageIdDisposition::Accepted);
    assert(state.accept_incoming_message_id(incoming_id + 8) ==
           tg3ds::mtproto::IncomingMessageIdDisposition::Accepted);
    // Server messages may arrive out of order. The protocol keeps a window,
    // rather than requiring the next packet to exceed the latest one.
    assert(state.accept_incoming_message_id(incoming_id + 4) ==
           tg3ds::mtproto::IncomingMessageIdDisposition::Accepted);
    assert(state.accept_incoming_message_id(incoming_id) ==
           tg3ds::mtproto::IncomingMessageIdDisposition::DuplicateOrStale);
    assert(state.classify_incoming_message_id(incoming_id) ==
           tg3ds::mtproto::IncomingMessageIdDisposition::DuplicateOrStale);
    assert(state.accept_incoming_message_id((1700000002LL << 32)) ==
           tg3ds::mtproto::IncomingMessageIdDisposition::Invalid);
    state.update_time_offset_from_server_message_id(
        (1700000010LL << 32) | 1, 1700000000123456LL);
    assert(state.time_offset_seconds == 10);

    // A server clock correction must be able to lower the next outgoing id.
    // Start a new MTProto session, not a new Telegram login: salt and time
    // correction are still valid, but replay/sequence state belongs to the
    // rejected session and has to disappear.
    state.server_salt = 0x0102030405060708LL;
    state.last_outgoing_message_id = (1800000000LL << 32);
    state.accept_incoming_message_id((1700000011LL << 32) | 1);
    state.content_sequence = 42;
    state.restart_preserving_transport_state(0x87654321);
    assert(state.session_id == 0x87654321);
    assert(state.server_salt == 0x0102030405060708LL);
    assert(state.time_offset_seconds == 10);
    assert(state.last_outgoing_message_id == 0);
    assert(state.incoming_message_id_count == 0);
    assert(std::all_of(state.incoming_message_ids.begin(),
                       state.incoming_message_ids.end(),
                       [](std::int64_t value) { return value == 0; }));
    assert(state.content_sequence == 0);
    const std::int64_t corrected_id =
        state.next_outgoing_message_id(1700000000123456LL);
    assert(corrected_id < (1800000000LL << 32));

    tg3ds::mtproto::AuthKeyId key_id{};
    for (std::size_t i = 0; i < key_id.size(); ++i) {
        key_id[i] = static_cast<std::uint8_t>(0x10U + i);
    }
    const std::string path = "/tmp/telegram-3ds-session-state-unit.tgs";
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
    std::string error;
    assert(tg3ds::mtproto::save_session_state(path, key_id, state, error));

    tg3ds::mtproto::SessionState restored;
    assert(tg3ds::mtproto::load_session_state(path, key_id, restored, error) ==
           tg3ds::mtproto::SessionStateLoadStatus::Loaded);
    assert(restored.session_id == state.session_id);
    assert(restored.server_salt == state.server_salt);
    assert(restored.time_offset_seconds == state.time_offset_seconds);
    assert(restored.last_outgoing_message_id == state.last_outgoing_message_id);
    assert(restored.incoming_message_ids == state.incoming_message_ids);
    assert(restored.incoming_message_id_count ==
           state.incoming_message_id_count);
    assert(restored.content_sequence == state.content_sequence);

    // Runtime state is rewritten after traffic changes the salt, sequence, or
    // replay window. Verify that the replacement path exposes only the latest
    // complete record to the next launch.
    state.server_salt = 0x112233445566778LL;
    state.time_offset_seconds = -21;
    state.last_outgoing_message_id += 12;
    state.accept_incoming_message_id((1700000003LL << 32) | 1);
    state.content_sequence += 4;
    assert(tg3ds::mtproto::save_session_state(path, key_id, state, error));
    restored = {};
    assert(tg3ds::mtproto::load_session_state(path, key_id, restored, error) ==
           tg3ds::mtproto::SessionStateLoadStatus::Loaded);
    assert(restored.session_id == state.session_id);
    assert(restored.server_salt == state.server_salt);
    assert(restored.time_offset_seconds == state.time_offset_seconds);
    assert(restored.last_outgoing_message_id == state.last_outgoing_message_id);
    assert(restored.incoming_message_ids == state.incoming_message_ids);
    assert(restored.incoming_message_id_count ==
           state.incoming_message_id_count);
    assert(restored.content_sequence == state.content_sequence);

    tg3ds::mtproto::AuthKeyId other_key = key_id;
    other_key[0] ^= 0xffU;
    assert(tg3ds::mtproto::load_session_state(path, other_key, restored,
                                               error) ==
           tg3ds::mtproto::SessionStateLoadStatus::Invalid);
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
}

void test_account_session_store() {
    const std::string path = "/tmp/telegram-3ds-account-session-unit.tgs";
    std::string error;
    assert(tg3ds::clear_session_files(path, error));

    tg3ds::SessionData first;
    first.dc_id = 2;
    first.port = 443;
    first.api_id = 123456;
    first.user_id = 987654321;
    first.server_address = "149.154.167.40";
    for (std::size_t index = 0; index < first.auth_key.size(); ++index) {
        first.auth_key[index] = static_cast<std::uint8_t>(index ^ 0x5aU);
    }
    assert(tg3ds::save_session(path, first, error));

    tg3ds::SessionData restored;
    tg3ds::SessionLoadStatus status =
        tg3ds::SessionLoadStatus::RecoveredBackup;
    assert(tg3ds::load_session(path, restored, error, &status));
    assert(status == tg3ds::SessionLoadStatus::Loaded);
    assert(restored.dc_id == first.dc_id);
    assert(restored.port == first.port);
    assert(restored.api_id == first.api_id);
    assert(restored.user_id == first.user_id);
    assert(restored.server_address == first.server_address);
    assert(restored.auth_key == first.auth_key);

    tg3ds::SessionData second = first;
    second.dc_id = 4;
    second.server_address = "149.154.167.91";
    second.auth_key[0] ^= 0xffU;
    assert(tg3ds::save_session(path, second, error));

    // Simulate an interrupted/corrupted latest generation. The previous
    // complete account must be restored automatically and made primary.
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        assert(output);
        output.write("bad", 3);
        output.flush();
        assert(output);
    }
    restored = {};
    status = tg3ds::SessionLoadStatus::Loaded;
    assert(tg3ds::load_session(path, restored, error, &status));
    assert(status == tg3ds::SessionLoadStatus::RecoveredBackup);
    assert(restored.dc_id == first.dc_id);
    assert(restored.server_address == first.server_address);
    assert(restored.auth_key == first.auth_key);

    restored = {};
    status = tg3ds::SessionLoadStatus::RecoveredBackup;
    assert(tg3ds::load_session(path, restored, error, &status));
    assert(status == tg3ds::SessionLoadStatus::Loaded);
    assert(restored.auth_key == first.auth_key);

    // Logout must remove every recoverable generation; otherwise deleting
    // only the primary file would silently sign the user back in.
    assert(tg3ds::clear_session_files(path, error));
    restored = {};
    assert(!tg3ds::load_session(path, restored, error));
    assert(error == "session.tgs not found");
}

void test_legacy_session_state_migration() {
    constexpr std::array<std::uint8_t, 8> kMagic = {
        'T', 'G', '3', 'D', 'S', 'S', 'T', '1'};
    constexpr std::uint32_t kLegacyVersion = 1;
    const std::string path = "/tmp/telegram-3ds-session-state-v1-unit.tgs";
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());

    tg3ds::mtproto::AuthKeyId key_id{};
    for (std::size_t index = 0; index < key_id.size(); ++index) {
        key_id[index] = static_cast<std::uint8_t>(0x40U + index);
    }
    const std::int64_t session_id = 0x102030405060708LL;
    const std::int64_t server_salt = 0x0a0b0c0d0e0f101LL;
    const std::int64_t time_offset = -17;
    const std::int64_t last_outgoing_id = (1700000100LL << 32);
    const std::int64_t legacy_last_incoming_id =
        (1700000101LL << 32) | 1;
    const std::uint32_t content_sequence = 23;

    std::vector<std::uint8_t> data;
    data.insert(data.end(), kMagic.begin(), kMagic.end());
    append_le(data, kLegacyVersion);
    data.insert(data.end(), key_id.begin(), key_id.end());
    append_le(data, session_id);
    append_le(data, server_salt);
    append_le(data, time_offset);
    append_le(data, last_outgoing_id);
    append_le(data, legacy_last_incoming_id);
    append_le(data, content_sequence);
    append_le(data, std::uint32_t{0});
    assert(data.size() == 68);

    tg3ds::mtproto::Sha256Digest digest{};
    assert(tg3ds::mtproto::sha256_digest(data.data(), data.size(), digest));
    data.insert(data.end(), digest.begin(), digest.end());
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        assert(output);
        output.write(reinterpret_cast<const char*>(data.data()),
                     static_cast<std::streamsize>(data.size()));
        output.flush();
        assert(output);
    }

    tg3ds::mtproto::SessionState restored;
    std::string error;
    assert(tg3ds::mtproto::load_session_state(path, key_id, restored, error) ==
           tg3ds::mtproto::SessionStateLoadStatus::Loaded);
    assert(error.empty());
    assert(restored.session_id == session_id);
    assert(restored.server_salt == server_salt);
    assert(restored.time_offset_seconds == time_offset);
    assert(restored.last_outgoing_message_id == last_outgoing_id);
    assert(restored.incoming_message_id_count == 1);
    assert(restored.incoming_message_ids[0] == legacy_last_incoming_id);
    assert(std::all_of(restored.incoming_message_ids.begin() + 1,
                       restored.incoming_message_ids.end(),
                       [](std::int64_t value) { return value == 0; }));
    assert(restored.content_sequence == content_sequence);
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
}

void test_session_state_load_is_non_destructive() {
    const std::string path = "/tmp/telegram-3ds-session-state-invalid.tgs";
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());

    tg3ds::mtproto::AuthKeyId key_id{};
    key_id.fill(0x7aU);
    tg3ds::mtproto::SessionState original;
    original.reset(0x11223344);
    original.server_salt = 0x55667788;
    original.time_offset_seconds = -9;
    original.last_outgoing_message_id = (1700000900LL << 32);
    original.accept_incoming_message_id((1700000901LL << 32) | 1);
    original.content_sequence = 17;
    const tg3ds::mtproto::SessionState expected = original;

    std::string error;
    assert(tg3ds::mtproto::load_session_state(path, key_id, original, error) ==
           tg3ds::mtproto::SessionStateLoadStatus::Missing);
    assert(original.session_id == expected.session_id);
    assert(original.server_salt == expected.server_salt);
    assert(original.time_offset_seconds == expected.time_offset_seconds);
    assert(original.last_outgoing_message_id == expected.last_outgoing_message_id);
    assert(original.incoming_message_ids == expected.incoming_message_ids);
    assert(original.incoming_message_id_count ==
           expected.incoming_message_id_count);
    assert(original.content_sequence == expected.content_sequence);

    {
        const std::array<std::uint8_t, 3> malformed = {0x01, 0x02, 0x03};
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        assert(output);
        output.write(reinterpret_cast<const char*>(malformed.data()),
                     static_cast<std::streamsize>(malformed.size()));
        output.flush();
        assert(output);
    }
    assert(tg3ds::mtproto::load_session_state(path, key_id, original, error) ==
           tg3ds::mtproto::SessionStateLoadStatus::Invalid);
    assert(original.session_id == expected.session_id);
    assert(original.server_salt == expected.server_salt);
    assert(original.time_offset_seconds == expected.time_offset_seconds);
    assert(original.last_outgoing_message_id == expected.last_outgoing_message_id);
    assert(original.incoming_message_ids == expected.incoming_message_ids);
    assert(original.incoming_message_id_count ==
           expected.incoming_message_id_count);
    assert(original.content_sequence == expected.content_sequence);

    const std::string unreadable_directory =
        "/tmp/telegram-3ds-session-state-denied";
    const std::string unreadable_path = unreadable_directory + "/state.tgs";
    std::remove(unreadable_path.c_str());
    std::remove(unreadable_directory.c_str());
    assert(::mkdir(unreadable_directory.c_str(), 0700) == 0);
    {
        std::ofstream output(unreadable_path, std::ios::binary | std::ios::trunc);
        assert(output);
        output.put('x');
        output.flush();
        assert(output);
    }
    assert(::chmod(unreadable_directory.c_str(), 0000) == 0);
    assert(tg3ds::mtproto::load_session_state(unreadable_path, key_id,
                                               original, error) ==
           tg3ds::mtproto::SessionStateLoadStatus::Unreadable);
    assert(::chmod(unreadable_directory.c_str(), 0700) == 0);
    assert(std::remove(unreadable_path.c_str()) == 0);
    assert(std::remove(unreadable_directory.c_str()) == 0);
    assert(original.session_id == expected.session_id);
    assert(original.server_salt == expected.server_salt);
    assert(original.time_offset_seconds == expected.time_offset_seconds);
    assert(original.last_outgoing_message_id == expected.last_outgoing_message_id);
    assert(original.incoming_message_ids == expected.incoming_message_ids);
    assert(original.incoming_message_id_count == expected.incoming_message_id_count);
    assert(original.content_sequence == expected.content_sequence);
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
}

void test_envelope() {
    tg3ds::SessionData session;
    for (std::size_t i = 0; i < session.auth_key.size(); ++i) {
        session.auth_key[i] = static_cast<std::uint8_t>(i * 3U + 1U);
    }

    tg3ds::mtproto::OutgoingEnvelope envelope;
    envelope.server_salt = 0x102030405060708LL;
    envelope.session_id = 0x11223344556677LL;
    envelope.message_id = 0x123456780LL;
    envelope.sequence_number = 1;
    envelope.body = {0x78, 0x56, 0x34, 0x12};

    std::vector<std::uint8_t> packet;
    std::string error;
    assert(tg3ds::mtproto::encrypt_envelope(
        session, envelope, deterministic_random, packet, error));
    assert(packet.size() > 24 && (packet.size() - 24) % 16 == 0);

    std::vector<std::uint8_t> same_packet;
    assert(tg3ds::mtproto::encrypt_envelope(
        session, envelope, deterministic_random, same_packet, error));
    assert(packet == same_packet);

    envelope.body.push_back(0xff);
    assert(!tg3ds::mtproto::encrypt_envelope(
        session, envelope, deterministic_random, packet, error));
    envelope.body.pop_back();
    assert(!tg3ds::mtproto::encrypt_envelope(
        session, envelope, failing_random, packet, error));
}

void test_native_auth_protocol() {
    using tg3ds::mtproto::AuthPassword;
    using tg3ds::mtproto::AuthSentCode;
    using tg3ds::mtproto::TlReader;
    using tg3ds::mtproto::TlWriter;

    const std::string api_hash(32, 'a');
    std::uint32_t constructor = 0;
    std::int32_t api_id = 0;
    std::string phone;
    std::string hash;
    const std::vector<std::uint8_t> export_token =
        tg3ds::mtproto::make_auth_export_login_token(23596623, api_hash);
    TlReader export_reader(export_token);
    assert(export_reader.get_u32(constructor) && constructor == 0xb7e085feU);
    assert(export_reader.get_i32(api_id) && api_id == 23596623);
    assert(export_reader.get_string(hash) && hash == api_hash);
    assert(export_reader.get_u32(constructor) && constructor == 0x1cb5c415U);
    std::int32_t vector_count = -1;
    assert(export_reader.get_i32(vector_count) && vector_count == 0);
    assert(export_reader.remaining() == 0);

    const std::vector<std::uint8_t> raw_token = {0x00, 0x01, 0x02};
    assert(tg3ds::mtproto::auth_login_token_url(raw_token) ==
           "tg://login?token=AAEC");
    const std::vector<std::uint8_t> import_token =
        tg3ds::mtproto::make_auth_import_login_token(raw_token);
    TlReader import_reader(import_token);
    std::vector<std::uint8_t> read_token;
    assert(import_reader.get_u32(constructor) && constructor == 0x95ac5ce4U);
    assert(import_reader.get_bytes(read_token) && read_token == raw_token);
    assert(import_reader.remaining() == 0);

    TlWriter login_token_writer;
    login_token_writer.put_u32(0x629f1980U);
    login_token_writer.put_i32(1900000000);
    login_token_writer.put_bytes(raw_token);
    tg3ds::mtproto::AuthLoginToken login_token;
    std::string error;
    assert(tg3ds::mtproto::parse_auth_login_token(
        login_token_writer.take(), login_token, error));
    assert(login_token.kind ==
           tg3ds::mtproto::AuthLoginTokenKind::Token);
    assert(login_token.expires == 1900000000);
    assert(login_token.token == raw_token);

    TlWriter migrate_token_writer;
    migrate_token_writer.put_u32(0x068e9916U);
    migrate_token_writer.put_i32(4);
    migrate_token_writer.put_bytes(raw_token);
    assert(tg3ds::mtproto::parse_auth_login_token(
        migrate_token_writer.take(), login_token, error));
    assert(login_token.kind ==
           tg3ds::mtproto::AuthLoginTokenKind::MigrateTo);
    assert(login_token.dc_id == 4);
    assert(login_token.token == raw_token);

    TlWriter success_token_writer;
    success_token_writer.put_u32(0x390d5c5eU);
    success_token_writer.put_u32(0x2ea2c0d4U);  // auth.authorization
    success_token_writer.put_u32(0);            // flags
    success_token_writer.put_u32(
        tg3ds::mtproto::tl_schema::ctor::userEmpty);
    success_token_writer.put_i64(424242);
    assert(tg3ds::mtproto::parse_auth_login_token(
        success_token_writer.take(), login_token, error));
    assert(login_token.kind ==
           tg3ds::mtproto::AuthLoginTokenKind::Success);
    assert(login_token.user_id == 424242);

    TlWriter config_writer;
    config_writer.put_u32(0xcc1a241eU);
    config_writer.put_u32(0);          // flags
    config_writer.put_i32(1700000000); // date
    config_writer.put_i32(1700003600); // expires
    config_writer.put_u32(0xbc799737U); // boolFalse: production
    config_writer.put_i32(2);          // this_dc
    config_writer.put_u32(0x1cb5c415U);
    config_writer.put_i32(2);
    config_writer.put_u32(0x18b7a10dU);
    config_writer.put_u32(0);
    config_writer.put_i32(4);
    config_writer.put_string("149.154.167.91");
    config_writer.put_i32(443);
    config_writer.put_u32(0x18b7a10dU);
    config_writer.put_u32(1U << 1U);  // media-only
    config_writer.put_i32(4);
    config_writer.put_string("149.154.167.92");
    config_writer.put_i32(443);
    config_writer.put_string("apv3.stel.com");
    for (int field = 0; field < 17; ++field) config_writer.put_i32(1);
    for (int field = 0; field < 4; ++field) config_writer.put_i32(1);
    config_writer.put_string("https://t.me/");
    for (int field = 0; field < 3; ++field) config_writer.put_i32(1);
    std::vector<tg3ds::mtproto::AuthDcOption> dc_options;
    assert(tg3ds::mtproto::parse_auth_dc_options(
        config_writer.take(), dc_options, error));
    assert(dc_options.size() == 2);
    assert(dc_options[0].dc_id == 4);
    assert(dc_options[0].address == "149.154.167.91");
    assert(dc_options[0].port == 443);
    assert(!dc_options[0].media_only);
    assert(dc_options[1].media_only);

    const std::vector<std::uint8_t> export_authorization =
        tg3ds::mtproto::make_auth_export_authorization(4);
    TlReader export_authorization_reader(export_authorization);
    assert(export_authorization_reader.get_u32(constructor) &&
           constructor == 0xe5bfffcdU);
    std::int32_t target_dc = 0;
    assert(export_authorization_reader.get_i32(target_dc) && target_dc == 4);
    assert(export_authorization_reader.remaining() == 0);

    const std::vector<std::uint8_t> authorization_bytes = {7, 8, 9, 10};
    const std::vector<std::uint8_t> import_authorization =
        tg3ds::mtproto::make_auth_import_authorization(
            424242, authorization_bytes);
    TlReader import_authorization_reader(import_authorization);
    std::int64_t authorization_id = 0;
    std::vector<std::uint8_t> parsed_authorization_bytes;
    assert(import_authorization_reader.get_u32(constructor) &&
           constructor == 0xa57a7dadU);
    assert(import_authorization_reader.get_i64(authorization_id) &&
           authorization_id == 424242);
    assert(import_authorization_reader.get_bytes(parsed_authorization_bytes) &&
           parsed_authorization_bytes == authorization_bytes);
    assert(import_authorization_reader.remaining() == 0);

    TlWriter exported_authorization_writer;
    exported_authorization_writer.put_u32(0xb434e2b8U);
    exported_authorization_writer.put_i64(424242);
    exported_authorization_writer.put_bytes(authorization_bytes);
    tg3ds::mtproto::AuthExportedAuthorization exported_authorization;
    assert(tg3ds::mtproto::parse_auth_exported_authorization(
        exported_authorization_writer.take(), exported_authorization, error));
    assert(exported_authorization.id == 424242);
    assert(exported_authorization.bytes == authorization_bytes);
    assert(!tg3ds::mtproto::parse_auth_exported_authorization(
        {0, 0, 0, 0}, exported_authorization, error));

    const std::vector<std::uint8_t> send_code =
        tg3ds::mtproto::make_auth_send_code("+90 555 111 22 33", 23596623,
                                            api_hash);
    TlReader send_reader(send_code);
    std::uint32_t settings = 0;
    assert(send_reader.get_u32(constructor) && constructor == 0xa677244fU);
    // Both requests normalize UI formatting to the same wire phone.
    assert(send_reader.get_string(phone) && phone == "905551112233");
    assert(send_reader.get_i32(api_id) && api_id == 23596623);
    assert(send_reader.get_string(hash) && hash == api_hash);
    assert(send_reader.get_u32(settings) && settings == 0xad253d78U);
    assert(send_reader.get_u32(settings) && settings == 0);
    assert(send_reader.remaining() == 0);

    const std::vector<std::uint8_t> sign_in =
        tg3ds::mtproto::make_auth_sign_in("+905551112233", "code-hash", "12345");
    TlReader sign_reader(sign_in);
    std::uint32_t flags = 0;
    assert(sign_reader.get_u32(constructor) && constructor == 0x8d52a951U);
    assert(sign_reader.get_u32(flags) && flags == 1);
    assert(sign_reader.get_string(phone) && phone == "905551112233");
    assert(sign_reader.get_string(hash) && hash == "code-hash");
    assert(sign_reader.get_string(phone) && phone == "12345");
    assert(sign_reader.remaining() == 0);

    TlWriter sent_writer;
    sent_writer.put_u32(tg3ds::mtproto::tl_schema::ctor::auth_sentCode);
    sent_writer.put_u32(1U << 2U);  // timeout is present
    sent_writer.put_u32(0xc000bba2U);  // auth.sentCodeTypeSms
    sent_writer.put_i32(5);
    sent_writer.put_string("phone-code-hash");
    sent_writer.put_i32(120);
    AuthSentCode sent;
    error.clear();
    assert(tg3ds::mtproto::parse_auth_sent_code(sent_writer.take(), sent,
                                                error));
    assert(sent.phone_code_hash == "phone-code-hash");
    assert(sent.timeout == 120);
    assert(!sent.already_authorized);
    assert(sent.user_id == 0);
    assert(error.empty());

    TlWriter authorized_writer;
    authorized_writer.put_u32(
        tg3ds::mtproto::tl_schema::ctor::auth_sentCodeSuccess);
    authorized_writer.put_u32(tg3ds::mtproto::tl_schema::ctor::auth_authorization);
    authorized_writer.put_u32(0);  // auth.authorization flags
    authorized_writer.put_u32(tg3ds::mtproto::tl_schema::ctor::userEmpty);
    authorized_writer.put_i64(424242);
    AuthSentCode authorized;
    assert(tg3ds::mtproto::parse_auth_sent_code(authorized_writer.take(),
                                                authorized, error));
    assert(authorized.already_authorized);
    assert(authorized.user_id == 424242);

    TlWriter authorization_writer;
    authorization_writer.put_u32(
        tg3ds::mtproto::tl_schema::ctor::auth_authorization);
    authorization_writer.put_u32(0);
    authorization_writer.put_u32(tg3ds::mtproto::tl_schema::ctor::userEmpty);
    authorization_writer.put_i64(987654);
    std::int64_t user_id = 0;
    assert(tg3ds::mtproto::parse_auth_authorization(
        authorization_writer.take(), user_id, error));
    assert(user_id == 987654);

    // A password-free account still returns the mandatory new KDF objects;
    // the parser must consume them and let the controller finish login.
    TlWriter password_writer;
    password_writer.put_u32(tg3ds::mtproto::tl_schema::ctor::account_password);
    password_writer.put_u32(0);
    password_writer.put_u32(tg3ds::mtproto::tl_schema::ctor::passwordKdfAlgoUnknown);
    password_writer.put_u32(0x004a8537U);  // securePasswordKdfAlgoUnknown
    password_writer.put_bytes({});
    AuthPassword password;
    const std::vector<std::uint8_t> password_body = password_writer.take();
    assert(tg3ds::mtproto::parse_auth_password(password_body, password, error));
    assert(!password.has_password);

    // Telegram may wrap account.getPassword in gzip_packed. The auth parser
    // must unwrap it before walking the account.Password object.
    TlWriter compressed_password_writer;
    compressed_password_writer.put_u32(0x3072cfa1U);
    compressed_password_writer.put_bytes(gzip_compress(password_body));
    AuthPassword compressed_password;
    assert(tg3ds::mtproto::parse_auth_password(
        compressed_password_writer.take(), compressed_password, error));
    assert(!compressed_password.has_password);

    // account.Password carries both the active KDF and the KDF Telegram will
    // use for a future password change. They are allowed to have different
    // salts. Only current_algo belongs in auth.checkPassword.
    TlWriter two_step_writer;
    two_step_writer.put_u32(
        tg3ds::mtproto::tl_schema::ctor::account_password);
    two_step_writer.put_u32(1U << 2U);  // has_password/current_algo fields
    two_step_writer.put_u32(
        tg3ds::mtproto::tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow);
    two_step_writer.put_bytes({0x10, 0x11});  // current salt1
    two_step_writer.put_bytes({0x20, 0x21});  // current salt2
    two_step_writer.put_i32(3);
    two_step_writer.put_bytes({0x30, 0x31});  // current p
    two_step_writer.put_bytes({0x40, 0x41});  // current srp_B
    two_step_writer.put_i64(-7);              // negative TL long is valid
    two_step_writer.put_u32(
        tg3ds::mtproto::tl_schema::ctor::passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow);
    two_step_writer.put_bytes({0xa0});       // new salt1, must be ignored
    two_step_writer.put_bytes({0xb0});       // new salt2, must be ignored
    two_step_writer.put_i32(5);               // new g, must be ignored
    two_step_writer.put_bytes({0xc0});       // new p, must be ignored
    two_step_writer.put_u32(0x004a8537U);    // securePasswordKdfAlgoUnknown
    two_step_writer.put_bytes({});            // secure_random
    AuthPassword two_step;
    assert(tg3ds::mtproto::parse_auth_password(
        two_step_writer.take(), two_step, error));
    assert(two_step.has_password);
    assert(two_step.srp_id == -7);
    assert(two_step.g == 3);
    assert(two_step.salt1 == std::vector<std::uint8_t>({0x10, 0x11}));
    assert(two_step.salt2 == std::vector<std::uint8_t>({0x20, 0x21}));
    assert(two_step.p == std::vector<std::uint8_t>({0x30, 0x31}));
    assert(two_step.srp_B == std::vector<std::uint8_t>({0x40, 0x41}));
}

void test_clear_cache_rejects_late_history() {
    tg3ds::app::AppControllerTestAccess::clear_cache_rejects_late_history();
}

void test_retention_rejects_late_history() {
    tg3ds::app::AppControllerTestAccess::retention_rejects_late_history();
}

void test_hidden_channel_range_filters_late_history() {
    tg3ds::app::AppControllerTestAccess::
        hidden_channel_range_filters_late_history();
}

void test_custom_emoji_thumbnail() {
    tg3ds::app::AppControllerTestAccess::custom_emoji_thumbnail_is_silent();
}

void test_custom_emoji_reaction_ids() {
    tg3ds::app::AppControllerTestAccess::
        custom_emoji_reaction_ids_are_resolved();
}

void test_sticker_pack_navigation_queue() {
    tg3ds::app::AppControllerTestAccess::
        sticker_pack_navigation_keeps_latest_target();
}

void test_server_contact_search_state() {
    tg3ds::app::AppControllerTestAccess::
        server_contact_search_is_bounded_and_last_query_wins();
}

void test_archive_folder_state() {
    tg3ds::app::AppControllerTestAccess::
        archive_is_cache_first_paginated_and_race_safe();
}

void test_pinned_dialog_state() {
    tg3ds::app::AppControllerTestAccess::
        pinned_dialog_state_is_cache_first_and_race_safe();
}

void test_pinned_dialog_action() {
    tg3ds::app::AppControllerTestAccess::
        pinned_dialog_action_waits_for_confirmation();
}

void test_forum_topic_state() {
    tg3ds::app::AppControllerTestAccess::
        forum_topic_state_is_cache_first_paginated_and_race_safe();
}

void test_forum_topic_navigation() {
    tg3ds::app::AppControllerTestAccess::
        forum_topic_navigation_uses_thread_history();
}

void test_forum_topic_send_controller() {
    tg3ds::app::AppControllerTestAccess::
        forum_topic_sends_are_durable_and_isolated();
}

// Naming each test on stdout keeps a slow sanitizer run diagnosable.
std::string selected_test;
std::size_t selected_tests_run = 0;

template <typename Test>
void run(const char* name, Test test) {
    if (!selected_test.empty() && selected_test != name) return;
    std::cout << "[test] " << name << std::endl;
    test();
    ++selected_tests_run;
}

}  // namespace

#include "avatar_protocol_cases.hpp"

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "usage: test_core [test-name]\n";
        return 2;
    }
    if (argc == 2) selected_test = argv[1];
    run("test_image_decode", test_image_decode);
    run("test_tgs_decode", test_tgs_decode);
    run("test_tgs_playback", test_tgs_playback);
    run("test_animated_custom_emoji", test_animated_custom_emoji);
    run("test_twemoji_pack", test_twemoji_pack);
    run("test_text_layout", test_text_layout);
    run("test_rich_text_layout", test_rich_text_layout);
    run("test_rich_formatting", test_rich_formatting);
    run("test_message_links", test_message_links);
    run("test_unicode", test_unicode);
    run("test_format_editor", test_format_editor);
    run("test_draft_editor", test_draft_editor);
    run("test_draft_store", test_draft_store);
    run("test_stereo_depth", test_stereo_depth);
    run("test_preferences_store", test_preferences_store);
    run("test_api_credentials_parsing", test_api_credentials_parsing);
    run("test_login_qr_encoder", test_login_qr_encoder);
    run("test_avatar_protocol", test_avatar_protocol);
    run("test_dialog_cache", test_dialog_cache);
    run("test_outbox_store", test_outbox_store);
    run("test_forum_topic_outbox", test_forum_topic_outbox);
    run("test_upload_files", test_upload_files);
    run("test_voice_waveform", test_voice_waveform);
    run("test_tl_walker", test_tl_walker);
    run("test_updates_parser", test_updates_parser);
    run("test_update_difference_protocol", test_update_difference_protocol);
    run("test_channel_difference_protocol", test_channel_difference_protocol);
    run("test_contact_search", test_contact_search);
    run("test_tl", test_tl);
    run("test_compression", test_compression);
    run("test_telegram_api_slice", test_telegram_api_slice);
    run("test_recent_stickers_protocol", test_recent_stickers_protocol);
    run("test_archive_folder_protocol", test_archive_folder_protocol);
    run("test_pinned_dialog_protocol", test_pinned_dialog_protocol);
    run("test_forum_topic_protocol", test_forum_topic_protocol);
    run("test_forum_topic_send_protocol", test_forum_topic_send_protocol);
    run("test_telegram_contacts_slice", test_telegram_contacts_slice);
    run("test_abridged", test_abridged);
    run("test_message_container", test_message_container);
    run("test_crypto_vector", test_crypto_vector);
    run("test_account_session_store", test_account_session_store);
    run("test_session_state", test_session_state);
    run("test_legacy_session_state_migration", test_legacy_session_state_migration);
    run("test_session_state_load_is_non_destructive", test_session_state_load_is_non_destructive);
    run("test_envelope", test_envelope);
    run("test_native_auth_protocol", test_native_auth_protocol);
    run("test_clear_cache_rejects_late_history",
        test_clear_cache_rejects_late_history);
    run("test_retention_rejects_late_history",
        test_retention_rejects_late_history);
    run("test_hidden_channel_range_filters_late_history",
        test_hidden_channel_range_filters_late_history);
    run("test_custom_emoji_thumbnail", test_custom_emoji_thumbnail);
    run("test_custom_emoji_reaction_ids", test_custom_emoji_reaction_ids);
    run("test_sticker_pack_navigation_queue",
        test_sticker_pack_navigation_queue);
    run("test_server_contact_search_state", test_server_contact_search_state);
    run("test_archive_folder_state", test_archive_folder_state);
    run("test_pinned_dialog_state", test_pinned_dialog_state);
    run("test_pinned_dialog_action", test_pinned_dialog_action);
    run("test_forum_topic_state", test_forum_topic_state);
    run("test_forum_topic_navigation", test_forum_topic_navigation);
    run("test_forum_topic_send_controller",
        test_forum_topic_send_controller);
    if (!selected_test.empty() && selected_tests_run == 0) {
        std::cerr << "unknown test: " << selected_test << '\n';
        return 2;
    }
    std::cout << (selected_test.empty() ? "Test suite passed\n"
                                        : "Targeted test passed\n");
    return 0;
}
