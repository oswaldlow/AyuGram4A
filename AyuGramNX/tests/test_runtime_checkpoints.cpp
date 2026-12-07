// Production controller/codec. Any socket in this test binds to loopback only.
#include "tg3ds/app/controller.hpp"
#include "tg3ds/app/runtime_write_job.hpp"
#include "tg3ds/client_config.hpp"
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
#include <unistd.h>

namespace fs=std::filesystem;
using namespace tg3ds;
namespace {
struct Gate {
    std::mutex mutex;std::condition_variable cv;
    std::string path;bool entered=false,released=false,fail=false;
    std::atomic<int> writes{0};
    void wait() {std::unique_lock<std::mutex> lock(mutex);assert(cv.wait_for(lock,std::chrono::seconds(5),[&]{return entered;}));}
    void release() {std::lock_guard<std::mutex> lock(mutex);released=true;cv.notify_all();}
};
Gate* gate=nullptr;
bool hook(const char* operation,const char* path) {
    if(std::strcmp(operation,"write")||!gate)return true;
    ++gate->writes;
    if(gate->path!=path)return true;
    std::unique_lock<std::mutex> lock(gate->mutex);
    gate->entered=true;gate->cv.notify_all();
    assert(gate->cv.wait_for(lock,std::chrono::seconds(5),[]{return gate->released;}));
    return !gate->fail;
}
struct GateScope {
    Gate value;
    explicit GateScope(std::string path,bool fail=false) {value.path=std::move(path);value.fail=fail;gate=&value;app::set_runtime_write_job_hook(hook);}
    ~GateScope(){app::set_runtime_write_job_hook(nullptr);gate=nullptr;}
};
mtproto::SessionState generation(int n) {
    mtproto::SessionState s;s.reset(1001);s.server_salt=200+n;s.time_offset_seconds=3+n;
    s.last_outgoing_message_id=400+n*4;s.content_sequence=50+n;s.accept_incoming_message_id(601+n*4);return s;
}
void same(const mtproto::SessionState& a,const mtproto::SessionState& b) {
    assert(a.session_id==b.session_id&&a.server_salt==b.server_salt&&a.time_offset_seconds==b.time_offset_seconds);
    assert(a.last_outgoing_message_id==b.last_outgoing_message_id&&a.content_sequence==b.content_sequence);
    assert(a.incoming_message_id_count==b.incoming_message_id_count&&a.incoming_message_ids==b.incoming_message_ids);
}
}
namespace tg3ds::app {
struct AppControllerTestAccess {
    static void seed(AppController& c,int user=1,int key=7) {
        c.session_.user_id=user;c.session_.dc_id=2;c.session_.api_id=1;c.session_.auth_key.fill(key);
        c.runtime_state_=generation(1);
        c.histories_.assign(1,{});c.history_loaded_.assign(1,false);c.history_complete_.assign(1,false);
        c.unread_counts_.assign(1,0);c.dialog_previews_.assign(1,{});
        c.read_inbox_max_ids_.assign(1,0);c.server_read_inbox_max_ids_.assign(1,0);
        c.read_outbox_max_ids_.assign(1,0);c.read_report_due_us_.assign(1,0);
    }
    static mtproto::SessionState load(const std::string& path,const mtproto::AuthKeyId& key) {
        mtproto::SessionState s;std::string error;assert(mtproto::load_session_state(path,key,s,error)==mtproto::SessionStateLoadStatus::Loaded);return s;
    }
    static mtproto::SessionState disk(AppController& c) {return load(c.state_path_,mtproto::derive_auth_key_id(c.session_.auth_key));}
    static void coalesce(const std::string& path) {
        AppController c(path+".session",path);seed(c);std::string error;assert(c.save_runtime_state(error));c.enable_background_work();
        GateScope block(path);c.runtime_state_=generation(2);assert(c.request_runtime_checkpoint(error));block.value.wait();
        auto* first=c.runtime_checkpoint_.job.get();assert(first&&!first->done());
        same(disk(c),generation(1));
        for(int i=3;i<103;++i) {
            c.runtime_state_=generation(i);assert(c.request_runtime_checkpoint(error));c.pump_runtime_checkpoints();
            assert(c.runtime_checkpoint_.job.get()==first&&!first->done());
        }
        assert(block.value.writes==1&&c.runtime_checkpoint_.dirty);same(c.runtime_checkpoint_.latest,generation(102));
        block.value.release();first->wait();c.pump_runtime_checkpoints();
        assert(!c.runtime_checkpoint_.job&&c.runtime_checkpoint_.dirty);same(disk(c),generation(2));
        c.runtime_checkpoint_.next_write_us=0;c.pump_runtime_checkpoints();assert(c.runtime_checkpoint_.job);
        c.runtime_checkpoint_.job->wait();c.pump_runtime_checkpoints();
        assert(!c.runtime_checkpoint_.job&&!c.runtime_checkpoint_.dirty&&block.value.writes==2);same(disk(c),generation(102));
        std::cout<<"PASS runtime: blocked worker never blocks request/pump; 100 generations coalesce to one latest snapshot, two writes\n";
    }
    static void failure(const std::string& path) {
        AppController c(path+".session",path);seed(c);std::string error;assert(c.save_runtime_state(error));c.enable_background_work();
        {
            GateScope block(path,true);c.runtime_state_=generation(2);assert(c.request_runtime_checkpoint(error));block.value.wait();
            c.runtime_state_=generation(3);assert(c.request_runtime_checkpoint(error));block.value.release();
            c.runtime_checkpoint_.job->wait();c.pump_runtime_checkpoints();
            assert(!c.runtime_checkpoint_.job&&c.runtime_checkpoint_.dirty&&c.runtime_checkpoint_.next_write_us>0);
            same(c.runtime_state_,generation(3));same(disk(c),generation(1));
            for(int i=0;i<100;++i) {assert(c.request_runtime_checkpoint(error));c.pump_runtime_checkpoints();}
            assert(!c.runtime_checkpoint_.job&&block.value.writes==1); // Backoff applies to direct requests too.
        }
        c.runtime_checkpoint_.next_write_us=0;c.pump_runtime_checkpoints();c.runtime_checkpoint_.job->wait();c.pump_runtime_checkpoints();
        assert(!c.runtime_checkpoint_.job&&!c.runtime_checkpoint_.dirty);same(disk(c),generation(3));
        std::cout<<"PASS runtime failure: live counters never roll back, requests respect retry backoff, latest retry commits\n";
    }
    static void drain_latest(const std::string& path,bool strict) {
        AppController c(path+".session",path);seed(c);c.enable_background_work();std::string error;
        GateScope block(path);c.runtime_state_=generation(2);assert(c.request_runtime_checkpoint(error));block.value.wait();
        c.runtime_state_=generation(3);assert(c.request_runtime_checkpoint(error));
        std::atomic<bool> released{false};std::thread unblock([&]{std::this_thread::sleep_for(std::chrono::milliseconds(25));released=true;block.value.release();});
        if(strict) {c.runtime_state_=generation(4);assert(c.save_runtime_state(error));}
        else c.drain_runtime_checkpoints();
        assert(released&&!c.runtime_checkpoint_.job&&!c.runtime_checkpoint_.dirty);unblock.join();
        same(disk(c),generation(strict?4:3));c.pump_runtime_checkpoints();same(disk(c),generation(strict?4:3));
        std::cout<<"PASS runtime "<<(strict?"strict":"drain")<<": joins old writer then commits latest, no late overwrite\n";
    }
    static void startup_reconnect(const std::string& path) {
        AppController c(path+".session",path);seed(c);std::string error;assert(c.save_runtime_state(error));
        assert(c.initialize_session_state(error));const auto fresh=c.runtime_state_;
        assert(fresh.session_id!=0&&fresh.session_id!=1001&&fresh.server_salt==201&&fresh.time_offset_seconds==4);
        assert(fresh.content_sequence==0&&fresh.last_outgoing_message_id==0&&fresh.incoming_message_id_count==0);same(disk(c),fresh);
        for(auto id:fresh.incoming_message_ids)assert(id==0);
        int listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);sockaddr_in a{};
        a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        assert(bind(listener,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0);socklen_t n=sizeof(a);
        assert(getsockname(listener,reinterpret_cast<sockaddr*>(&a),&n)==0);assert(listen(listener,2)==0);
        c.session_.server_address="127.0.0.1";c.session_.port=ntohs(a.sin_port);
        assert(c.start_connection());int first=accept(listener,nullptr,nullptr);assert(first>=0);same(c.runtime_state_,fresh);
        assert(c.start_connection());int second=accept(listener,nullptr,nullptr);assert(second>=0);same(c.runtime_state_,fresh);
        c.connection_->close();c.connection_.reset();close(first);close(second);close(listener);
        AppController restarted(path+".session",path);seed(restarted);assert(restarted.initialize_session_state(error));
        assert(restarted.runtime_state_.session_id!=fresh.session_id&&restarted.runtime_state_.server_salt==fresh.server_salt);
        assert(restarted.runtime_state_.time_offset_seconds==fresh.time_offset_seconds&&restarted.runtime_state_.content_sequence==0);
        std::cout<<"PASS runtime startup: new process session preserves salt/clock; ordinary loopback reconnect retains live session\n";
    }
    static void logout_key_boundary(const std::string& path) {
        AppController c(path+".session",path);seed(c);c.enable_background_work();std::string error;
        {
            GateScope block(path);assert(c.request_runtime_checkpoint(error));block.value.wait();
            c.runtime_state_=generation(2);assert(c.request_runtime_checkpoint(error));
            std::thread unblock([&]{std::this_thread::sleep_for(std::chrono::milliseconds(25));block.value.release();});
            c.complete_logout();unblock.join();assert(!c.runtime_checkpoint_.job&&!c.runtime_checkpoint_.dirty);
            assert(!fs::exists(path)&&!fs::exists(path+".tmp")&&c.session_.user_id==0);
        }
        seed(c,2,9);c.runtime_state_=generation(9);assert(c.request_runtime_checkpoint(error));c.drain_runtime_checkpoints();same(disk(c),generation(9));
        mtproto::SessionState ignored;mtproto::AuthKey old_key{};old_key.fill(7);
        assert(mtproto::load_session_state(path,mtproto::derive_auth_key_id(old_key),ignored,error)==mtproto::SessionStateLoadStatus::Invalid);
        c.pump_runtime_checkpoints();same(disk(c),generation(9));
        std::cout<<"PASS runtime logout/account/key boundary: writer drained before deletion; no old late write under new key\n";
    }
    static void media_lane(const std::string& path) {
        AppController c(path+".session",path);seed(c);c.enable_background_work();std::string error;
        c.media_session_=c.session_;c.media_runtime_state_=generation(2);
        assert(c.request_runtime_checkpoint(error,true)&&!c.media_runtime_checkpoint_.job); // Same DC has no separate persisted lane.
        c.media_session_.dc_id=4;c.media_session_.auth_key.fill(8);
        const auto media_path=path+".media-u1-dc4.tgs.state";
        {
            GateScope block(media_path);assert(c.request_runtime_checkpoint(error,true));block.value.wait();
            c.runtime_state_=generation(3);assert(c.request_runtime_checkpoint(error));c.runtime_checkpoint_.job->wait();c.pump_runtime_checkpoint(c.runtime_checkpoint_);
            same(disk(c),generation(3));assert(c.media_runtime_checkpoint_.job&&!c.media_runtime_checkpoint_.job->done());
            c.media_runtime_state_=generation(4);assert(c.request_runtime_checkpoint(error,true));
            std::thread unblock([&]{std::this_thread::sleep_for(std::chrono::milliseconds(25));block.value.release();});
            c.remove_media_session_cache(4,1);unblock.join();
            assert(!c.media_runtime_checkpoint_.job&&!fs::exists(media_path)&&!fs::exists(media_path+".tmp"));
        }
        c.pump_runtime_checkpoints();assert(!fs::exists(media_path));same(disk(c),generation(3));
        std::cout<<"PASS runtime media: independent bounded lane, same-DC skip, remove drains before deleting media state\n";
    }
    static void run(const std::string& root) {
        coalesce(root+"/coalesce");failure(root+"/failure");drain_latest(root+"/drain",false);drain_latest(root+"/strict",true);
        startup_reconnect(root+"/startup");logout_key_boundary(root+"/logout");media_lane(root+"/media");
    }
};
}
int main() {
    static_assert(client_config::kApiId==0,"This test must not bootstrap Telegram login");
    char path[]="/tmp/tg3ds-runtime-checkpoints.XXXXXX";assert(mkdtemp(path));
    app::AppControllerTestAccess::run(path);std::cout<<"PASS runtime checkpoint controller regressions; artifacts "<<path<<"\n";
}
