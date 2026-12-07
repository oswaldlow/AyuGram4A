#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/ui/local_store.hpp"
#include "tg3ds/platform/keyboard_service.hpp"
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>

using namespace tg3ds;
namespace {
std::uint32_t word(const std::vector<std::uint8_t>& b, std::size_t offset) {
    assert(offset + 4 <= b.size()); return std::uint32_t(b[offset]) | (std::uint32_t(b[offset+1])<<8) |
        (std::uint32_t(b[offset+2])<<16) | (std::uint32_t(b[offset+3])<<24);
}
bool fail_write(const char* op, const std::string&, const std::string&) {
    return std::string(op) != "write";
}
void protocol() {
    using namespace mtproto;
    assert(make_update_status(false) == std::vector<std::uint8_t>({0x2c,0x56,0x28,0x66,0x37,0x97,0x79,0xbc}));
    assert(word(make_update_status(true),4)==0x997275b5U);
    const ApiInputPeer u{ApiPeerKind::User,42,7}, g{ApiPeerKind::Chat,42,0}, c{ApiPeerKind::Channel,42,7};
    auto b=make_set_typing(u,0,ApiActivity::Typing);
    assert(b.size()==32 && word(b,0)==0x58943ee2U && word(b,4)==0 && word(b,28)==0x16bf744eU);
    b=make_set_typing(c,55,ApiActivity::RecordVoice);
    assert(b.size()==36 && word(b,4)==1 && word(b,28)==55 && word(b,32)==0xd52f73f7U);
    assert(word(make_set_typing(c,1,ApiActivity::None),32)==0xfd5ec8f5U);
    assert(make_set_typing({},0,ApiActivity::Typing).empty());
    assert(make_set_typing(u,55,ApiActivity::Typing).empty());
    assert(make_set_typing(c,-1,ApiActivity::Typing).empty());
    assert(make_set_typing(c,1,ApiActivity::UploadFile).empty());
    for(auto p:{u,g}) {b=make_read_contents(p,{7,9}); assert(b.size()==20&&word(b,0)==0x36a73f77U&&word(b,4)==0x1cb5c415U&&word(b,8)==2&&word(b,16)==9);}
    b=make_read_contents(c,{7});assert(b.size()==36&&word(b,0)==0xeab5dc38U&&word(b,4)==0xf35aec28U&&word(b,24)==0x1cb5c415U&&word(b,32)==7);
    assert(make_read_contents(c,{}).empty());assert(make_read_contents(c,{0}).empty());
    assert(make_read_contents({}, {1}).empty());assert(make_read_contents(c,std::vector<std::int32_t>(101,1)).empty());
}
void storage(const std::string& path) {
    using namespace app;using namespace mtproto;
    const std::vector<ContentReceipt> wanted={{{ApiPeerKind::User,42,7},9},{{ApiPeerKind::Channel,42,8},9}};
    assert(save_content_receipts(path,1,wanted));std::vector<ContentReceipt> got;
    assert(load_content_receipts(path,1,got)&&got.size()==2&&got[1].peer.kind==ApiPeerKind::Channel);
    assert(!load_content_receipts(path,2,got));
    std::ifstream in(path,std::ios::binary);std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),{});
    for(std::size_t n=1;n<bytes.size();++n) {
        const auto bad=path+".truncated";std::ofstream f(bad,std::ios::binary);f.write(reinterpret_cast<const char*>(bytes.data()),n);f.close();
        assert(!load_content_receipts(bad,1,got));
    }
    assert(!save_content_receipts(path,1,{wanted[0],wanted[0]}));
    ui::set_local_store_file_hook(fail_write);assert(!save_content_receipts(path,1,{}));ui::set_local_store_file_hook(nullptr);
    assert(load_content_receipts(path,1,got)&&got.size()==2);
}
void keyboard_service() {
    platform::KeyboardService service;std::recursive_mutex gate;unsigned count=0;
    assert(service.start(gate,[&]{++count;}));assert(!service.start(gate,[]{}));
    for(int i=0;i<100;++i) { {std::lock_guard<std::recursive_mutex> lock(gate);if(count)break;} std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    {std::lock_guard<std::recursive_mutex> lock(gate);assert(count);const auto before=count;std::this_thread::sleep_for(std::chrono::milliseconds(150));assert(count==before);}
    service.stop();const auto before=count;std::this_thread::sleep_for(std::chrono::milliseconds(120));assert(before==count);
    assert(service.start(gate,[&]{++count;}));service.stop();service.stop();
}
}
namespace tg3ds::app {
struct AppControllerTestAccess {
    struct Loopback {
        int listener=-1,peer=-1;AppController& c;
        explicit Loopback(AppController& controller):c(controller) {
            listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);sockaddr_in addr{};
            addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            assert(bind(listener,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);socklen_t size=sizeof(addr);
            assert(getsockname(listener,reinterpret_cast<sockaddr*>(&addr),&size)==0);assert(listen(listener,1)==0);
            c.session_.server_address="127.0.0.1";c.session_.port=ntohs(addr.sin_port);c.session_.dc_id=2;c.runtime_state_.session_id=12345;
            c.connection_=std::make_unique<mtproto::Connection>(c.session_,c.runtime_state_);std::string error;
            assert(c.connection_->start(error));peer=accept(listener,nullptr,nullptr);assert(peer>=0);
            c.connection_->pump();assert(c.connection_->phase()==mtproto::ConnectionPhase::Open);c.api_initialized_=true;
        }
        ~Loopback(){if(c.connection_)c.connection_->close();close(peer);close(listener);}
    };
    static void seed(AppController& c) {
        c.session_.user_id=1;c.session_.api_id=1;c.histories_.assign(1,{});c.history_loaded_.assign(1,true);c.history_complete_.assign(1,false);
        c.unread_counts_.assign(1,0);c.dialog_previews_.assign(1,{});c.read_inbox_max_ids_.assign(1,0);c.server_read_inbox_max_ids_.assign(1,0);
        c.read_outbox_max_ids_.assign(1,0);c.read_report_due_us_.assign(1,0);c.has_update_state_=true;c.update_state_={100,0,1700000000,1,0};
        mtproto::ApiUser user;user.id=42;user.first_name="Alice";user.has_access_hash=true;user.access_hash=7;c.ensure_user_dialog(user);
        c.recent_dialog_peers_.push_back({mtproto::ApiPeerKind::User,42,7});c.rebuild_model();
        c.model_.selected_dialog=c.dialog_index_for_peer({mtproto::ApiPeerKind::User,42,7});c.model_.chat_open=true;
        c.model_.phase=AppPhase::Ready;c.model_.can_compose=true;c.reconcile_outgoing_context();
    }
    static ui::UiAction action(AppController& c,int kind=1) {
        ui::UiAction a{ui::UiActionType::UserActivity};a.account_id=1;a.dialog_index=c.model_.selected_dialog;
        a.dialog_id=c.model_.dialogs[a.dialog_index].id;a.value=kind;return a;
    }
    static void ack(AppController& c,std::int64_t id,bool accepted=true) {
        assert(id);mtproto::TlWriter w;w.put_u32(accepted?0x997275b5U:0xbc799737U);
        mtproto::ConnectionEvent e{mtproto::ConnectionEventType::RpcResult,0,id,{},w.take()};
        assert(c.handle_outgoing_status_event(e));
    }
    static void run(const std::string& path) {
        AppController c(path+".session",path);seed(c);Loopback socket(c);
        auto now=platform::monotonic_time_microseconds();
        c.pump_outgoing_status(now);assert(!c.online_request_); // Read-only probes do not publish own status.
        c.set_foreground(true,true);c.pump_outgoing_status(now);assert(c.online_request_&&c.online_sent_);ack(c,c.online_request_);
        c.pump_outgoing_status(now+1000000);assert(!c.online_request_);
        auto a=action(c);c.dispatch(a);c.pump_outgoing_status(now+1000000);assert(c.activity_request_&&c.activity_sent_.kind==mtproto::ApiActivity::Typing);
        auto id=c.activity_request_;mtproto::ConnectionEvent retry{mtproto::ConnectionEventType::OutgoingMessageRetried,0,id,{}, {}};retry.replacement_message_id=id+4;
        assert(c.handle_outgoing_status_event(retry)&&c.activity_request_==id+4);ack(c,c.activity_request_);
        c.pump_outgoing_status(now+2000000);assert(!c.activity_request_);
        c.dispatch(action(c,0));c.pump_outgoing_status(now+2100000);assert(c.activity_request_&&c.activity_sent_.kind==mtproto::ApiActivity::None);ack(c,c.activity_request_);
        a.account_id=2;c.dispatch(a);assert(c.activity_wanted_.kind==mtproto::ApiActivity::None);
        a=action(c);a.topic_id=55;c.dispatch(a);assert(c.activity_wanted_.kind==mtproto::ApiActivity::None);
        a=action(c);c.dispatch(a);c.activity_due_us_=0;c.pump_outgoing_status(now+2200000);assert(c.activity_request_);ack(c,c.activity_request_);
        c.set_native_input(true);c.pump_outgoing_status(now+9000000);assert(c.activity_request_);ack(c,c.activity_request_);
        c.set_native_input(false);c.pump_outgoing_status(now+9100000);assert(c.activity_sent_.kind==mtproto::ApiActivity::None);ack(c,c.activity_request_);
        c.set_foreground(false);c.pump_outgoing_status(now+9200000);assert(c.online_request_&&!c.online_sent_);ack(c,c.online_request_);
        c.pump_outgoing_status(now+100000000);assert(!c.online_request_);
        c.set_foreground(true,true);c.online_due_us_=0;c.pump_outgoing_status(now);ack(c,c.online_request_);
        c.pump_outgoing_status(now+61000000);assert(c.online_request_&&!c.online_sent_);ack(c,c.online_request_);
        c.set_foreground(true,true);c.dispatch(action(c,2));c.activity_due_us_=0;c.pump_outgoing_status(now);
        assert(c.activity_sent_.kind==mtproto::ApiActivity::RecordVoice);
        ++c.connection_generation_;c.reconcile_outgoing_context();assert(!c.activity_request_&&c.activity_wanted_.kind==mtproto::ApiActivity::None);
        c.online_due_us_=now+100000000;
        c.dispatch(action(c));c.model_.chat_open=false;c.pump_outgoing_status(now);assert(c.activity_wanted_.kind==mtproto::ApiActivity::None);c.model_.chat_open=true;
        // Actual playback identity, durable queue, duplicate collapse, SD error and retry.
        const auto index=c.canonical_index_for_peer({mtproto::ApiPeerKind::User,42,7});
        mtproto::ApiMessage voice;voice.id=9;voice.media_unread=true;voice.media_info.kind=mtproto::ApiMediaKind::Voice;c.histories_[index]={voice};
        Message m;m.id=9;m.media.kind=MediaKind::Voice;m.media.local_path="/test/voice.ogg";c.model_.messages={m};
        a=action(c);a.type=ui::UiActionType::ReadMediaContents;a.value=9;a.path=m.media.local_path;
        auto wrong=a;wrong.path="/wrong";c.dispatch(wrong);assert(c.content_receipts_.empty());
        c.dispatch(a);c.dispatch(a);assert(c.content_receipts_.size()==1&&!c.content_dirty_);
        std::vector<ContentReceipt> saved;assert(load_content_receipts(c.content_store_path(),1,saved)&&saved.size()==1);
        c.pump_outgoing_status(now);assert(c.content_request_);
        const auto receipt_id=c.content_request_;mtproto::ConnectionEvent fail{mtproto::ConnectionEventType::RpcError,420,receipt_id,"FLOOD_WAIT_2",{}};
        c.handle_connection_event(fail);assert(!c.content_request_&&c.content_receipts_.size()==1&&c.flood_wait_until_us_>0);
        c.content_due_us_=0;c.pump_outgoing_status(now);assert(!c.content_request_);c.flood_wait_until_us_=0;c.pump_outgoing_status(now);assert(c.content_request_);
        mtproto::TlWriter w;w.put_u32(0x84d19185U);w.put_i32(101);w.put_i32(1);
        mtproto::ConnectionEvent done{mtproto::ConnectionEventType::RpcResult,0,c.content_request_,{},w.take()};
        c.history_loading_=true;c.loading_peer_={mtproto::ApiPeerKind::User,42,7};
        assert(c.handle_outgoing_status_event(done));
        assert(c.history_live_changes_.mutations.size()==1&&!c.history_live_changes_.mutations[0].message.media_unread);
        c.history_loading_=false;
        assert(c.content_receipts_.empty()&&!c.histories_[index][0].media_unread&&c.update_state_.pts==101);
        assert(load_content_receipts(c.content_store_path(),1,saved)&&saved.empty());
        c.histories_[index][0].media_unread=true;c.model_.messages={m};
        ui::set_local_store_file_hook(fail_write);c.dispatch(a);assert(c.content_dirty_);c.content_due_us_=0;c.pump_outgoing_status(now);assert(!c.content_request_);
        ui::set_local_store_file_hook(nullptr);c.content_due_us_=0;c.pump_outgoing_status(now);assert(c.content_request_&&!c.content_dirty_);
        ++c.connection_generation_;c.reconcile_outgoing_context();assert(c.content_receipts_.size()==1&&!c.content_request_);
        c.session_.user_id=2;c.reconcile_outgoing_context();assert(c.content_receipts_.empty());c.session_.user_id=1;c.reconcile_outgoing_context();assert(c.content_receipts_.size()==1);
        assert(!c.handle_outgoing_status_event(done)); // Late response is owned by old connection.
        // Channel content id does not clear the same id in a direct conversation.
        cache::ForumTopicHistoryCache topic;topic.peer={mtproto::ApiPeerKind::Channel,77,8};topic.topic_id=55;topic.messages={voice};c.forum_topic_histories_={topic};
        assert(c.apply_read_message_contents({9},{mtproto::ApiPeerType::Channel,77}));assert(!c.forum_topic_histories_[0].messages[0].media_unread&&c.histories_[index][0].media_unread);
        c.connection_->pump();char bytes[4096];std::size_t received=0;
        // TCP may deliver the one-byte abridged preamble separately from the
        // encrypted frames. Wait a bounded time for bytes, not packet coalescing.
        for(int attempt=0;attempt<100&&received<=1;++attempt) {
            const auto n=recv(socket.peer,bytes,sizeof(bytes),MSG_DONTWAIT);
            if(n>0)received+=static_cast<std::size_t>(n);
            else assert(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK));
            if(received<=1)std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        assert(received>1);
    }
};
}
int main(int argc,char** argv) {
    assert(argc==2);const std::string base=argv[1];protocol();storage(base+"/receipts");keyboard_service();
    app::AppControllerTestAccess::run(base+"/controller");
    std::cout<<"Outgoing status: wire, idle/cancel/native input, scoped actions, durable receipts, SD/flood/reconnect/account isolation, cursor and keyboard ownership PASS\n";
}
