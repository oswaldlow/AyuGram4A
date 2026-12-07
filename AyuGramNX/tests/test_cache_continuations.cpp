// Production controller + codec/transport. All sockets bind exclusively to loopback.
#include "tg3ds/app/controller.hpp"
#include "tg3ds/app/cache_write_job.hpp"
#include "tg3ds/client_config.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace tg3ds;
namespace {
// The hook is installed before starting a writer and removed after joining it.
// Only the first write is gated; a subsequent synchronous clear can proceed.
struct WriteGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered=false, released=false, fail=false;
    void wait_entered() {
        std::unique_lock<std::mutex> lock(mutex);
        assert(cv.wait_for(lock,std::chrono::seconds(5),[&]{return entered;}));
    }
    void release() {std::lock_guard<std::mutex> lock(mutex);released=true;cv.notify_all();}
};
WriteGate* gate=nullptr;
bool write_hook(const char* op,const char*,const char*) {
    if(std::strcmp(op,"write") || !gate) return true;
    std::unique_lock<std::mutex> lock(gate->mutex);
    if(gate->entered) return true;
    gate->entered=true;gate->cv.notify_all();
    assert(gate->cv.wait_for(lock,std::chrono::seconds(5),[]{return gate->released;}));
    return !gate->fail;
}
struct GateScope {
    WriteGate value;
    explicit GateScope(bool fail=false) {value.fail=fail;gate=&value;app::cache::set_file_operation_hook(write_hook);}
    ~GateScope(){app::cache::set_file_operation_hook(nullptr);gate=nullptr;}
};
}
namespace tg3ds::app {
struct AppControllerTestAccess {
    static void seed(AppController& c,int messages=1,int emoji_count=0) {
        c.session_.user_id=1;c.session_.api_id=1;
        c.histories_.assign(1,{});c.history_loaded_.assign(1,true);c.history_complete_.assign(1,false);
        c.unread_counts_.assign(1,0);c.dialog_previews_.assign(1,{});
        c.read_inbox_max_ids_.assign(1,0);c.server_read_inbox_max_ids_.assign(1,0);
        c.read_outbox_max_ids_.assign(1,0);c.read_report_due_us_.assign(1,0);
        c.has_update_state_=true;c.update_state_={100,0,1700000000,1,0};
        mtproto::ApiUser u;u.id=42;u.first_name="Synthetic";u.has_access_hash=true;u.access_hash=7;c.ensure_user_dialog(u);
        c.recent_dialog_peers_.push_back({mtproto::ApiPeerKind::User,42,7});
        c.history_loaded_[1]=true;
        for(int i=0;i<messages;++i) {
            mtproto::ApiMessage m;m.id=i+1;m.text=std::string(std::max(1,emoji_count),'x');m.timestamp=1700000000+i;
            for(int j=0;j<emoji_count;++j)m.entities.push_back({mtproto::ApiTextEntityKind::CustomEmoji,j,1,{},1000+i*emoji_count+j});
            c.histories_[1].push_back(m);
        }
        c.rebuild_model();c.model_.selected_dialog=c.dialog_index_for_peer({mtproto::ApiPeerKind::User,42,7});
        c.model_.chat_open=true;c.model_.phase=AppPhase::Ready;c.rebuild_model();
    }
    struct Loopback {
        int listener=-1,peer=-1;AppController& c;
        explicit Loopback(AppController& v):c(v) {
            listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);sockaddr_in a{};
            a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            assert(bind(listener,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0);socklen_t n=sizeof(a);
            assert(getsockname(listener,reinterpret_cast<sockaddr*>(&a),&n)==0);assert(listen(listener,1)==0);
            c.session_.server_address="127.0.0.1";c.session_.port=ntohs(a.sin_port);c.session_.dc_id=2;c.runtime_state_.session_id=12345;
            c.connection_=std::make_unique<mtproto::Connection>(c.session_,c.runtime_state_);std::string error;
            assert(c.connection_->start(error));peer=accept(listener,nullptr,nullptr);assert(peer>=0);c.connection_->pump();
            assert(c.connection_->phase()==mtproto::ConnectionPhase::Open);c.api_initialized_=true;
            mtproto::ConnectionEvent event;while(c.connection_->pop_event(event)){};(void)c.connection_->take_state_changed();
        }
        ~Loopback(){if(c.connection_)c.connection_->close();close(peer);close(listener);}
    };
    static void baseline(AppController& c) {seed(c);std::string e;assert(c.save_dialog_cache(e));c.enable_background_work();}
    static cache::DialogCacheSnapshot disk(AppController& c) {cache::DialogCacheSnapshot s;std::string e;assert(cache::load_dialog_cache(c.cache_path_,1,s,e));return s;}
    static mtproto::DifferenceResult difference(AppController& c,int pts,bool slice=false) {
        mtproto::DifferenceResult r;r.kind=slice?mtproto::DifferenceKind::Slice:mtproto::DifferenceKind::Complete;r.state=c.update_state_;r.state.pts=pts;return r;
    }
    static void newer_checkpoint(AppController& c) {c.read_cache_retry_us_=0;c.retry_read_cache();assert(c.cache_write_);c.drain_cache_writer();}
    static void coalescing(const std::string& path) {
        AppController c(path+".session",path);baseline(c);Loopback local(c);std::string e;
        {
            GateScope blocked;assert(c.request_cache_checkpoint(e));blocked.value.wait_entered();auto* old=c.cache_write_.get();
            auto state=c.update_state_;state.pts=200;c.finish_update_state(state);
            assert(c.cache_write_.get()==old&&c.cache_continuation_pending()&&!c.update_sync_again_);
            assert(!c.begin_update_sync(false)&&!c.begin_channel_update_sync());
            assert(disk(c).update_state.pts==100);
            blocked.value.release();c.drain_cache_writer();
            assert(c.cache_continuation_pending()&&!c.update_sync_again_&&c.read_cache_dirty_);
            assert(c.cache_committed_revision_<c.cache_continuations_[0].revision);
        }
        newer_checkpoint(c);assert(!c.cache_continuation_pending()&&c.update_sync_again_&&disk(c).update_state.pts==200);
        assert(c.begin_update_sync(false));c.updates_request_id_=0;c.update_sync_phase_=AppController::UpdateSyncPhase::Idle;
        c.update_sync_again_=false;
        {
            GateScope blocked;c.finish_update_difference(difference(c,201,true));blocked.value.wait_entered();
            assert(!c.update_sync_again_&&c.cache_continuation_pending()&&!c.notifications_caught_up_);
            blocked.value.release();c.drain_cache_writer();assert(c.update_sync_again_&&!c.notifications_caught_up_);
        }
        std::cout<<"PASS state/Slice wait for their own committed revision, never drain older job or advance early\n";
    }
    static void racing_push(const std::string& path) {
        AppController c(path+".session",path);baseline(c);
        GateScope blocked;c.finish_update_difference(difference(c,200));blocked.value.wait_entered();
        mtproto::UpdatesResult push;mtproto::ApiUpdate u;u.kind=mtproto::ApiUpdateKind::NewMessage;u.pts=201;u.pts_count=1;
        u.message=c.histories_[1][0];u.message.id=2;u.message.peer={mtproto::ApiPeerType::User,42};push.updates={u};
        c.apply_updates(push);assert(c.update_sync_again_);blocked.value.release();c.drain_cache_writer();
        assert(!c.cache_continuation_pending()&&c.read_cache_dirty_&&c.update_sync_again_&&!c.notifications_caught_up_);
        newer_checkpoint(c);assert(c.histories_[1].size()==2);
        std::cout<<"PASS push while committing preserves followup; continuation does not wait for unrelated dirty generation\n";
    }
    static void failure(const std::string& path) {
        AppController c(path+".session",path);baseline(c);const auto epoch=c.cache_continuation_epoch_;
        {
            GateScope blocked(true);c.finish_update_difference(difference(c,200));blocked.value.wait_entered();
            blocked.value.release();c.drain_cache_writer();
            assert(c.update_state_.pts==100&&!c.cache_continuation_pending()&&c.cache_continuation_epoch_>epoch);
            assert(c.update_sync_again_&&!c.notifications_caught_up_&&disk(c).update_state.pts==100);
        }
        newer_checkpoint(c);assert(!c.notifications_caught_up_&&disk(c).update_state.pts==100);
        c.update_sync_again_=false;c.finish_update_difference(difference(c,201));c.drain_cache_writer();
        assert(c.notifications_caught_up_&&!c.cache_continuation_pending());
        std::cout<<"PASS failed checkpoint rolls back, cancels old success action permanently, fresh response can complete\n";
    }
    static void page(AppController& c) {
        c.dialogs_reconciliation_request_=true;c.dialogs_reconciliation_generation_=c.reconciliation_generation_;
        mtproto::DialogsResult r;r.not_modified=true;c.model_.chat_open=false;c.finish_dialogs_load(r);
    }
    static void reconciliation(const std::string& path) {
        AppController c(path+".session",path);baseline(c);Loopback local(c);
        c.difference_waiting_for_dialogs_=true;c.channel_difference_waiting_for_dialogs_=77;
        c.require_dialog_reconciliation();
        {
            GateScope blocked;page(c);blocked.value.wait_entered();
            assert(c.difference_waiting_for_dialogs_&&!c.difference_dialogs_reconciled_);
            assert(c.channel_difference_waiting_for_dialogs_==77&&c.channel_difference_dialogs_reconciled_==0);
            assert(!c.begin_update_sync(false)&&!c.begin_channel_update_sync());
            c.require_dialog_reconciliation();blocked.value.release();c.drain_cache_writer();
            assert(c.difference_waiting_for_dialogs_&&!c.difference_dialogs_reconciled_);
            assert(c.channel_difference_waiting_for_dialogs_==77&&c.force_dialog_refresh_after_updates_);
        }
        c.force_dialog_refresh_after_updates_=false;page(c);c.drain_cache_writer();
        assert(!c.difference_waiting_for_dialogs_&&c.difference_dialogs_reconciled_);
        assert(!c.channel_difference_waiting_for_dialogs_&&c.channel_difference_dialogs_reconciled_==77);
        std::cout<<"PASS old dialog commit cannot certify newer gap; fresh page certifies account and exact channel only after commit\n";
    }
    static void failed_inflight_page(const std::string& path) {
        AppController c(path+".session",path);baseline(c);std::string e;
        c.difference_waiting_for_dialogs_=true;c.require_dialog_reconciliation();
        const auto requested_generation=c.reconciliation_generation_;
        c.dialogs_reconciliation_request_=true;c.dialogs_reconciliation_generation_=requested_generation;
        c.dialogs_loading_=true;c.force_dialog_refresh_after_updates_=false;c.refresh_after_updates_=false;
        {
            GateScope blocked(true);assert(c.request_cache_checkpoint(e));blocked.value.wait_entered();
            blocked.value.release();c.drain_cache_writer();
            assert(c.reconciliation_generation_!=requested_generation&&c.force_dialog_refresh_after_updates_&&c.refresh_after_updates_);
        }
        // The RPC issued before failure now returns. Its data may be cached,
        // but it cannot discharge the waiting state in the replacement epoch.
        mtproto::DialogsResult result;result.not_modified=true;c.model_.chat_open=false;c.finish_dialogs_load(result);
        newer_checkpoint(c);
        assert(c.difference_waiting_for_dialogs_&&!c.difference_dialogs_reconciled_&&c.force_dialog_refresh_after_updates_);
        c.force_dialog_refresh_after_updates_=false;page(c);c.drain_cache_writer();
        assert(!c.difference_waiting_for_dialogs_&&c.difference_dialogs_reconciled_);
        std::cout<<"PASS writer failure with reconciliation RPC in flight re-arms refresh; old page cannot deadlock or certify new epoch\n";
    }
    static void channel(const std::string& path) {
        AppController c(path+".session",path);seed(c);mtproto::ApiChat chat;chat.peer={mtproto::ApiPeerType::Channel,77};chat.has_access_hash=true;chat.access_hash=7;chat.title="Forum";chat.forum=true;c.ensure_chat_dialog(chat);
        c.channel_update_states_={{77,10}};std::string e;assert(c.save_dialog_cache(e));c.enable_background_work();Loopback local(c);
        {
            GateScope blocked;c.active_channel_update_sync_id_=77;mtproto::ChannelDifferenceResult r;r.pts=20;r.final=false;
            c.finish_channel_difference(r);blocked.value.wait_entered();
            assert(c.pending_channel_update_sync_.empty()&&!c.begin_channel_update_sync());
            // Another account response can finish while the channel is saving.
            c.finish_update_difference(difference(c,200));assert(c.cache_continuations_[0].kind!=AppController::CacheContinuationKind::None);
            blocked.value.release();c.drain_cache_writer();
            assert(std::find(c.pending_channel_update_sync_.begin(),c.pending_channel_update_sync_.end(),77)!=c.pending_channel_update_sync_.end());
            assert(c.cache_continuation_pending()&&!c.notifications_caught_up_);
        }
        newer_checkpoint(c);assert(!c.cache_continuation_pending()&&c.notifications_caught_up_);
        // Uncommitted live cursor must not become a request baseline after reconnect.
        c.channel_update_state(77)->pts=99;c.update_state_.pts=999;
        assert(c.begin_channel_update_sync());assert(c.channel_updates_request_id_);
        assert(c.durable_channel_states_[0].pts==20&&c.durable_update_state_.pts==200);
        std::cout<<"PASS overlapping account/channel continuations, channel next page only after durable checkpoint\n";
    }
    static void lifecycle_and_strict(const std::string& path) {
        for(int mode=0;mode<3;++mode) {
            AppController c(path+std::to_string(mode)+".session",path+std::to_string(mode));baseline(c);
            GateScope blocked;c.finish_update_difference(difference(c,200));blocked.value.wait_entered();
            if(mode<2) {c.cancel_cache_continuations();if(mode==0)++c.connection_generation_;else ++c.session_.user_id;
                blocked.value.release();c.drain_cache_writer();assert(!c.notifications_caught_up_&&!c.cache_continuation_pending());}
            else {std::thread release([&]{std::this_thread::sleep_for(std::chrono::milliseconds(20));blocked.value.release();});
                std::string e;assert(c.save_dialog_cache(e));release.join();assert(c.notifications_caught_up_&&!c.cache_continuation_pending());}
        }
        std::cout<<"PASS account/reconnect cancellation; explicit strict save still delivers successful pending continuation\n";
    }
    static void forum_nonblocking(const std::string& path) {
        AppController c(path+".session",path);baseline(c);std::string e;GateScope blocked;assert(c.request_cache_checkpoint(e));blocked.value.wait_entered();auto* original=c.cache_write_.get();
        const mtproto::ApiInputPeer peer{mtproto::ApiPeerKind::Channel,77,7};
        c.topic_history_loading_peer_=peer;c.topic_history_loading_id_=55;c.topic_history_loading_=true;
        auto message=c.histories_[1][0];message.id=7;message.topic_id=55;c.pending_topic_history_={message};
        c.finish_forum_topic_history_load("ready","loaded",true,true);
        assert(c.cache_write_.get()==original&&c.forum_topic_histories_.size()==1&&c.forum_topic_histories_[0].messages.size()==1);
        c.forum_topics_loading_peer_=peer;mtproto::ForumTopicsResult topics;mtproto::ApiForumTopic topic;topic.id=55;topic.top_message=7;topic.title="Topic";topics.topics={topic};topics.total_count=1;
        c.finish_forum_topics_load(topics);assert(c.cache_write_.get()==original&&!c.forum_topics_.empty());
        blocked.value.release();c.drain_cache_writer();newer_checkpoint(c);
        assert(disk(c).forum_topic_histories.size()==1&&disk(c).forum_topics.size()==1);
        std::cout<<"PASS forum list/history publish immediately without waiting on existing writer, then coalesce durably\n";
    }
    static void run(const std::string& root) {coalescing(root+"/coalesce");racing_push(root+"/push");failure(root+"/failure");reconciliation(root+"/reconcile");failed_inflight_page(root+"/failed-page");channel(root+"/channel");lifecycle_and_strict(root+"/scope");forum_nonblocking(root+"/forum");}
};
}
int main(){std::cout.setf(std::ios::unitbuf);char root[]="/tmp/tg3ds-cache-continuations-XXXXXX";assert(mkdtemp(root));app::AppControllerTestAccess::run(root);std::cout<<"PASS cache continuations: "<<root<<"\n";}
