// Offline production controller/cache/worker regressions. No socket is opened.
#include "tg3ds/app/controller.hpp"
#include "tg3ds/app/cache_write_job.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include <unistd.h>

using namespace tg3ds;
namespace {
void write(const std::string& path, const std::string& text="private bytes") {
    std::ofstream f(path,std::ios::binary);assert(f);f<<text;assert(f);
}
std::string read(const std::string& path) {
    std::ifstream f(path,std::ios::binary);assert(f);
    return {std::istreambuf_iterator<char>(f),{}};
}
struct WriteGate {
    std::mutex mutex;std::condition_variable cv;bool entered=false,released=false;
    void await() {std::unique_lock<std::mutex> lock(mutex);assert(cv.wait_for(lock,std::chrono::seconds(5),[&]{return entered;}));}
    void release() {std::lock_guard<std::mutex> lock(mutex);released=true;cv.notify_all();}
};
WriteGate* gate=nullptr;
bool write_hook(const char* op,const char*,const char*) {
    if(std::strcmp(op,"write")||!gate)return true;
    std::unique_lock<std::mutex> lock(gate->mutex);if(gate->entered)return true;
    gate->entered=true;gate->cv.notify_all();
    assert(gate->cv.wait_for(lock,std::chrono::seconds(5),[]{return gate->released;}));return true;
}
}
namespace tg3ds::app {
struct AppControllerTestAccess {
    static void seed(AppController& c) {
        c.session_.user_id=42;c.session_.api_id=1;
        mtproto::ApiContact contact;contact.peer={mtproto::ApiPeerKind::Channel,7001,77};
        contact.title="Synthetic forum";contact.forum=true;
        c.contacts_={contact};c.recent_dialog_peers_={contact.peer};
        c.histories_.resize(2);c.history_loaded_={true,true};c.history_complete_={true,true};
        c.unread_counts_={0,0};c.dialog_previews_.resize(2);
        c.read_inbox_max_ids_={0,70};c.server_read_inbox_max_ids_={0,60};
        c.read_outbox_max_ids_={0,50};c.read_report_due_us_={0,0};
        c.model_.chat_open=true;c.model_.phase=AppPhase::Ready;
        c.rebuild_model();c.model_.selected_dialog=c.dialog_index_for_peer(contact.peer);
    }
    static mtproto::ApiMessage message(AppController& c, int id=77) {
        mtproto::ApiMessage m;m.id=id;m.peer={mtproto::ApiPeerType::Channel,7001};
        m.sender={mtproto::ApiPeerType::User,123};m.timestamp=platform::unix_time_microseconds()/1000000;
        m.ttl_period=60;m.text="synthetic private body";
        m.media_info.kind=mtproto::ApiMediaKind::Photo;m.media_info.id=1001;
        m.media_info.access_hash=1002;m.media_info.dc_id=2;m.media_info.file_reference={1,2,3};
        m.media_info.thumbnail={4,5,6};m.media_info.full_size_type="m";
        (void)c;return m;
    }
    static void exact_time(AppController& c) {
        auto m=message(c);m.timestamp=1700000000;m.ttl_period=60;
        const auto now=platform::unix_time_microseconds()/1000000;
        c.runtime_state_.time_offset_seconds=1700000050-now;assert(!c.message_expired(m));
        c.runtime_state_.time_offset_seconds=1700000060-now;assert(c.message_expired(m));
        m.ttl_period=0;assert(!c.message_expired(m));
        m.ttl_period=-1;assert(c.message_expired(m));
        m.ttl_period=1;m.timestamp=0;assert(c.message_expired(m));
        m.id=-1;assert(!c.message_expired(m)); // Local unsent messages have no server timer.
        c.runtime_state_.time_offset_seconds=0;
    }
    static void all_surfaces(const std::string& root) {
        AppController c(root+".session",root);seed(c);exact_time(c);auto m=message(c);
        c.histories_[1]={m};c.dialog_previews_[1]=m;
        c.loading_peer_=c.contacts_[0].peer;c.pending_history_={m};
        c.topic_history_loading_peer_=c.contacts_[0].peer;c.pending_topic_history_={m};
        cache::ForumTopicHistoryCache h;h.peer=c.contacts_[0].peer;h.topic_id=10;
        h.loaded=h.complete=true;h.messages={m};c.forum_topic_histories_={h};
        cache::ForumTopicsCache f;f.peer=h.peer;f.complete=true;f.total_count=1;
        mtproto::ApiForumTopic topic;topic.id=10;topic.title="Topic";topic.date=m.timestamp;
        topic.top_message=m.id;topic.preview=m;f.topics={topic};c.forum_topics_={f};
        c.history_live_changes_.mutations={{m,false,true}};
        c.topic_history_live_changes_.mutations={{m,false,true}};
        c.message_tool_.peer=h.peer;c.message_tool_.changes.mutations={{m,false,true}};
        Message search;search.id=m.id;search.timestamp=m.timestamp;search.text=m.text;
        search.ttl_period=0; // Earlier search copy predates the new privacy metadata.
        c.model_.message_search_results={search};
        const auto media=c.private_media_path(m.media_info);write(media);write(media+".part");
        std::string error;assert(c.save_dialog_cache(error));
        WriteGate block;gate=&block;cache::set_file_operation_hook(write_hook);
        assert(c.write_dialog_cache(error,true));block.await();
        c.runtime_state_.time_offset_seconds=61; // Expires while an old snapshot is writing.
        std::thread release([&]{std::this_thread::sleep_for(std::chrono::milliseconds(30));block.release();});
        assert(c.purge_message_privacy(true));release.join();
        cache::set_file_operation_hook(nullptr);gate=nullptr;
        assert(c.histories_[1].empty()&&c.pending_history_.empty()&&c.pending_topic_history_.empty());
        assert(c.dialog_previews_[1].id==0&&c.forum_topic_histories_[0].messages.empty());
        assert(c.forum_topics_[0].topics[0].preview.id==0&&c.model_.message_search_results.empty());
        for(auto* journal:{&c.history_live_changes_,&c.topic_history_live_changes_,&c.message_tool_.changes})
            for(const auto& change:journal->mutations)assert(change.deleted&&change.message.text.empty()&&change.message.media_info.file_reference.empty());
        assert(!std::filesystem::exists(media)&&!std::filesystem::exists(media+".part"));
        assert(!c.cache_write_);assert(!std::filesystem::exists(c.cache_path_+".bak"));
        cache::DialogCacheSnapshot restored;assert(cache::load_dialog_cache(c.cache_path_,42,restored,error));
        assert(restored.histories[1].empty()&&restored.dialog_previews[1].id==0);
        c.rebuild_model();assert(c.model_.messages.empty());
        // The production update transaction removes a prior copy whose timer
        // was not known yet, without presenting the expired incoming body.
        auto prior=m;prior.ttl_period=0;
        c.histories_[1]={prior};c.dialog_previews_[1]=prior;c.rebuild_model();
        assert(c.model_.messages.size()==1);
        mtproto::ApiUpdate update;update.kind=mtproto::ApiUpdateKind::NewMessage;
        update.channel_scoped=true;update.channel_id=7001;update.message=m;
        mtproto::UpdatesResult updates;updates.updates={update};
        assert(c.apply_updates(updates));assert(c.model_.incoming_notices.empty());
        assert(c.histories_[1].empty()&&c.model_.messages.empty());
        std::cout<<"PASS expiry: clock offset/boundary, all history/search/journal surfaces, media files, async old snapshot barrier and expired incoming update\n";
    }
    static void blocked_and_edit(const std::string& root) {
        AppController c(root+".session",root);seed(c);auto m=message(c);m.ttl_period=0;
        c.histories_[1]={m};c.dialog_previews_[1]=m;
        auto path=c.private_media_path(m.media_info);write(path);write(path+".part");c.rebuild_model();
        assert(c.model_.messages.size()==1&&!c.model_.messages[0].media.local_path.empty());
        auto update=m;update.media_info.ttl_seconds=3;
        assert(c.apply_edited_message(update,true));c.rebuild_model();
        assert(c.model_.messages.size()==1);const auto& visible=c.model_.messages[0];
        assert(visible.media.ttl_seconds==3&&visible.media.local_path.empty()&&visible.media.thumbnail.empty());
        assert(!c.histories_[1][0].media_info.has_file_reference());
        assert(!std::filesystem::exists(path)&&!std::filesystem::exists(path+".part"));
        assert(!c.request_media_download(0,false)&&!c.pending_media_.active&&!c.requested_media_.active);
        update=m;update.media_info.spoiler=true;
        assert(c.apply_edited_message(update,true));c.rebuild_model();
        assert(c.model_.messages[0].media.spoiler);
        std::cout<<"PASS media edit: normal to timed/spoiler; stripped projection, old file purge and downloader rejection\n";
    }
    static void offline_restart(const std::string& root) {
        std::string path;
        {
            AppController c(root+".session",root);seed(c);auto m=message(c);
            c.histories_[1]={m};c.dialog_previews_[1]=m;
            path=c.private_media_path(m.media_info);write(path);
            std::string error;assert(c.save_dialog_cache(error));
        }
        {
            AppController c(root+".session",root);c.session_.user_id=42;
            c.runtime_state_.time_offset_seconds=61;
            std::string error;assert(c.load_dialog_cache(error));
            assert(c.histories_[1].empty()&&c.dialog_previews_[1].id==0);
            assert(!std::filesystem::exists(path));
        }
        // A previous SD failure may have left an orphan after the v17 cache
        // was already sanitized. Startup must finish that cleanup too.
        const auto orphan=root+".media-file-333.bin";write(orphan);
        AppController c(root+".session",root);c.session_.user_id=42;
        std::string error;assert(c.load_dialog_cache(error));
        assert(!std::filesystem::exists(orphan));
        std::cout<<"PASS offline restart: persisted TTL expires before projection; v17 orphan cleanup completes\n";
    }
    static void evicted_download(const std::string& root) {
        AppController c(root+".session",root);seed(c);auto m=message(c);
        AppController::PendingMedia pending;
        pending.active=true;pending.message_id=m.id;pending.peer=c.contacts_[0].peer;
        pending.media=m.media_info;pending.kind=AppController::MediaRequestKind::Photo;
        pending.path=c.private_media_path(m.media_info);
        pending.expires_at=platform::unix_time_microseconds()/1000000-1;
        write(pending.path+".part","prefix");
        ui::MediaCpuJob job;job.kind=ui::MediaCpuKind::AppendFile;
        job.path=pending.path+".part";job.offset=6;job.bytes.assign(1024*1024,0x77);
        const auto token=ui::submit_media_cpu_job(std::move(job));assert(token);
        c.pending_media_=pending;c.media_completion_.active=true;
        c.media_completion_.pending=pending;c.media_completion_.token=token;
        c.media_completion_.account=42;c.media_completion_.stage=1;
        assert(c.histories_[1].empty()); // History was evicted while the file arrived.
        c.next_privacy_check_us_=0;c.suspended_=true;
        c.pump(); // Expiration also runs when the app is suspended/offline.
        assert(!c.pending_media_.active&&!c.media_completion_.active);
        assert(!std::filesystem::exists(pending.path)&&!std::filesystem::exists(pending.path+".part"));
        ui::cancel_media_cpu_job_and_wait(token); // A late append cannot recreate the file.
        assert(!std::filesystem::exists(pending.path+".part"));
        std::cout<<"PASS evicted download: retained deadline, real AppendFile cancellation barrier, suspended pump and no file resurrection\n";
    }
    static void completed_file_eviction(const std::string& root) {
        AppController c(root+".session",root);seed(c);auto m=message(c);
        c.histories_[1]={m};c.dialog_previews_[1]=m;
        const auto path=c.private_media_path(m.media_info);write(path);
        c.rebuild_model();assert(std::filesystem::exists(path));
        c.histories_[1].clear();c.dialog_previews_[1]={};
        c.runtime_state_.time_offset_seconds=61;
        c.purge_message_privacy(true);
        assert(!std::filesystem::exists(path));
        std::cout<<"PASS completed file eviction: runtime deadline outlives history metadata and removes file on time\n";
    }
    static void future_pending_completion(const std::string& root) {
        AppController c(root+".session",root);seed(c);auto m=message(c);
        AppController::PendingMedia pending;
        pending.active=true;pending.message_id=m.id;pending.peer=c.contacts_[0].peer;
        pending.media=m.media_info;pending.media.kind=mtproto::ApiMediaKind::File;
        pending.media.mime_type="application/octet-stream";pending.media.size=4;
        pending.kind=AppController::MediaRequestKind::Document;
        pending.path=c.private_media_path(pending.media);
        pending.expires_at=platform::unix_time_microseconds()/1000000+60;
        c.pending_media_=pending;assert(c.histories_[1].empty());
        mtproto::TlWriter file;file.put_u32(0x096a18d5);file.put_u32(0xaa963b05);
        file.put_i32(0);file.put_bytes({1,2,3,4});
        mtproto::ConnectionEvent event;event.type=mtproto::ConnectionEventType::RpcResult;event.body=file.take();
        c.finish_media_result(event);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
        while(c.media_completion_.active) {
            c.pump_media_completion();assert(std::chrono::steady_clock::now()<deadline);std::this_thread::yield();
        }
        assert(std::filesystem::exists(pending.path)&&!c.pending_media_.active);
        c.runtime_state_.time_offset_seconds=61;c.purge_message_privacy(true);
        assert(!std::filesystem::exists(pending.path));
        std::cout<<"PASS future pending completion: real download finishes after raw eviction, future timer survives completion\n";
    }
    static void save_triggered_projection(const std::string& root) {
        AppController c(root+".session",root);seed(c);auto m=message(c);
        c.histories_[1]={m};c.dialog_previews_[1]=m;c.rebuild_model();
        assert(c.model_.messages.size()==1);
        c.runtime_state_.time_offset_seconds=61;
        std::string error;assert(c.save_dialog_cache(error));
        assert(c.histories_[1].empty());
        assert(std::none_of(c.model_.messages.begin(),c.model_.messages.end(),
            [&](const Message& visible){return visible.id==m.id;}));
        c.suspended_=true;c.pump();assert(c.model_.messages.empty());
        std::cout<<"PASS save-triggered expiry: visible text/media cleared without waiting for another history rebuild\n";
    }
    static void legacy(const std::string& root,const std::string& fixture) {
        AppController c(root+".session",root);c.session_.user_id=42;
        std::filesystem::copy_file(fixture,c.cache_path_);
        std::filesystem::copy_file(fixture,c.cache_path_+".bak");
        mtproto::ApiMedia media;media.kind=mtproto::ApiMediaKind::Photo;media.id=1001;
        const auto old=c.private_media_path(media);write(old);write(old+".part");
        const auto source=root+".media-file-999.txt",staged=root+".upload-987.bin";
        write(source,"queued source");write(staged,"queued staged file");
        write(root+".drafts","local user draft");write(root+".cloud-drafts","cloud user draft");
        write(c.session_path_,"synthetic session sentinel");
        c.pending_send_.active=true;c.pending_send_.random_id=987;
        c.pending_send_.peer={mtproto::ApiPeerKind::User,123,456};
        c.pending_send_.media_kind=MediaKind::File;c.pending_send_.source_path=source;
        c.pending_send_.local_path=staged;c.pending_send_.file_name="queued.txt";
        c.pending_send_.mime_type="text/plain";c.pending_send_.file_size=18;
        c.pending_send_.file_id=988;c.pending_send_.total_parts=1;
        c.pending_send_.state=MessageState::Queued;
        std::string error;assert(c.persist_pending_send(error));const auto outbox=read(c.outbox_path_);
        assert(c.load_dialog_cache(error));
        assert(c.contacts_.size()==1&&c.contacts_[0].peer.user_id==123);
        assert(c.histories_[1].empty()&&!c.history_loaded_[1]&&c.dialog_previews_[1].id==0);
        assert(c.read_inbox_max_ids_.size()==2&&c.read_inbox_max_ids_[1]==0);
        assert(!std::filesystem::exists(old)&&!std::filesystem::exists(old+".part"));
        assert(read(source)=="queued source"&&read(staged)=="queued staged file");
        assert(read(c.outbox_path_)==outbox&&c.pending_send_.active&&c.pending_send_.random_id==987);
        assert(read(root+".drafts")=="local user draft"&&read(root+".cloud-drafts")=="cloud user draft");
        assert(read(c.session_path_)=="synthetic session sentinel");
        cache::DialogCacheSnapshot restored;assert(cache::load_dialog_cache(c.cache_path_,42,restored,error));
        assert(!restored.privacy_metadata_missing&&restored.histories[1].empty());
        assert(!std::filesystem::exists(c.cache_path_+".bak"));
        std::cout<<"PASS legacy v16 migration: history/ordinary+partial media removed, peers/read state/outbox source+staged attachment/drafts/session preserved\n";
    }
    static void legacy_read_state(const std::string& root,const std::string& fixture) {
        AppController c(root+".session",root);c.session_.user_id=42;
        std::filesystem::copy_file(fixture,c.cache_path_);
        cache::DialogCacheSnapshot before;std::string error;
        assert(cache::load_dialog_cache(fixture,42,before,error));
        assert(before.read_inbox_max_ids[1]>0&&before.server_read_inbox_max_ids[1]>0);
        assert(c.load_dialog_cache(error));
        assert(c.read_inbox_max_ids_==before.read_inbox_max_ids);
        assert(c.server_read_inbox_max_ids_==before.server_read_inbox_max_ids);
        assert(c.read_outbox_max_ids_==before.read_outbox_max_ids);
        assert(c.recent_pinned_peers_.size()==before.recent_pinned_peers.size());
        assert(c.archived_pinned_peers_.size()==before.archived_pinned_peers.size());
        assert(c.contacts_.size()==before.contacts.size());
        for(const auto& history:c.histories_)assert(history.empty());
        std::cout<<"PASS legacy v12 controller migration: nonzero inbox/server/outbox read ledgers and folder pins preserved\n";
    }
};
}
int main(int argc,char** argv) {
    assert(argc==2);char directory[]="/tmp/tg3ds-expiry.XXXXXX";assert(mkdtemp(directory));
    const std::string root=directory;
    tg3ds::app::AppControllerTestAccess::all_surfaces(root+"/expiry");
    tg3ds::app::AppControllerTestAccess::blocked_and_edit(root+"/timed");
    tg3ds::app::AppControllerTestAccess::offline_restart(root+"/restart");
    tg3ds::app::AppControllerTestAccess::evicted_download(root+"/evicted");
    tg3ds::app::AppControllerTestAccess::completed_file_eviction(root+"/completed-evicted");
    tg3ds::app::AppControllerTestAccess::future_pending_completion(root+"/future-completion");
    tg3ds::app::AppControllerTestAccess::save_triggered_projection(root+"/save-projection");
    tg3ds::app::AppControllerTestAccess::legacy(root+"/legacy",argv[1]);
    tg3ds::app::AppControllerTestAccess::legacy_read_state(root+"/legacy-read",
        (std::filesystem::path(argv[1]).parent_path()/"dialog-cache-v12.bin").string());
    std::filesystem::remove_all(root);
}
