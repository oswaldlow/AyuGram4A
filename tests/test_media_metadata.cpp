#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/ui/visual_fixture.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>

namespace tg3ds::app {
struct AppControllerTestAccess {
    static void finish_stats(AppController& c) {
        unsigned steps = 0;
        while (c.storage_stats_dirty_ || !c.storage_stat_files_.empty()) {
            c.pump_storage_stats();
            assert(++steps < 1000);
        }
    }
    static void run(const std::string& root) {
        const std::string state = root + "/runtime";
        AppController c(root + "/session", state);
        c.session_.user_id = 42;
        c.model_.chat_open = true;
        mtproto::ApiMedia media;
        media.kind = mtproto::ApiMediaKind::Sticker;
        media.id = 7;
        media.access_hash = 8;
        media.dc_id = 2;
        media.file_reference = {1};
        media.mime_type = "image/webp";
        media.thumbnail = {1, 2, 3};
        mtproto::ApiMessage message;
        message.id = 1;
        message.media_info = media;
        c.histories_.assign(1, {message});
        c.history_loaded_.assign(1, true);
        c.history_complete_.assign(1, true);
        c.unread_counts_.assign(1, 0);
        c.dialog_previews_.assign(1, message);
        c.read_inbox_max_ids_.assign(1, 0);
        c.server_read_inbox_max_ids_.assign(1, 0);
        c.read_outbox_max_ids_.assign(1, 0);
        c.read_report_due_us_.assign(1, 0);
        c.recent_stickers_ = {media};
        const std::string file = state + ".media-sticker-7.bin";
        { std::ofstream output(file); output << "cached asset"; }
        c.rebuild_model();
        assert(c.model_.cached_message_count == 1);
        assert(c.model_.media_cache_bytes == 0);  // No synchronous disk scan.
        c.pump_storage_stats();
        assert(c.storage_stat_cursor_ == 1);  // One metadata query per frame.
        c.rebuild_model();
        assert(c.storage_stat_cursor_ == 1);  // Updates cannot starve completion.
        finish_stats(c);
        assert(c.model_.messages.size() == 1);
        assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Ready);
        assert(c.model_.messages[0].media.transfer_bytes == 12);
        assert(c.model_.media_cache_bytes == 12);  // History/preview share a file.
        assert(c.model_.recent_stickers.size() == 1);
        assert(c.model_.recent_stickers[0].local_path.empty());
        assert(c.model_.recent_stickers[0].thumbnail == media.thumbnail);
        assert(c.model_.recent_stickers[0].transfer_state == MediaTransferState::Remote);
        std::filesystem::remove(file);
        std::filesystem::create_directory(file);
        c.invalidate_media_files(file);
        c.rebuild_model();
        finish_stats(c);
        assert(c.model_.messages[0].media.transfer_state != MediaTransferState::Ready);
        assert(c.model_.media_cache_bytes == 0);
        std::filesystem::remove(file);
        { std::ofstream partial(file + ".part"); partial << "partial"; }
        c.invalidate_media_files(file);
        c.rebuild_model();
        finish_stats(c);
        assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Queued);
        assert(c.model_.messages[0].media.transfer_bytes == 7);
        assert(c.model_.media_cache_bytes == 0);
        // A real full-file completion must invalidate both cached misses and
        // cached partial lengths before rebuilding the UI.
        std::filesystem::remove(file + ".part");
        const auto webp = ui::make_visual_fixture(16).model.recent_stickers.front().thumbnail;
        AppController::PendingMedia pending;
        pending.active = true;
        pending.message_id = 1;
        pending.media = media;
        pending.media.size = webp.size();
        pending.kind = AppController::MediaRequestKind::Sticker;
        pending.path = file;
        c.pending_media_ = pending;
        mtproto::TlWriter packet;
        packet.put_u32(0x096a18d5U);
        packet.put_u32(0x1081464cU);
        packet.put_i32(0);
        packet.put_bytes(webp);
        mtproto::ConnectionEvent event;
        event.type = mtproto::ConnectionEventType::RpcResult;
        event.body = packet.take();
        c.finish_media_result(event);
        assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Ready);
        assert(c.model_.messages[0].media.transfer_bytes == static_cast<std::int64_t>(webp.size()));
        assert(!std::filesystem::exists(file + ".part"));
        for (int i = 0; i < 100; ++i) c.rebuild_model();
        assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Ready);
        assert(c.remove_cached_media());
        c.rebuild_model();
        assert(c.model_.messages[0].media.transfer_state != MediaTransferState::Ready);
    }
};
}

int main() {
    char root[] = "/tmp/tg3ds-media-metadata.XXXXXX";
    if (!mkdtemp(root)) return 2;
    tg3ds::app::AppControllerTestAccess::run(root);
    std::filesystem::remove_all(root);
    std::cout << "PASS: cached media, picker thumbnail, directory rejection, partial transfer, bounded coalesced stats, cached miss promotion and removal\n";
}
