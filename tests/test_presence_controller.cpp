#include <algorithm>
#include <cassert>
#include <iostream>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "tg3ds/app/controller.hpp"
namespace tg3ds::app {
struct AppControllerTestAccess {
 static void seed(AppController& c) {
  c.session_.user_id=1;c.session_.api_id=1;c.histories_.assign(1,{});c.history_loaded_.assign(1,true);c.history_complete_.assign(1,false);c.unread_counts_.assign(1,0);c.dialog_previews_.assign(1,{});c.read_inbox_max_ids_.assign(1,0);c.server_read_inbox_max_ids_.assign(1,0);c.read_outbox_max_ids_.assign(1,0);c.read_report_due_us_.assign(1,0);c.has_update_state_=true;c.update_state_={100,0,1700000000,1,0};c.model_.chat_open=true;c.model_.phase=AppPhase::Ready;c.rebuild_model();
 }
 struct LocalConnection {
  int listener=-1,peer=-1;AppController& c;
  explicit LocalConnection(AppController& controller):c(controller){listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);assert(bind(listener,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);socklen_t size=sizeof(addr);assert(getsockname(listener,reinterpret_cast<sockaddr*>(&addr),&size)==0);assert(listen(listener,1)==0);c.session_.server_address="127.0.0.1";c.session_.port=ntohs(addr.sin_port);c.session_.dc_id=2;c.runtime_state_.session_id=12345;c.connection_=std::make_unique<mtproto::Connection>(c.session_,c.runtime_state_);std::string e;assert(c.connection_->start(e));peer=accept(listener,nullptr,nullptr);assert(peer>=0);c.connection_->pump();assert(c.connection_->phase()==mtproto::ConnectionPhase::Open);c.api_initialized_=true;}
  ~LocalConnection(){if(c.connection_)c.connection_->close();close(peer);close(listener);}
 };

static void run(const std::string& base) {
 AppController c(base+".session",base);seed(c);LocalConnection local(c);
 mtproto::ApiUser user;user.id=42;user.first_name="Alice";user.has_access_hash=true;user.access_hash=7;
 user.presence=mtproto::ApiPresence::Online;user.presence_time=2000000000;
 const auto canonical=c.ensure_user_dialog(user);assert(canonical!=static_cast<std::size_t>(-1));
 c.recent_dialog_peers_.push_back({mtproto::ApiPeerKind::User,42,7});c.rebuild_model();
 c.model_.selected_dialog=c.dialog_index_for_peer({mtproto::ApiPeerKind::User,42,7});c.model_.chat_open=true;c.refresh_presence();
 assert(c.model_.active_presence=="Online");
 mtproto::ApiUpdate u;u.kind=mtproto::ApiUpdateKind::Typing;u.peer={mtproto::ApiPeerType::User,42};u.actor=u.peer;u.activity=mtproto::ApiActivity::Typing;
 mtproto::UpdatesResult push;push.date=static_cast<std::int32_t>(platform::unix_time_microseconds()/1000000);push.updates={u};
 const auto state=c.update_state_;assert(!c.apply_updates(push));assert(c.model_.active_presence=="typing…");
 assert(!c.refresh_after_updates_&&!c.force_dialog_refresh_after_updates_&&c.updates_request_id_==0);
 assert(c.update_state_.date==state.date&&c.update_state_.pts==state.pts&&c.update_state_.seq==state.seq);
 u.activity=mtproto::ApiActivity::None;push.updates={u};c.apply_updates(push);assert(c.model_.active_presence=="Online");
 u.activity=mtproto::ApiActivity::Typing;push.updates={u};push.date-=10;c.apply_updates(push);assert(c.model_.active_presence=="Online");
 push.date=0;push.updates[0].topic_id=55;c.apply_updates(push);assert(c.model_.active_presence=="Online");
 c.model_.active_topic_id=55;c.refresh_presence();assert(c.model_.active_presence=="typing…");c.model_.active_topic_id=0;
 c.model_.phase=AppPhase::NetworkUnavailable;c.refresh_presence();assert(c.model_.active_presence.empty());
 c.model_.phase=AppPhase::Ready;c.refresh_presence();assert(c.model_.active_presence.empty());
 u.kind=mtproto::ApiUpdateKind::UserStatus;u.presence=mtproto::ApiPresence::LastWeek;push.updates={u};c.apply_updates(push);assert(c.model_.active_presence=="Last seen within a week");
 ++c.connection_generation_;c.refresh_presence();assert(c.model_.active_presence.empty());
 c.apply_updates(push);assert(!c.model_.active_presence.empty());c.session_.user_id=99;c.refresh_presence();assert(c.model_.active_presence.empty());
 c.has_update_state_=false;c.update_sync_again_=false;c.apply_updates(push);assert(!c.update_sync_again_&&!c.force_dialog_refresh_after_updates_);
}
};
}
int main(){char path[]="/tmp/tg3ds-presence-controller.XXXXXX";assert(mkdtemp(path));tg3ds::app::AppControllerTestAccess::run(std::string(path)+"/state");std::cout<<"Presence controller: no refresh/cache cursor churn, delayed update, topic, offline, reconnect/account reset PASS\n";}
