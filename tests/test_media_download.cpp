#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h>

namespace tg3ds::app {
struct AppControllerTestAccess {
    static void seed(AppController& c, const mtproto::ApiMessage& message) {
        c.session_.user_id = 42;
        c.model_.chat_open = true;
        c.histories_.assign(1, {message}); c.history_loaded_.assign(1, true);
        c.history_complete_.assign(1, true); c.unread_counts_.assign(1, 0);
        c.dialog_previews_.assign(1, message); c.read_inbox_max_ids_.assign(1, 0);
        c.server_read_inbox_max_ids_.assign(1, 0); c.read_outbox_max_ids_.assign(1, 0);
        c.read_report_due_us_.assign(1, 0); c.rebuild_model();
        for (std::size_t i = 0; i < c.model_.dialogs.size(); ++i)
            if (c.model_.dialogs[i].kind == DialogKind::Saved) c.model_.selected_dialog = i;
        c.rebuild_model();
    }
    static void finish(AppController& c, const std::vector<std::uint8_t>& bytes) {
        mtproto::TlWriter packet;
        packet.put_u32(0x096a18d5U); packet.put_u32(0xaa963b05U);
        packet.put_i32(0); packet.put_bytes(bytes);
        mtproto::ConnectionEvent event; event.type = mtproto::ConnectionEventType::RpcResult;
        event.body = packet.take(); c.finish_media_result(event);
    }
    static void run(const std::string& root) {
        int id = 0;
        for (const auto kind : {mtproto::ApiMediaKind::File, mtproto::ApiMediaKind::Audio,
             mtproto::ApiMediaKind::Video, mtproto::ApiMediaKind::VideoNote, mtproto::ApiMediaKind::Gif}) {
            const std::string base = root + "/state" + std::to_string(++id);
            AppController c(base + ".session", base);
            mtproto::ApiMessage message; message.id = 17;
            auto& m = message.media_info;
            m.kind = kind; m.id = id; m.access_hash = 8; m.dc_id = 2; m.file_reference = {1};
            m.mime_type = kind == mtproto::ApiMediaKind::Audio ? "audio/mpeg" :
                (kind == mtproto::ApiMediaKind::Gif ? "image/gif" : "video/mp4");
            m.file_name = "../../bad/filename.mp4"; m.size = 32;
            seed(c, message);
            assert(c.model_.messages.size() == 1);
            const std::string path = c.model_.messages[0].media.local_path;
            assert(path.find("bad") == std::string::npos);
            assert(path.find(".bin") == std::string::npos);
            assert(c.request_media_download(0));
            assert(c.requested_media_.kind == AppController::MediaRequestKind::Document);
            assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Queued);
            assert(c.model_.messages[0].media.file_name == m.file_name);
            // Real request builder must select the document, not a thumbnail.
            assert(!mtproto::make_get_file_for_document(m, 0, 1024 * 1024).empty());
            AppController::PendingMedia pending;
            pending.active = true; pending.message_id = message.id;
            pending.peer = c.requested_media_.peer; pending.media = m;
            pending.kind = AppController::MediaRequestKind::Document; pending.path = path;
            c.pending_media_ = pending;
            // Arbitrary bytes are a valid downloadable file, not a claimed decoder success.
            finish(c, std::vector<std::uint8_t>(32, 0x5a));
            assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Ready);
            assert(std::filesystem::file_size(path) == 32);
            assert(c.model_.status == "File ready");
            assert(!c.requested_media_.active && !std::filesystem::exists(path + ".part"));
            assert(c.remove_cached_media());
            assert(!std::filesystem::exists(path));
            c.histories_[0][0].media_info.size = 512LL * 1024 * 1024 + 1;
            c.rebuild_model(); assert(!c.request_media_download(0));
            assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Failed);
            assert(c.model_.messages[0].media.transfer_error.find("512 MB") != std::string::npos);
            c.model_.detail = "Unrelated connection update"; c.rebuild_model();
            assert(c.model_.messages[0].media.transfer_error.find("512 MB") != std::string::npos);
            c.histories_[0][0].media_info.size = 32;
            c.histories_[0][0].media_info.file_reference.clear(); c.rebuild_model();
            assert(c.request_media_download(0)); // queued offline, reference refresh when connected
            assert(c.requested_media_.active && !c.requested_media_.reference_refresh_attempted);
            assert(c.model_.messages[0].media.transfer_error.empty());
        }
        {
            const std::string base = root + "/large";
            AppController c(base + ".session", base);
            mtproto::ApiMessage message; message.id = 18;
            auto& m = message.media_info; m.kind = mtproto::ApiMediaKind::File;
            m.id = 501; m.access_hash = 1; m.dc_id = 2; m.file_reference = {1};
            m.size = 9 * 1024 * 1024 + 32; m.mime_type = "application/octet-stream";
            seed(c, message); assert(c.request_media_download(0));
            const std::string path = c.model_.messages[0].media.local_path;
            { std::ofstream part(path + ".part", std::ios::binary); part.seekp(9 * 1024 * 1024 - 1); part.put('x'); }
            // A process restart retains .part but loses its in-memory request.
            // The viewer must offer A Download again, not wait forever in Queued.
            c.requested_media_ = {}; c.media_file_index_.clear(); c.rebuild_model();
            assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Remote);
            assert(c.model_.messages[0].media.transfer_bytes == 9 * 1024 * 1024);
            assert(c.request_media_download(0));
            AppController::PendingMedia pending;
            pending.active = true; pending.message_id = 18; pending.peer = c.requested_media_.peer;
            pending.kind = AppController::MediaRequestKind::Document; pending.media = m;
            pending.path = path; pending.offset = 9 * 1024 * 1024; c.pending_media_ = pending;
            finish(c, std::vector<std::uint8_t>(32, 0x22));
            assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Ready);
            assert(std::filesystem::file_size(path) == static_cast<std::uint64_t>(m.size));
            assert(c.remove_cached_media());
            pending.offset = 0; pending.media.size = 100; c.pending_media_ = pending;
            finish(c, std::vector<std::uint8_t>(32, 0x22));
            assert(!std::filesystem::exists(path)); // short/truncated document is never Ready
            assert(c.model_.messages[0].media.transfer_state == MediaTransferState::Failed);
            assert(c.model_.messages[0].media.transfer_error.find("expected file size") != std::string::npos);
            assert(c.request_media_download(0));
            pending.offset = 0; pending.media.size = 32; pending.path = root + "/absent/file.bin";
            c.pending_media_ = pending; finish(c, std::vector<std::uint8_t>(32, 0x22));
            assert(c.model_.messages[0].media.transfer_error.find("SD card") != std::string::npos);
            assert(c.request_media_download(0));
            c.pending_media_ = pending; c.fail_media_request("Network route lost");
            assert(c.model_.messages[0].media.transfer_error == "Network route lost");
            message.id = 19; seed(c, message);
            assert(c.model_.messages[0].media.transfer_error.empty());
            for (int i = 100; i < 200; ++i)
                c.remember_media_failure(i, pending.peer, pending.kind, std::string(500, 'x'));
            assert(c.media_failures_.size() == 64);
            for (const auto& failure : c.media_failures_) assert(failure.detail.size() <= 240);
        }
        {
            const std::string base = root + "/topic";
            AppController c(base + ".session", base);
            mtproto::ApiMessage message; message.id = 31; message.topic_id = 10;
            message.media_info.kind = mtproto::ApiMediaKind::Video;
            message.media_info.id = 700; message.media_info.size = 32;
            message.media_info.mime_type = "video/mp4"; // deliberately missing reference
            seed(c, message);
            mtproto::ApiInputPeer peer{mtproto::ApiPeerKind::Channel, 7001, 77};
            mtproto::ApiForumTopic topic; topic.id = 10; topic.title = "Media topic";
            c.forum_topics_.push_back({peer, {topic}, 1, true});
            auto* history = c.forum_topic_history(peer, 10, true);
            history->loaded = true; history->messages = {message};
            c.model_.forum_open = true; c.model_.chat_open = true;
            c.active_forum_peer_ = peer; c.active_topic_id_ = 10; c.model_.active_topic_id = 10;
            c.rebuild_model(); assert(c.model_.messages.size() == 1);
            assert(c.request_media_download(0));
            assert(c.requested_media_.topic_id == 10);
            assert(c.requested_media_.peer.user_id == 7001);
            assert(c.requested_media_.media_id == 700);
            assert(!c.requested_media_.reference_refresh_attempted);
        }
    }
};
}
int main() {
    char root[] = "/tmp/tg3ds-media-download.XXXXXX"; assert(mkdtemp(root));
    tg3ds::app::AppControllerTestAccess::run(root);
    std::filesystem::remove_all(root);
    std::cout << "PASS: five document kinds, explicit queue, safe extensions, streamed >8 MB, 512 MB limit, truncated download, missing reference, exact topic identity and stable bounded failure reasons\n";
}
