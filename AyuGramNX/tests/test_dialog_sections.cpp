#include <algorithm>
#include <cassert>
#include <iostream>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "tg3ds/app/controller.hpp"
namespace tg3ds::app {
struct AppControllerTestAccess {
 struct LocalConnection {
  int listener=-1,peer=-1;AppController& c;
  explicit LocalConnection(AppController& controller):c(controller){listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);assert(bind(listener,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);socklen_t size=sizeof(addr);assert(getsockname(listener,reinterpret_cast<sockaddr*>(&addr),&size)==0);assert(listen(listener,1)==0);c.session_.server_address="127.0.0.1";c.session_.port=ntohs(addr.sin_port);c.session_.dc_id=2;c.runtime_state_.session_id=12345;c.connection_=std::make_unique<mtproto::Connection>(c.session_,c.runtime_state_);std::string e;assert(c.connection_->start(e));peer=accept(listener,nullptr,nullptr);assert(peer>=0);c.connection_->pump();assert(c.connection_->phase()==mtproto::ConnectionPhase::Open);c.api_initialized_=true;}
  ~LocalConnection(){if(c.connection_)c.connection_->close();close(peer);close(listener);}
 };

 static void section(AppController& c, DialogSection s) {
  ui::UiAction a; a.type=ui::UiActionType::SetDialogSection;a.value=static_cast<int>(s);c.dispatch(a);
 }
 static void seed(AppController& c) {
  c.session_.user_id=1;c.session_.api_id=1;c.append_canonical_slot();c.model_.phase=AppPhase::Ready;
  for(int i=0;i<35;++i) {
   mtproto::ApiContact p;p.peer={mtproto::ApiPeerKind::User,100+i,200+i};p.title="Chat "+std::to_string(i);p.from_dialogs=true;
   if(i>=30) p.peer.kind=i==30?mtproto::ApiPeerKind::Chat:mtproto::ApiPeerKind::Channel;
   p.broadcast=i>=33;p.forum=i==32;p.writable=i!=34;
   c.contacts_.push_back(p);c.append_canonical_slot();c.recent_dialog_peers_.push_back(p.peer);
  }
  c.dialogs_confirmed_peers_=35;c.dialogs_more_available_=false;c.rebuild_model();
 }
 static void run(const std::string& base) {
  AppController c(base+".session",base);seed(c);
  const auto original=c.recent_dialog_peers_;
  assert(c.model_.dialogs.size()==37);
  section(c,DialogSection::Private);assert(c.model_.dialogs.size()==31&&c.model_.dialogs[0].kind==DialogKind::Saved);
  section(c,DialogSection::Groups);assert(c.model_.dialogs.size()==3&&c.model_.dialogs[2].forum);
  const auto target=c.contacts_[31].peer;
  c.model_.selected_dialog=1;const auto id=c.model_.dialogs[1].id;
  c.dispatch({ui::UiActionType::OpenDialog,0,{}});
  assert(c.model_.chat_open&&c.model_.dialogs.size()==37);
  assert(c.model_.dialogs[c.model_.selected_dialog].id==id&&c.history_view_peer_.user_id==target.user_id);
  // Switching/forwarding retains destinations outside the current section.
  assert(c.model_.dialogs[0].kind==DialogKind::Saved);
  section(c,DialogSection::Channels);assert(c.model_.dialog_section==DialogSection::Groups);
  c.dispatch({ui::UiActionType::BackToDialogs,0,{}});
  assert(c.model_.dialogs.size()==3&&c.model_.selected_dialog==1&&c.model_.dialogs[1].id==id);
  section(c,DialogSection::Channels);assert(c.model_.dialogs.size()==2&&!c.model_.dialogs[1].writable);
  ui::UiAction open;open.type=ui::UiActionType::OpenDialogAt;open.dialog_index=1;c.dispatch(open);
  assert(c.history_view_peer_.user_id==134&&c.peer_for_dialog(c.model_.selected_dialog).user_id==134);
  c.dispatch({ui::UiActionType::BackToDialogs,0,{}});
  c.model_.contact_filter="33";c.rebuild_model();assert(c.model_.dialogs.size()==1&&c.peer_for_dialog(0).user_id==133);
  c.model_.contact_filter="absent";c.rebuild_model();assert(c.model_.dialogs.empty());
  c.contact_search_peers_={c.contacts_[34].peer};c.rebuild_model();assert(c.model_.dialogs.size()==1&&c.model_.dialogs[0].server_search_match);
  c.contact_search_peers_.clear();c.model_.contact_filter.clear();
  c.archived_dialog_peers_={c.contacts_[33].peer,c.contacts_[30].peer};c.model_.archive_open=true;c.rebuild_model();
  assert(c.model_.dialogs.size()==1&&c.peer_for_dialog(0).user_id==133);
  section(c,DialogSection::Groups);assert(c.model_.dialogs.size()==1&&c.peer_for_dialog(0).user_id==130);
  section(c,DialogSection::Private);assert(c.model_.dialogs.empty());
  section(c,DialogSection::All);assert(c.model_.dialogs.size()==2);
  c.model_.archive_open=false;c.rebuild_model();
  section(c,DialogSection::Groups);c.model_.selected_dialog=2;c.dispatch({ui::UiActionType::OpenDialog,0,{}});
  assert(c.model_.forum_open&&c.active_forum_peer_.user_id==132);
  c.dispatch({ui::UiActionType::BackToDialogs,0,{}});assert(!c.model_.forum_open&&c.model_.dialogs.size()==3&&c.model_.selected_dialog==2);
  assert(c.recent_dialog_peers_.size()==original.size());
  for(std::size_t i=0;i<original.size();++i)assert(c.recent_dialog_peers_[i].user_id==original[i].user_id);

  // Cached matching peers beyond the confirmed prefix cannot stall paging.
  LocalConnection socket(c);c.dialogs_more_available_=true;c.dialogs_confirmed_peers_=30;c.dialogs_offset_date_=1700000100;c.dialogs_offset_id_=100;c.dialogs_offset_peer_=c.contacts_[29].peer;
  section(c,DialogSection::Channels);assert(c.dialogs_loading_&&c.dialogs_loading_more_&&c.dialogs_request_id_!=0);
  const auto request=c.dialogs_request_id_;section(c,DialogSection::Groups);assert(c.dialogs_request_id_==request);
  c.dialogs_request_id_=0;c.dialogs_loading_=false;c.dialogs_loading_more_=false;c.dialogs_more_available_=false;
  c.model_.archive_open=true;c.archived_dialog_peers_={c.contacts_[0].peer};c.archive_confirmed_peers_=1;c.archive_more_available_=true;c.archive_offset_date_=1700000000;c.archive_offset_id_=90;c.archive_offset_peer_=c.contacts_[0].peer;c.rebuild_model();
  assert(c.model_.dialogs.empty());section(c,DialogSection::Channels);
  assert(c.model_.dialogs.empty()&&c.dialogs_loading_&&c.dialogs_loading_folder_id_==1);
  c.dialogs_request_id_=0;c.dialogs_loading_=false;c.dialogs_loading_more_=false;c.archive_more_available_=false;
  section(c,DialogSection::All);assert(c.model_.dialogs.size()==1);
  ui::UiAction invalid;invalid.type=ui::UiActionType::SetDialogSection;invalid.value=99;c.dispatch(invalid);assert(c.model_.dialog_section==DialogSection::All);
 }
};
}
int main(int argc,char** argv){assert(argc==2);tg3ds::app::AppControllerTestAccess::run(std::string(argv[1])+"/sections");std::cout<<"Dialog sections: classification, peer identity, open/back/forum, search, archive, sparse/empty pagination passed\n";}
