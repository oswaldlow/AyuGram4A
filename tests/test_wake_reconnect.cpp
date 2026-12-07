// Production controller; all traffic is restricted to a synthetic loopback peer.
#include "tg3ds/app/controller.hpp"
#include "tg3ds/client_config.hpp"
#include <cassert>
#include <filesystem>
#include <iostream>
#include <thread>
#include <chrono>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
using namespace tg3ds;
namespace tg3ds::app {
struct AppControllerTestAccess {
    struct Listener {
        int fd=socket(AF_INET,SOCK_STREAM,0); unsigned short port=0;
        Listener() { assert(fd>=0); sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            assert(bind(fd,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0);socklen_t n=sizeof(a);
            assert(getsockname(fd,reinterpret_cast<sockaddr*>(&a),&n)==0);port=ntohs(a.sin_port);assert(listen(fd,8)==0); }
        ~Listener(){close(fd);}
    };
    static void seed(AppController& c,const Listener& listener) {
        c.session_.user_id=1;c.session_.dc_id=2;c.session_.api_id=1;c.session_.auth_key.fill(7);
        c.session_.server_address="127.0.0.1";c.session_.port=listener.port;c.runtime_state_.reset(12345);
        c.histories_.assign(1,{});c.history_loaded_.assign(1,true);c.history_complete_.assign(1,false);
        c.unread_counts_.assign(1,0);c.dialog_previews_.assign(1,{});
        c.read_inbox_max_ids_.assign(1,0);c.server_read_inbox_max_ids_.assign(1,0);
        c.read_outbox_max_ids_.assign(1,0);c.read_report_due_us_.assign(1,0);
        mtproto::ApiUser user;user.id=42;user.first_name="Synthetic";user.has_access_hash=true;user.access_hash=7;c.ensure_user_dialog(user);
        c.recent_dialog_peers_.push_back({mtproto::ApiPeerKind::User,42,7});c.rebuild_model();
        c.model_.selected_dialog=c.dialog_index_for_peer({mtproto::ApiPeerKind::User,42,7});c.model_.phase=AppPhase::Ready;
    }
    static int connected(AppController& c,Listener& listener) {
        assert(c.connection_);int peer=accept(listener.fd,nullptr,nullptr);assert(peer>=0);
        for(int i=0;i<100&&!c.dialogs_request_id_;++i) { c.pump();std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        assert(c.connection_&&c.connection_->phase()==mtproto::ConnectionPhase::Open);
        assert(c.dialogs_request_id_&&c.dialogs_loading_);return peer;
    }
    static void run(const std::string& root) {
        Listener listener;
        {
            AppController c(root+"/startup.session",root+"/startup.state");seed(c,listener);
            assert(save_session(root+"/startup.session",c.session_,error_));
            platform::set_network_link_test_ready(0);c.initialize();
            assert(!c.connection_&&c.next_reconnect_us_>0&&c.reconnect_attempt_==0);
            for(int i=0;i<4;++i) {c.next_reconnect_us_=1;c.pump();assert(!c.connection_&&c.reconnect_attempt_==0);}
            platform::set_network_link_test_ready(1);c.next_reconnect_us_=1;c.pump();int peer=connected(c,listener);
            close(peer);std::cout<<"PASS startup waits for Wi-Fi then starts dialog sync without Y\n";
        }
        for(auto phase:{AppPhase::Ready,AppPhase::Connecting,AppPhase::Error}) {
            AppController c(root+"/manual.session",root+"/manual.state");seed(c,listener);c.model_.phase=phase;
            platform::set_network_link_test_ready(0);ui::UiAction refresh;refresh.type=ui::UiActionType::Refresh;c.dispatch(refresh);
            assert(!c.connection_&&c.next_reconnect_us_>0&&c.model_.phase==AppPhase::Connecting);
            platform::set_network_link_test_ready(1);c.next_reconnect_us_=1;c.pump();int peer=connected(c,listener);close(peer);
        }
        std::cout<<"PASS one Refresh reconnects missing transport for Ready/Connecting/Error\n";
        {
            AppController c(root+"/sleep.session",root+"/sleep.state");seed(c,listener);c.model_.chat_open=true;
            const auto selected=c.model_.selected_dialog;
            assert(c.start_connection());int first=connected(c,listener);
            c.suspend_for_sleep();c.suspend_for_sleep();assert(c.suspended_&&!c.connection_);
            c.next_reconnect_us_=1;c.pump();c.retry_connection();assert(!c.connection_);
            platform::set_network_link_test_ready(0);c.resume_after_sleep();assert(!c.suspended_&&!c.connection_&&c.next_reconnect_us_>0);
            assert(c.model_.chat_open&&c.model_.selected_dialog==selected);
            platform::set_network_link_test_ready(1);c.next_reconnect_us_=1;c.pump();int second=connected(c,listener);
            assert(c.refresh_open_history_after_dialogs_);
            mtproto::DialogsResult page;page.not_modified=true;c.finish_dialogs_load(page);
            assert(!c.refresh_open_history_after_dialogs_&&c.history_request_id_&&c.history_loading_);
            assert(c.model_.chat_open&&c.model_.selected_dialog==selected);
            const auto now=platform::monotonic_time_microseconds();c.schedule_reconnect("synthetic loss");
            assert(c.next_reconnect_us_>now&&c.next_reconnect_us_<now+6000000);
            close(first);close(second);
            std::cout<<"PASS sleep is idempotent, suspended pump stays closed, wake restores open history automatically; monotonic retry\n";
        }
        platform::set_network_link_test_ready(-1);
    }
    static inline std::string error_;
};
}
int main(){static_assert(client_config::kApiId==0);char root[]="/tmp/tg3ds-wake.XXXXXX";assert(mkdtemp(root));app::AppControllerTestAccess::run(root);std::cout<<"PASS wake/reconnect regressions\n";}
