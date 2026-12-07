#include <algorithm>
#include <cassert>
#include <iostream>
#include <chrono>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
#include "tg3ds/ui/local_store.hpp"
using namespace tg3ds;
using namespace tg3ds::mtproto;
namespace c=tg3ds::mtproto::tl_schema::ctor;
int bulk_write_attempts=0;
bool reject_bulk_write=false;
bool count_bulk_write(const char* op,const std::string&,const std::string&) {
 if(std::string(op)=="write"){++bulk_write_attempts;return !reject_bulk_write;}return true;
}
std::vector<std::uint8_t> bulk_snapshot(char text) {
 TlWriter w;w.put_u32(c::updates);w.put_u32(0x1cb5c415);w.put_i32(100);
 for(int i=0;i<100;++i){w.put_u32(c::updateDraftMessage);w.put_u32(0);w.put_u32(c::peerUser);w.put_i64(1000+i);w.put_u32(c::draftMessage);w.put_u32(0);w.put_string(std::string(512,text));w.put_i32(1700000000);}
 w.put_u32(0x1cb5c415);w.put_i32(0);w.put_u32(0x1cb5c415);w.put_i32(0);w.put_i32(1700000000);w.put_i32(0);return w.take();
}
std::vector<std::uint8_t> snapshot(const std::string& text,int topic=0,int mode=0) {
    TlWriter w;w.put_u32(c::updates);w.put_u32(0x1cb5c415);w.put_i32(1);
    w.put_u32(c::updateDraftMessage);w.put_u32(topic?1:0);w.put_u32(c::peerUser);w.put_i64(42);if(topic)w.put_i32(topic);
    w.put_u32(c::draftMessage);w.put_u32((mode==1||mode==2?8:0)|(mode==3?128:0)|(topic?16:0));
    if(topic){w.put_u32(c::inputReplyToMessage);w.put_u32(1);w.put_i32(0);w.put_i32(topic);}
    w.put_string(text);
    if(mode==1||mode==2){w.put_u32(0x1cb5c415);w.put_i32(1);w.put_u32(mode==1?0xc8cf05f8:0xbd610bc9);w.put_i32(0);w.put_i32(2);if(mode==1)w.put_i64(-77);}
    w.put_i32(1700000000);if(mode==3)w.put_i64(55);
    w.put_u32(0x1cb5c415);w.put_i32(0);w.put_u32(0x1cb5c415);w.put_i32(0);w.put_i32(1700000000);w.put_i32(0);return w.take();
}
void protocol() {
    UpdatesResult out;std::string error;
    for(int mode=0;mode<4;++mode)for(int topic:{0,1,55}) {
        const auto bytes=snapshot("😀hello",topic,mode);assert(parse_updates(bytes,out,error));
        assert(!out.has_unhandled&&out.updates.size()==1);const auto& u=out.updates[0];
        assert(u.kind==ApiUpdateKind::Draft&&u.peer.id==42&&u.topic_id==topic&&u.draft.text=="😀hello");
        assert(u.draft.supported==(mode<3));if(mode==1)assert(u.draft.entities[0].related_id==-77);
        for(std::size_t n=0;n<bytes.size();++n)assert(!parse_updates({bytes.begin(),bytes.begin()+n},out,error));
    }
    ApiInputPeer peer{ApiPeerKind::Channel,7,8};ApiDraft d;d.text="hello";
    for(int topic:{0,1,55}) {
        const auto bytes=make_save_draft(peer,d,topic);TlReader rd(bytes);std::uint32_t ctor,flags;std::int32_t id,top;
        assert(rd.get_u32(ctor)&&ctor==0xad0fa15cU&&rd.get_u32(flags)&&flags==(topic?16:0));
        if(topic)assert(rd.get_u32(ctor)&&ctor==c::inputReplyToMessage&&rd.get_u32(flags)&&flags==1&&rd.get_i32(id)&&id==0&&rd.get_i32(top)&&top==topic);
        assert(rd.get_u32(ctor)&&ctor==0x27bcbbfcU);
    }
    assert(make_save_draft({ApiPeerKind::User,42,1},d,55).empty());
    d.supported=false;assert(make_save_draft(peer,d).empty());
}
namespace tg3ds::app {
struct AppControllerTestAccess {
 static void bulk(const std::string& base) {
  AppController ctl(base+".session",base);ctl.session_.user_id=1;ctl.reconcile_cloud_context();
  const auto response=[&](char text){
   ctl.cloud_request_=123;ctl.cloud_fetch_serial_=ctl.cloud_live_serial_;ctl.cloud_saving_=false;
   ConnectionEvent e;e.type=ConnectionEventType::RpcResult;e.value=123;e.body=bulk_snapshot(text);
   assert(ctl.handle_cloud_draft_event(e));
  };
  ui::set_local_store_file_hook(count_bulk_write);bulk_write_attempts=0;
  response('a');assert(bulk_write_attempts==1 && ctl.model_.cloud_drafts.size()==100 && ctl.cloud_storage_ok_);
  const auto live=ctl.cloud_live_serial_;const auto revision=ctl.model_.cloud_drafts.front().revision;
  bulk_write_attempts=0;const auto start=std::chrono::steady_clock::now();response('a');
  const auto micros=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
  assert(bulk_write_attempts==0 && ctl.cloud_live_serial_>live && ctl.model_.cloud_drafts.front().revision>revision);
  // A failed batch is never acknowledged as durable. Its entire in-memory
  // state retries once even when the subsequent server snapshot is identical.
  reject_bulk_write=true;response('b');assert(bulk_write_attempts==1 && !ctl.cloud_storage_ok_);
  for(const auto& r:ctl.model_.cloud_drafts)assert(r.remote.state.text==std::string(512,'b'));
  reject_bulk_write=false;bulk_write_attempts=0;response('b');assert(bulk_write_attempts==1 && ctl.cloud_storage_ok_);
  std::vector<CloudDraftRecord> disk;assert(load_cloud_drafts(base+".draft-sync",1,disk) && disk.size()==100);
  for(const auto& r:disk)assert(r.local.state.text==std::string(512,'b'));
  // An equal live push remains causal: it invalidates a travelling snapshot.
  ctl.cloud_request_=123;ctl.cloud_fetch_serial_=ctl.cloud_live_serial_;
  ApiUpdate same;same.kind=ApiUpdateKind::Draft;same.peer={ApiPeerType::User,1000};same.draft.text=std::string(512,'b');
  bulk_write_attempts=0;ctl.apply_cloud_draft(same);assert(bulk_write_attempts==0);
  ConnectionEvent stale;stale.type=ConnectionEventType::RpcResult;stale.value=123;stale.body=bulk_snapshot('a');
  assert(ctl.handle_cloud_draft_event(stale));assert(ctl.model_.cloud_drafts.front().remote.state.text==std::string(512,'b'));
  ui::set_local_store_file_hook(nullptr);
  std::cout<<"Cloud batch100: first/change/retry one commit; no-op zero writes ("<<micros<<" us); causal equal push PASS\n";
 }
 static void seed(AppController& c) {
  c.session_.user_id=1;c.session_.api_id=1;c.histories_.assign(1,{});c.history_loaded_.assign(1,true);c.history_complete_.assign(1,false);c.unread_counts_.assign(1,0);c.dialog_previews_.assign(1,{});c.read_inbox_max_ids_.assign(1,0);c.server_read_inbox_max_ids_.assign(1,0);c.read_outbox_max_ids_.assign(1,0);c.read_report_due_us_.assign(1,0);c.has_update_state_=true;c.update_state_={100,0,1700000000,1,0};c.model_.chat_open=true;c.model_.phase=AppPhase::Ready;c.rebuild_model();
 }
 struct LocalConnection {
  int listener=-1,peer=-1;AppController& c;
  explicit LocalConnection(AppController& controller):c(controller){listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);assert(bind(listener,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);socklen_t size=sizeof(addr);assert(getsockname(listener,reinterpret_cast<sockaddr*>(&addr),&size)==0);assert(listen(listener,1)==0);c.session_.server_address="127.0.0.1";c.session_.port=ntohs(addr.sin_port);c.session_.dc_id=2;c.runtime_state_.session_id=12345;c.connection_=std::make_unique<mtproto::Connection>(c.session_,c.runtime_state_);std::string e;assert(c.connection_->start(e));peer=accept(listener,nullptr,nullptr);assert(peer>=0);c.connection_->pump();assert(c.connection_->phase()==mtproto::ConnectionPhase::Open);c.api_initialized_=true;}
  ~LocalConnection(){if(c.connection_)c.connection_->close();close(peer);close(listener);}
 };

static void run(const std::string& base) {
 AppController ctl(base+".session",base);seed(ctl);LocalConnection connection(ctl);
 ApiUser user;user.id=42;user.first_name="Test";user.has_access_hash=true;user.access_hash=7;
 ctl.ensure_user_dialog(user);ctl.recent_dialog_peers_.push_back({ApiPeerKind::User,42,7});ctl.rebuild_model();
 ctl.reconcile_cloud_context();
 const auto push=[&](const std::string& text){UpdatesResult u;std::string err;assert(parse_updates(snapshot(text),u,err));ctl.apply_updates(u);};
 const auto draft=[&]() -> CloudDraftRecord& {assert(ctl.model_.cloud_drafts.size()==1);return ctl.model_.cloud_drafts.front();};
 const auto action=[&](ui::UiActionType kind,const std::string& text,int value=0,std::uint64_t revision=0){ui::UiAction a{kind};a.account_id=1;a.dialog_id=42;a.draft=text;a.value=value;a.draft_revision=revision;ctl.dispatch(a);};
 const auto response=[&](const std::vector<std::uint8_t>& bytes){ConnectionEvent e;e.type=ConnectionEventType::RpcResult;e.value=ctl.cloud_request_;e.body=bytes;assert(ctl.handle_cloud_draft_event(e));};
 // Incoming ordinary formatting, a style-only edit, preflight and durable ACK.
 UpdatesResult formatted;std::string formatted_error;assert(parse_updates(snapshot("format",0,2),formatted,formatted_error));ctl.apply_updates(formatted);
 assert(draft().local.supported&&draft().local.state.entities.size()==1);
 ui::UiAction styled{ui::UiActionType::BeginDraft};styled.account_id=1;styled.dialog_id=42;styled.draft="format";
 styled.entities=draft().local.state.entities;ctl.dispatch(styled);
 styled.type=ui::UiActionType::EndDraft;styled.entities.push_back({0,2,0,{},MessageEntityKind::Spoiler});ctl.dispatch(styled);
 assert(draft().dirty&&!draft().conflict);ctl.cloud_due_us_=0;ctl.pump_cloud_drafts();response(snapshot("format",0,2));
 assert(ctl.cloud_saving_&&ctl.cloud_submitted_.state.entities.size()==2);
 TlWriter styled_yes;styled_yes.put_u32(0x997275b5);response(styled_yes.data());assert(!draft().dirty);
 std::vector<CloudDraftRecord> styled_saved;assert(load_cloud_drafts(base+".draft-sync",1,styled_saved));assert(styled_saved[0].local.state.entities.size()==2);
 push("phone");assert(draft().local.state.text=="phone"&&!draft().dirty);
 assert(!ctl.refresh_after_updates_&&!ctl.force_dialog_refresh_after_updates_);
 action(ui::UiActionType::BeginDraft,"phone");push("phone newer");
 assert(draft().local.state.text=="phone"&&draft().conflict&&draft().editing);
 action(ui::UiActionType::EndDraft,"3ds offline edit");assert(draft().conflict&&!draft().editing);
 const auto rev=draft().revision;action(ui::UiActionType::ResolveDraft,"",0,rev-1);assert(draft().conflict);
 action(ui::UiActionType::ResolveDraft,"",0,rev);assert(!draft().conflict&&draft().dirty);
 // Durable local/base/remote and empty tombstones survive a restart, account binding does not.
 std::vector<CloudDraftRecord> saved;assert(load_cloud_drafts(base+".draft-sync",1,saved));
 assert(saved.size()==1&&saved[0].dirty&&saved[0].registered&&!saved[0].editing&&saved[0].base.state.text=="phone newer");
 assert(!load_cloud_drafts(base+".draft-sync",2,saved));
 ctl.cloud_due_us_=0;ctl.pump_cloud_drafts();assert(ctl.cloud_request_&&!ctl.cloud_saving_);
 response(snapshot("phone newer"));assert(ctl.cloud_request_&&ctl.cloud_saving_);
 push("new text during save");TlWriter yes;yes.put_u32(0x997275b5);response(yes.data());
 assert(draft().remote.state.text=="new text during save"&&draft().local.state.text=="new text during save");
 action(ui::UiActionType::BeginDraft,"new text during save");action(ui::UiActionType::EndDraft,"");
 push("do not clear this");assert(draft().conflict&&draft().local.state.text.empty()&&draft().remote.state.text=="do not clear this");
 ctl.cloud_due_us_=0;ctl.pump_cloud_drafts();assert(ctl.cloud_request_);response(snapshot("do not clear this"));assert(!ctl.cloud_request_);
 // Explicit cloud resolution, then normal offline change and successful preflight/save.
 action(ui::UiActionType::ResolveDraft,"",1,draft().revision);assert(draft().local.state.text=="do not clear this");
 action(ui::UiActionType::BeginDraft,"do not clear this");action(ui::UiActionType::EndDraft,"ordinary edit");
 ctl.cloud_due_us_=0;ctl.pump_cloud_drafts();response(snapshot("do not clear this"));assert(ctl.cloud_saving_&&ctl.cloud_request_);response(yes.data());
 assert(draft().local.state.text=="ordinary edit"&&!draft().dirty&&!draft().conflict);
 // A push while getAllDrafts is in flight invalidates the entire stale snapshot.
 ctl.cloud_due_us_=0;ctl.pump_cloud_drafts();push("latest phone");response(snapshot("ordinary edit"));assert(draft().remote.state.text=="latest phone");
 // A rich subdialog cannot block or overwrite the ordinary peer draft.
 ApiUpdate scoped;scoped.kind=ApiUpdateKind::Draft;scoped.peer={ApiPeerType::User,42};scoped.draft.separate_scope=true;scoped.draft.text="subdialog";
 ctl.apply_cloud_draft(scoped);assert(draft().remote.state.text=="latest phone");
 // SD write failure suppresses network writes while the independent UI store keeps text.
 ui::set_local_store_file_hook([](const char*,const std::string&,const std::string&){return false;});
 action(ui::UiActionType::EndDraft,"SD failure text");assert(!ctl.cloud_storage_ok_);ctl.cloud_due_us_=0;ctl.pump_cloud_drafts();assert(!ctl.cloud_request_);
 ui::set_local_store_file_hook(nullptr);action(ui::UiActionType::EndDraft,"SD failure text");assert(ctl.cloud_storage_ok_);
 // Link-preview suppression is preserved as an unsupported option until send supports it.
 ApiUpdate option;option.kind=ApiUpdateKind::Draft;option.peer={ApiPeerType::User,42};option.draft.text="preview disabled";option.draft.no_webpage=true;ctl.apply_cloud_draft(option);
 assert(!draft().remote.supported&&draft().conflict);
 draft().local=draft().remote;action(ui::UiActionType::BeginDraft,"separate local text");assert(!draft().local.no_webpage);
 push("latest phone");
 // A newer independent SD checkpoint explicitly has no trustworthy base.
 action(ui::UiActionType::BeginDraft,"newer SD checkpoint",2);action(ui::UiActionType::EndDraft,"newer SD checkpoint");assert(draft().conflict);
 action(ui::UiActionType::ResolveDraft,"",1,draft().revision);
 // Older unbound v4 text must conflict on first contact, never overwrite phone.
 draft().registered=false;action(ui::UiActionType::BeginDraft,"legacy SD draft",1);action(ui::UiActionType::EndDraft,"legacy SD draft");assert(draft().conflict);
 // Rich drafts cannot be resolved into a simplified write, but local text remains editable.
 UpdatesResult rich;std::string err;assert(parse_updates(snapshot("media draft",0,3),rich,err));ctl.apply_updates(rich);
 action(ui::UiActionType::ResolveDraft,"",0,draft().revision);assert(draft().conflict&&!draft().remote.supported);
 action(ui::UiActionType::EndDraft,"keep local");assert(draft().local.state.text=="keep local"&&draft().conflict);
 ctl.cloud_due_us_=0;ctl.pump_cloud_drafts();const auto old_request=ctl.cloud_request_;assert(old_request);
 ++ctl.connection_generation_;ctl.reconcile_cloud_context();assert(!ctl.cloud_request_);
 ConnectionEvent stale;stale.type=ConnectionEventType::RpcResult;stale.value=old_request;stale.body=snapshot("stale");assert(!ctl.handle_cloud_draft_event(stale));assert(draft().local.state.text=="keep local");
 ctl.session_.user_id=99;ctl.reconcile_cloud_context();assert(ctl.model_.cloud_drafts.empty());
}
};
}
int main(){protocol();char path[]="/tmp/tg3ds-cloud-drafts.XXXXXX";assert(mkdtemp(path));tg3ds::app::AppControllerTestAccess::bulk(std::string(path)+"/bulk");tg3ds::app::AppControllerTestAccess::run(std::string(path)+"/state");std::cout<<"Cloud drafts: layer229/UTF16/truncation/topic routing, conflict/legacy/offline durability, stale snapshot/save ACK, clears, rich protection, reconnect/account PASS\n";}
