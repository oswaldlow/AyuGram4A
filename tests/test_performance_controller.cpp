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
    static ui::UiAction viewport(AppController& c,std::vector<std::int64_t> ids) {
        ui::UiAction a{ui::UiActionType::SetMediaViewport};a.account_id=c.session_.user_id;
        a.dialog_index=c.model_.selected_dialog;a.dialog_id=c.model_.dialogs[a.dialog_index].id;
        a.topic_id=c.model_.active_topic_id;a.message_ids=std::move(ids);return a;
    }
    static std::vector<std::uint8_t> documents(const std::vector<std::int64_t>& ids) {
        mtproto::TlWriter w;w.put_u32(0x1cb5c415);w.put_i32(ids.size());
        for(auto id:ids) {
            w.put_u32(0x8fd4c4d8);w.put_u32(1);w.put_i64(id);w.put_i64(7);w.put_bytes({1});w.put_i32(1700000000);
            w.put_string("image/webp");w.put_i64(2048);w.put_u32(0x1cb5c415);w.put_i32(1);w.put_u32(0x021e1ad6);
            w.put_string("m");w.put_i32(32);w.put_i32(32);w.put_bytes({1});w.put_i32(2);w.put_u32(0x1cb5c415);w.put_i32(1);
            w.put_u32(0xfd149899);w.put_u32(0);w.put_string("x");w.put_u32(0xffb62b95);
        }
        return w.take();
    }
    static unsigned resolve(AppController& c,bool scheduled=false) {
        unsigned count=0;
        for(unsigned round=0;round<4;++round) {
            auto wanted=c.unresolved_visible_custom_emoji_ids(c.histories_[1]);if(wanted.empty())break;
            assert(wanted.size()<=32);count+=wanted.size();
            if(scheduled) {c.maybe_load_visible_custom_emojis();assert(c.custom_emoji_request_id_&&c.pending_custom_emoji_ids_==wanted);}
            else {c.pending_custom_emoji_ids_=wanted;c.custom_emoji_loading_=true;}
            c.finish_custom_emoji_documents_load(documents(wanted));assert(c.custom_emoji_documents_.size()<=64);
        }
        for(int round=0;round<96;++round) {
            assert(c.unresolved_visible_custom_emoji_ids(c.histories_[1]).empty());
            if(scheduled) {c.maybe_load_visible_custom_emojis();assert(!c.custom_emoji_request_id_&&!c.custom_emoji_loading_);}
        }
        return count;
    }
    static void viewport_and_metadata(const std::string& path) {
        AppController c(path+".session",path);seed(c,96,1);
        auto indices=c.media_window_indices(c.histories_[1]);assert(indices.size()==12&&indices.front()==95&&indices.back()==84);
        assert(resolve(c)==12); // Ninety-six IDs in history converge; no 32/64 FIFO churn.
        auto a=viewport(c,{1,2,3,4,5,6,7,8,9,10,11,12});c.dispatch(a);
        assert(c.media_window_indices(c.histories_[1])==std::vector<std::size_t>({0,1,2,3,4,5,6,7,8,9,10,11}));
        assert(resolve(c)==12);
        const auto revision=c.media_work_revision_;c.dispatch(a);assert(c.media_work_revision_==revision);
        for(int bad=0;bad<4;++bad) {
            auto stale=a;if(bad==0)++stale.account_id;if(bad==1)++stale.dialog_id;if(bad==2)++stale.topic_id;if(bad==3)stale.message_ids.push_back(13);
            c.dispatch(stale);assert(c.media_work_revision_==revision&&c.media_viewport_ids_==a.message_ids);
        }
        // This is the exact UI contract: visible rows first, followed by nearby prefetch rows.
        a=viewport(c,{40,41,42,43,38,39,44,45});c.dispatch(a);
        assert(c.media_window_indices(c.histories_[1])==std::vector<std::size_t>({39,40,41,42,37,38,43,44}));
        a=viewport(c,{});c.dispatch(a);assert(c.media_window_indices(c.histories_[1]).empty());
        assert(c.unresolved_visible_custom_emoji_ids(c.histories_[1]).empty()); // Modal suppresses downloads, not a read receipt.
        const auto read=c.read_inbox_max_ids_;a=viewport(c,{50,51});c.dispatch(a);assert(c.read_inbox_max_ids_==read);
        c.model_.active_topic_id=55;c.dispatch(a);assert(c.media_viewport_topic_==0); // Old topic hint rejected.
        a=viewport(c,{60,61});c.dispatch(a);assert(c.media_window_indices(c.histories_[1])==std::vector<std::size_t>({59,60}));
        c.session_.user_id=2;c.dispatch(a);assert(c.media_viewport_account_==1);
        assert(c.media_window_indices(c.histories_[1]).size()==12); // Account switch never uses stale scoped IDs.
        c.session_.user_id=1;c.model_.active_topic_id=0;
        const auto before=c.model_.message_layout_revision;c.histories_[1][0].text="Changed geometry";c.rebuild_model();
        assert(c.model_.message_layout_revision>before);assert(!c.model_.messages.empty());
        std::cout<<"PASS viewport: latest12, old/new, prefetch, modal, account/dialog/topic guards; model epoch\n";
        AppController dense(path+"-dense.session",path+"-dense");seed(dense,12,8);
        Loopback local(dense);
        assert(dense.media_window_emoji_ids(dense.histories_[1]).size()==64);assert(resolve(dense,true)==64);
        std::cout<<"PASS metadata: 96 history IDs ->12; 96 visible IDs ->64, production TL parser, 96 stable rounds each\n";
    }
    static cache::DialogCacheSnapshot disk(AppController& c) {
        cache::DialogCacheSnapshot s;std::string error;assert(cache::load_dialog_cache(c.cache_path_,1,s,error));return s;
    }
    static void change(AppController& c,int id,int pts) {
        auto m=c.histories_[1].front();m.id=id;m.text="Generation "+std::to_string(pts);c.histories_[1].push_back(m);
        c.update_state_.pts=pts;c.read_inbox_max_ids_[1]=id;c.read_report_due_us_[1]=1;
    }
    static void async_commit(const std::string& path) {
        AppController c(path+".session",path);seed(c);Loopback local(c);std::string error;
        assert(c.save_dialog_cache(error));assert(!c.background_work_enabled_&&!c.cache_write_);
        c.enable_background_work();
        {
            GateScope block;change(c,2,101);assert(c.request_cache_checkpoint(error));block.value.wait_entered();
            auto* first=c.cache_write_.get();assert(first&&!first->done()&&!first->result());
            c.maybe_send_read_report(true);assert(!c.read_request_id_);
            const auto persisted=disk(c);assert(persisted.update_state.pts==100&&persisted.histories[1].size()==1);
            const auto rev=c.cache_revision_;change(c,3,102);assert(c.request_cache_checkpoint(error));
            assert(c.cache_revision_>rev&&c.cache_write_.get()==first&&c.read_cache_dirty_);
            block.value.release();c.drain_cache_writer();
            auto generation=disk(c);assert(generation.update_state.pts==101&&generation.histories[1].size()==2);
            assert(c.durable_update_state_.pts==101&&c.update_state_.pts==102&&c.read_cache_dirty_);
            c.maybe_send_read_report(true);assert(c.read_request_id_&&c.active_read_max_id_==2);
        }
        c.retry_read_cache();assert(c.cache_write_);c.drain_cache_writer();
        assert(!c.read_cache_dirty_&&!c.cache_write_&&c.durable_update_state_.pts==102);
        const auto s=disk(c);assert(s.update_state.pts==102&&s.histories[1].size()==3&&s.read_inbox_max_ids[1]==3);
        {
            // A read ACK writes another cache generation. A durable target must
            // still be sent while that unrelated generation is in flight.
            GateScope ack_write;mtproto::TlWriter ack;ack.put_u32(0x84d19185);ack.put_i32(102);ack.put_i32(0);
            c.finish_read_report(ack.take());ack_write.value.wait_entered();
            assert(!c.read_request_id_&&c.cache_write_&&!c.cache_write_->done());
            c.maybe_send_read_report(true);assert(c.read_request_id_&&c.active_read_max_id_==3);
            ack_write.value.release();c.drain_cache_writer();
        }
        std::cout<<"PASS writer: immutable/coalesced generations; receipt target <= durable; unrelated writer does not starve receipt\n";
    }
    static void writer_failure(const std::string& path) {
        AppController c(path+".session",path);seed(c);Loopback local(c);std::string error;
        assert(c.save_dialog_cache(error));c.enable_background_work();
        {
            GateScope block(true);change(c,2,200);assert(c.request_cache_checkpoint(error));block.value.wait_entered();
            block.value.release();c.drain_cache_writer();
            assert(c.update_state_.pts==100&&c.durable_update_state_.pts==100&&c.read_cache_dirty_);
            assert(disk(c).update_state.pts==100&&disk(c).histories[1].size()==1);
            c.maybe_send_read_report(true);assert(!c.read_request_id_);
        }
        assert(c.request_cache_checkpoint(error));assert(!c.cache_write_&&c.read_cache_dirty_); // Failure retry is throttled.
        c.read_cache_retry_us_=0;c.retry_read_cache();assert(c.cache_write_);c.drain_cache_writer();
        assert(!c.read_cache_dirty_&&disk(c).update_state.pts==100&&disk(c).histories[1].size()==2);
        std::cout<<"PASS writer failure: durable cursor restored, no early receipt, idempotent memory replay retained\n";
    }
    static void topic_receipt(const std::string& path) {
        AppController c(path+".session",path);seed(c);Loopback local(c);
        cache::ForumTopicHistoryCache topic;topic.peer={mtproto::ApiPeerKind::Channel,42,8};topic.topic_id=55;
        topic.loaded=true;topic.messages=c.histories_[1];c.forum_topic_histories_={topic};
        std::string error;assert(c.save_dialog_cache(error));c.enable_background_work();
        {
            GateScope block;c.forum_topic_histories_[0].local_read_inbox_max_id=9;
            c.forum_topic_histories_[0].read_report_due_us=1;assert(c.request_cache_checkpoint(error));block.value.wait_entered();
            c.maybe_send_read_report(true);assert(!c.read_request_id_);
            block.value.release();c.drain_cache_writer();
        }
        assert(c.durable_read_limit(topic.peer,55)==9);
        assert(c.durable_read_limit(topic.peer,56)==0&&c.durable_read_limit(topic.peer)==0);
        assert(c.durable_read_limit({mtproto::ApiPeerKind::User,42,7},55)==0);
        c.session_.user_id=2;c.maybe_send_read_report(true);assert(!c.read_request_id_);
        c.session_.user_id=1;c.maybe_send_read_report(true);
        assert(c.read_request_id_&&c.active_read_topic_id_==55&&c.active_read_max_id_==9);
        std::cout<<"PASS topic receipts: peer kind, account and topic scope; target waits for durable topic watermark\n";
    }
    static void destructive_barrier(const std::string& path,bool logout) {
        AppController c(path+".session",path);seed(c);std::string error;assert(c.save_dialog_cache(error));c.enable_background_work();
        GateScope block;change(c,2,101);assert(c.request_cache_checkpoint(error));block.value.wait_entered();
        std::atomic<bool> release_started{false};
        std::thread release([&]{std::this_thread::sleep_for(std::chrono::milliseconds(30));release_started=true;block.value.release();});
        if(logout)c.complete_logout();else assert(c.clear_cached_history());
        assert(release_started&&!c.cache_write_);release.join();
        if(logout) {
            assert(c.session_.user_id==0&&!c.connection_);
            assert(!c.media_viewport_account_&&c.media_viewport_ids_.empty());
            for(const auto& suffix:{"",".tmp",".bak",".bak.tmp",".replace-old",".recover.tmp"})assert(!std::filesystem::exists(c.cache_path_+suffix));
        } else {
            const auto snapshot=disk(c);for(const auto& h:snapshot.histories)assert(h.empty());
            for(const auto& h:c.histories_)assert(h.empty());
            assert(!std::filesystem::exists(c.cache_path_+".bak"));
        }
        std::cout<<"PASS "<<(logout?"logout":"clear")<<": joins in-flight writer before removing generations; no resurrection\n";
    }
    static bool reject_cache_write(const char* operation,const char*,const char*) {
        return std::strcmp(operation,"write") != 0;
    }
    static void deleted_checkpoint_failure(const std::string& path,bool retention) {
        AppController c(path+".session",path);seed(c);Loopback local(c);
        c.read_inbox_max_ids_[1]=1;c.read_report_due_us_[1]=1;
        c.channel_update_states_={{77,50}};
        std::string error;assert(c.save_dialog_cache(error));c.enable_background_work();
        const mtproto::ApiInputPeer peer{mtproto::ApiPeerKind::User,42,7};
        assert(c.durable_read_limit(peer)==1&&c.durable_has_update_state_);
        cache::set_file_operation_hook(reject_cache_write);
        if(retention)c.apply_history_retention(7);else assert(c.clear_cached_history());
        assert(!std::filesystem::exists(c.cache_path_)&&!std::filesystem::exists(c.cache_path_+".bak"));
        assert(!c.durable_has_update_state_&&c.durable_update_state_.pts==0);
        assert(c.durable_channel_states_.empty()&&c.durable_read_limit(peer)==0&&c.read_cache_dirty_);
        c.maybe_send_read_report(true);assert(!c.read_request_id_);
        // A later failed background retry cannot roll back to the removed
        // file's account/channel cursor or treat its read watermark as saved.
        assert(c.request_cache_checkpoint(error));c.drain_cache_writer();
        assert(!c.has_update_state_&&c.update_state_.pts==0&&c.channel_update_states_.empty());
        assert(c.durable_read_limit(peer)==0&&c.read_cache_dirty_);
        cache::set_file_operation_hook(nullptr);
        c.read_cache_retry_us_=0;c.retry_read_cache();c.drain_cache_writer();
        assert(!c.read_cache_dirty_&&c.durable_read_limit(peer)==1);
        assert(disk(c).read_inbox_max_ids[1]==1);
        c.read_report_due_us_[1]=1;c.maybe_send_read_report(true);
        assert(c.read_request_id_&&c.active_read_max_id_==1);
        std::cout<<"PASS "<<(retention?"retention":"clear")<<": delete-all + failed replacement invalidates durable baseline; retry restores receipt eligibility\n";
    }
    static void partial_delete_failure(const std::string& path,bool retention) {
        AppController c(path+".session",path);seed(c);Loopback local(c);
        c.read_inbox_max_ids_[1]=1;c.read_report_due_us_[1]=1;c.channel_update_states_={{77,50}};
        std::string error;assert(c.save_dialog_cache(error));c.enable_background_work();
        // Unlink removes the primary first, then fails on a nonempty path.
        // All replacement writes fail too, leaving no proved disk baseline.
        const auto obstruction=c.cache_path_+".bak.tmp";
        std::filesystem::create_directories(obstruction+"/block");
        cache::set_file_operation_hook(reject_cache_write);
        if(retention)c.apply_history_retention(7);else assert(!c.clear_cached_history());
        assert(!std::filesystem::exists(c.cache_path_)&&std::filesystem::exists(obstruction));
        assert(c.histories_[1].size()==1); // Failed clear/retention restores RAM.
        const mtproto::ApiInputPeer peer{mtproto::ApiPeerKind::User,42,7};
        assert(!c.durable_has_update_state_&&c.durable_update_state_.pts==0&&c.durable_channel_states_.empty());
        assert(c.durable_read_limit(peer)==0&&c.read_cache_dirty_);
        c.maybe_send_read_report(true);assert(!c.read_request_id_);
        cache::set_file_operation_hook(nullptr);
        std::filesystem::remove_all(obstruction);
        c.read_cache_retry_us_=0;c.retry_read_cache();c.drain_cache_writer();
        assert(!c.read_cache_dirty_&&c.durable_has_update_state_&&c.durable_update_state_.pts==100);
        assert(c.durable_read_limit(peer)==1&&disk(c).histories[1].size()==1);
        std::cout<<"PASS "<<(retention?"retention":"clear")<<": partial unlink + failed restore invalidates baseline; successful retry preserves restored rows\n";
    }
    static void reauth_baseline(const std::string& path) {
        AppController c(path+".session",path);seed(c);
        c.read_inbox_max_ids_[1]=1;c.channel_update_states_={{77,50}};
        std::string error;assert(c.save_dialog_cache(error));c.enable_background_work();
        const auto previous=c.session_;
        // Simulate the state after entering auth. API_ID=0 keeps native
        // handshake disabled; exercise the production cancellation path.
        c.auth_previous_session_=previous;c.auth_from_revoked_=true;c.auth_mode_=true;c.session_={};
        c.model_.phase=AppPhase::AuthCode;c.cancel_native_login();
        assert(c.session_.user_id==1&&c.model_.phase==AppPhase::SessionRevoked);
        const mtproto::ApiInputPeer peer{mtproto::ApiPeerKind::User,42,7};
        assert(c.durable_cache_account_==1&&c.durable_read_limit(peer)==1);
        assert(c.durable_has_update_state_&&c.durable_update_state_.pts==100);
        assert(c.durable_channel_states_.size()==1&&c.durable_channel_states_[0].pts==50);
        // Same-account completion must preserve the baseline even when the
        // new session cannot be persisted. No transport exists in this test.
        c.auth_previous_session_=previous;c.auth_mode_=true;c.session_={};
        c.session_path_=path+"/missing/session";c.complete_native_login(1);
        assert(c.session_.user_id==1&&c.model_.phase==AppPhase::AuthCode);
        assert(c.durable_cache_account_==1&&c.durable_read_limit(peer)==1);
        cache::set_file_operation_hook(reject_cache_write);
        c.update_state_.pts=200;c.channel_update_states_[0].pts=70;
        assert(c.request_cache_checkpoint(error));c.drain_cache_writer();
        cache::set_file_operation_hook(nullptr);
        assert(c.has_update_state_&&c.update_state_.pts==100);
        assert(c.channel_update_states_.size()==1&&c.channel_update_states_[0].pts==50);
        assert(c.durable_read_limit(peer)==1&&disk(c).update_state.pts==100);
        std::cout<<"PASS reauth/cancel: same-account durable baseline survives; failed writer rolls back to recoverable account/channel cursor\n";
    }
    static bool crash_before_publish(const char* op,const char*,const char*) {
        if(!std::strcmp(op,"rename")) _exit(77);
        return true;
    }
    static void crash_recovery(const std::string& path) {
        AppController c(path+".session",path);seed(c);std::string error;assert(c.save_dialog_cache(error));
        const pid_t child=fork();assert(child>=0);
        if(child==0) {
            cache::set_file_operation_hook(crash_before_publish);c.enable_background_work();change(c,2,101);
            if(!c.request_cache_checkpoint(error))_exit(2);
            c.drain_cache_writer();_exit(3); // Worker must terminate process at atomic publication boundary.
        }
        int status=0;assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==77);
        const auto recovered=disk(c);assert(recovered.update_state.pts==100&&recovered.histories[1].size()==1);
        assert(recovered.read_inbox_max_ids[1]==0);
        std::cout<<"PASS actual subprocess crash: durable old rows, cursor and read watermark survive uncommitted writer\n";
    }
    static void run(const std::string& root) {
        viewport_and_metadata(root+"/viewport");crash_recovery(root+"/crash");async_commit(root+"/commit");writer_failure(root+"/failure");topic_receipt(root+"/topic");
        destructive_barrier(root+"/clear",false);destructive_barrier(root+"/logout",true);
        deleted_checkpoint_failure(root+"/clear-failure",false);deleted_checkpoint_failure(root+"/retention-failure",true);
        partial_delete_failure(root+"/clear-partial",false);partial_delete_failure(root+"/retention-partial",true);
        reauth_baseline(root+"/reauth");
    }
};
}
int main() {
    static_assert(client_config::kApiId==0,"This test must not bootstrap native Telegram login");
    char path[]="/tmp/tg3ds-performance-controller-XXXXXX";assert(mkdtemp(path));
    app::AppControllerTestAccess::run(path);std::cout<<"PASS performance controller regressions; local artifacts "<<path<<"\n";
}
