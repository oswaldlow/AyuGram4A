#include <algorithm>
#include <cassert>
#include <iostream>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
#include "profile_fixture.hpp"

namespace tg3ds::app {
struct AppControllerTestAccess {
 using Bytes=std::vector<std::uint8_t>;
 static void vec(mtproto::TlWriter& w,int n){w.put_u32(0x1cb5c415);w.put_i32(n);}
 static mtproto::ApiMessage msg(int id,std::int64_t peer=1) {mtproto::ApiMessage m;m.id=id;m.peer={mtproto::ApiPeerType::User,peer};m.timestamp=1700000000+id;m.text="body "+std::to_string(id);return m;}
 static void write_message(mtproto::TlWriter& w,const mtproto::ApiMessage& m) {
  const bool topic=m.topic_id>0;const bool reply=m.reply_to_message_id>0;const bool poll=m.poll.id!=0;
  w.put_u32(mtproto::tl_schema::ctor::message);w.put_u32((m.outgoing?2:0)|((topic||reply)?1<<3:0)|(poll?1<<9:0));w.put_u32(0);w.put_i32(m.id);
  w.put_u32(m.peer.type==mtproto::ApiPeerType::Channel?mtproto::tl_schema::ctor::peerChannel:mtproto::tl_schema::ctor::peerUser);w.put_i64(m.peer.id);
  if(topic||reply){w.put_u32(mtproto::tl_schema::ctor::messageReplyHeader);w.put_u32((topic?1<<1:0)|(reply?1<<4:0));if(reply)w.put_i32(m.reply_to_message_id);if(topic)w.put_i32(m.topic_id);}
  w.put_i32(m.timestamp);w.put_string(m.text);
  if(poll){
   w.put_u32(mtproto::tl_schema::ctor::messageMediaPoll);w.put_u32(0);w.put_u32(mtproto::tl_schema::ctor::poll);w.put_i64(m.poll.id);w.put_u32(0);
   w.put_u32(mtproto::tl_schema::ctor::textWithEntities);w.put_string(m.poll.question);vec(w,0);vec(w,2);
   for(int n=0;n<2;++n){w.put_u32(mtproto::tl_schema::ctor::pollAnswer);w.put_u32(0);w.put_u32(mtproto::tl_schema::ctor::textWithEntities);w.put_string(n?"No":"Yes");vec(w,0);w.put_bytes({static_cast<std::uint8_t>(n)});}
   w.put_i64(0);w.put_u32(mtproto::tl_schema::ctor::pollResults);w.put_u32(4);w.put_i32(m.poll.total_voters);
  }
 }
 static Bytes history(const std::vector<mtproto::ApiMessage>& messages) {mtproto::TlWriter w;w.put_u32(0x1d73e7ea);vec(w,static_cast<int>(messages.size()));for(const auto& m:messages)write_message(w,m);vec(w,0);vec(w,0);vec(w,0);return w.take();}
 static Bytes updates(const mtproto::ApiMessage& m){mtproto::TlWriter w;w.put_u32(mtproto::tl_schema::ctor::updates);vec(w,1);w.put_u32(mtproto::tl_schema::ctor::updateEditMessage);write_message(w,m);w.put_i32(101);w.put_i32(1);vec(w,0);vec(w,0);w.put_i32(1700000001);w.put_i32(2);return w.take();}
 static void seed(AppController& c) {
  c.session_.user_id=1;c.session_.api_id=1;c.histories_.assign(1,{msg(10)});c.history_loaded_.assign(1,true);c.history_complete_.assign(1,false);c.unread_counts_.assign(1,0);c.dialog_previews_.assign(1,msg(10));c.read_inbox_max_ids_.assign(1,0);c.server_read_inbox_max_ids_.assign(1,0);c.read_outbox_max_ids_.assign(1,0);c.read_report_due_us_.assign(1,0);c.has_update_state_=true;c.update_state_={100,0,1700000000,1,0};c.model_.chat_open=true;c.model_.phase=AppPhase::Ready;c.rebuild_model();
 }
 struct LocalConnection {
  int listener=-1,peer=-1;AppController& c;
  explicit LocalConnection(AppController& controller):c(controller){listener=socket(AF_INET,SOCK_STREAM,0);assert(listener>=0);sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);assert(bind(listener,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);socklen_t size=sizeof(addr);assert(getsockname(listener,reinterpret_cast<sockaddr*>(&addr),&size)==0);assert(listen(listener,1)==0);c.session_.server_address="127.0.0.1";c.session_.port=ntohs(addr.sin_port);c.session_.dc_id=2;c.runtime_state_.session_id=12345;c.connection_=std::make_unique<mtproto::Connection>(c.session_,c.runtime_state_);std::string e;assert(c.connection_->start(e));peer=accept(listener,nullptr,nullptr);assert(peer>=0);c.connection_->pump();assert(c.connection_->phase()==mtproto::ConnectionPhase::Open);c.api_initialized_=true;}
  ~LocalConnection(){if(c.connection_)c.connection_->close();close(peer);close(listener);}
 };
 static ui::UiAction action(AppController& c,ui::UiActionType type,int id=0){ui::UiAction a;a.type=type;a.dialog_index=c.model_.selected_dialog;a.dialog_id=c.model_.dialogs[a.dialog_index].id;a.topic_id=c.active_topic_id_;a.value=id;return a;}
 static void reply(AppController& c,const Bytes& body){mtproto::ConnectionEvent event;event.type=mtproto::ConnectionEventType::RpcResult;event.value=c.message_tool_.request_id;event.body=body;assert(c.handle_message_tool_event(event));}
 static void search(const std::string& base){
  AppController c(base+".session",base);seed(c);LocalConnection socket(c);auto a=action(c,ui::UiActionType::SearchMessages);a.draft="first";c.dispatch(a);const auto old=c.message_tool_.request_id;assert(old!=0);
  a.draft="second";c.dispatch(a);assert(c.message_tool_.request_id!=0&&c.message_tool_.request_id!=old);
  mtproto::ConnectionEvent late;late.type=mtproto::ConnectionEventType::RpcResult;late.value=old;late.body=history({msg(90)});assert(!c.handle_message_tool_event(late));assert(c.model_.message_search_results.empty());
  std::vector<mtproto::ApiMessage> page;for(int n=1;n<=20;++n)page.push_back(msg(n));page.push_back(msg(100,999));reply(c,history(page));assert(c.model_.message_search_results.size()==20&&c.model_.message_search_results.front().id==20&&c.model_.message_search_results.back().id==1&&c.model_.message_search_more);
  a=action(c,ui::UiActionType::LoadMoreMessageSearch);c.dispatch(a);assert(c.message_tool_.offset_id==1);reply(c,history({msg(1)}));assert(!c.model_.message_search_more&&c.model_.message_search_results.size()==20);
  a=action(c,ui::UiActionType::SearchMessages);a.draft=std::string(257,'x');c.dispatch(a);assert(!c.model_.message_search_loading&&!c.model_.message_search_error.empty()&&c.message_tool_.request_id==0);
  a.draft="fresh";c.dispatch(a);assert(c.message_tool_.request_id);c.dispatch(action(c,ui::UiActionType::BackToDialogs));assert(c.message_tool_.request_id==0&&c.model_.message_search_results.empty()&&c.model_.message_search_query.empty());
 }
 static void shared_media(const std::string& base){
  const std::uint32_t filters[]={0x57e2f66c,0x9609a51c,0x9eddf188,0x7ef0dd87,0x3751b49e,0x50f5c392};
  for(unsigned i=0;i<6;++i){
   auto bytes=mtproto::make_search_messages({},i?"":"query",20,17,0,static_cast<MessageSearchFilter>(i));
   assert(!bytes.empty());mtproto::TlReader reader(bytes);std::uint32_t value;std::string query;
   assert(reader.get_u32(value)&&value==0x29ee847a);assert(reader.get_u32(value)&&value==0);
   assert(reader.get_u32(value)&&value==0x7da07ec9);assert(reader.get_string(query)&&query==(i?"":"query"));
   assert(reader.get_u32(value)&&value==filters[i]);assert(reader.skip(8));assert(reader.get_u32(value)&&value==17);
  }
  assert(mtproto::make_search_messages({},"").empty());
  assert(mtproto::make_search_messages({},"x",20,0,0,static_cast<MessageSearchFilter>(255)).empty());
  AppController c(base+".session",base);seed(c);LocalConnection socket(c);
  auto a=action(c,ui::UiActionType::SearchMessages);a.search_filter=MessageSearchFilter::Photos;c.dispatch(a);
  const auto old=c.message_tool_.request_id;assert(old&&c.message_tool_.query.empty());
  a.search_filter=MessageSearchFilter::Files;c.dispatch(a);assert(c.message_tool_.request_id!=old);
  mtproto::ConnectionEvent late;late.type=mtproto::ConnectionEventType::RpcResult;late.value=old;late.body=history({msg(90)});
  assert(!c.handle_message_tool_event(late)&&c.model_.message_search_results.empty());
  std::vector<mtproto::ApiMessage> page;for(int i=21;i<=40;++i)page.push_back(msg(i));reply(c,history(page));
  assert(c.model_.message_search_filter==MessageSearchFilter::Files&&c.model_.message_search_more);
  c.dispatch(action(c,ui::UiActionType::LoadMoreMessageSearch));
  assert(c.message_tool_.filter==MessageSearchFilter::Files&&c.message_tool_.query.empty()&&c.message_tool_.offset_id==21);
  reply(c,history({msg(20)}));assert(c.model_.message_search_results.size()==21&&!c.model_.message_search_more);
  c.dispatch(action(c,ui::UiActionType::ClearMessageSearch));assert(c.model_.message_search_filter==MessageSearchFilter::Text&&c.model_.message_search_results.empty());
 }
 static void profiles(const std::string& base){
  AppController c(base+".session",base);seed(c);LocalConnection socket(c);
  auto a=action(c,ui::UiActionType::LoadPeerProfile);c.dispatch(a);const auto old=c.message_tool_.request_id;
  assert(old&&c.model_.peer_profile.loading);c.dispatch(a);assert(c.message_tool_.request_id!=old);
  mtproto::ConnectionEvent late;late.type=mtproto::ConnectionEventType::RpcResult;late.value=old;late.body=profile_fixture::personal(99);
  assert(!c.handle_message_tool_event(late)&&!c.model_.peer_profile.loaded);
  reply(c,profile_fixture::personal());assert(c.model_.peer_profile.loaded&&!c.model_.peer_profile.loading&&c.model_.peer_profile.title=="Alice Example");
  c.dispatch(a);reply(c,profile_fixture::personal(99));assert(!c.model_.peer_profile.error.empty()&&c.model_.peer_profile.title=="Alice Example");
  c.dispatch(a);late.value=c.message_tool_.request_id;c.dispatch(action(c,ui::UiActionType::ClearPeerProfile));assert(!c.model_.peer_profile.loaded&&!c.message_tool_.request_id&&!c.handle_message_tool_event(late));
  c.dispatch(a);mtproto::ConnectionEvent closed;closed.type=mtproto::ConnectionEventType::Closed;c.handle_message_tool_event(closed);assert(!c.model_.peer_profile.loading&&!c.model_.peer_profile.error.empty());
  auto file=msg(20);file.media_info.file_name="document.pdf";assert(c.project_message_tool(file).media.file_name=="document.pdf");
 }
 static void jump_and_refresh(const std::string& base){
  AppController c(base+".session",base);seed(c);LocalConnection socket(c);auto a=action(c,ui::UiActionType::JumpToMessage,5);c.dispatch(a);assert(c.message_tool_.request_id);auto edited=msg(5);edited.text="new text";c.record_history_change(edited,false,true);c.record_history_change(msg(6),true,false);reply(c,history({msg(4),msg(5),msg(6),msg(5,999)}));assert(c.histories_[0].size()==2&&c.histories_[0][1].text=="new text"&&c.model_.history_focus_message_id==5);
  c.dispatch(action(c,ui::UiActionType::JumpToMessage,3));c.record_history_change(msg(3),true,false);reply(c,history({msg(3),msg(4)}));assert(c.histories_[0].size()==2&&c.model_.message_tool_feedback.find("unavailable")!=std::string::npos);
  auto poll=msg(5);poll.poll.id=77;poll.poll.question="When?";poll.poll.total_voters=9;c.histories_[0][1]=poll;c.dialog_previews_[0]=poll;
  AppController::MessageToolRequest req;req.kind=AppController::MessageToolKind::Refresh;req.account_id=1;req.peer={};req.message_id=5;assert(c.send_message_tool(req,mtproto::make_get_messages({}, {5})));
  auto newest=poll;newest.poll.total_voters=15;c.apply_edited_message(newest,false);reply(c,history({poll}));assert(c.histories_[0][1].poll.total_voters==15&&!c.histories_[0][1].edited&&c.dialog_previews_[0].poll.total_voters==15);
  auto projected=c.project_message_tool(poll);assert(projected.text.find("When?")!=std::string::npos);
 }
 static void actions(const std::string& base){
  AppController c(base+".session",base);seed(c);LocalConnection socket(c);auto poll=msg(10);poll.poll.id=1;poll.poll.question="Choose";poll.poll.options={ {"Yes",{0}}, {"No",{1}} };c.histories_[0][0]=poll;
  auto vote=action(c,ui::UiActionType::VoteInPoll,10);vote.choices={1};c.dispatch(vote);assert(c.message_tool_.kind==AppController::MessageToolKind::Vote&&c.message_tool_.request_id);const auto pending=c.message_tool_.request_id;
  c.dispatch(action(c,ui::UiActionType::LoadPeerProfile));assert(c.message_tool_.request_id==pending&&!c.model_.peer_profile.error.empty());
  auto search_action=action(c,ui::UiActionType::SearchMessages);search_action.draft="interrupt";c.dispatch(search_action);assert(c.message_tool_.request_id==pending&&c.message_tool_.kind==AppController::MessageToolKind::Vote);
  mtproto::TlWriter empty_updates;empty_updates.put_u32(mtproto::tl_schema::ctor::updates);vec(empty_updates,0);vec(empty_updates,0);vec(empty_updates,0);empty_updates.put_i32(1700000000);empty_updates.put_i32(1);reply(c,empty_updates.take());assert(c.message_tool_.kind==AppController::MessageToolKind::Refresh&&c.message_tool_.request_id!=pending);poll.poll.total_voters=3;reply(c,history({poll}));assert(c.histories_[0][0].poll.total_voters==3&&!c.histories_[0][0].edited);
  c.histories_[0][0].reply_markup.kind=ReplyMarkupKind::Inline;BotButton button;button.kind=BotButtonKind::Callback;button.text="Go";button.data={0,255};c.histories_[0][0].reply_markup.rows={{{button}}};auto callback=action(c,ui::UiActionType::ActivateBotButton,10);callback.choices={0};c.dispatch(callback);assert(c.message_tool_.kind==AppController::MessageToolKind::Callback&&c.message_tool_.request_id);
  mtproto::TlWriter answer;answer.put_u32(0x36585ea4);answer.put_u32(1|2|4|8);answer.put_string("Done");answer.put_string("https://example.org/");answer.put_i32(0);reply(c,answer.take());assert(c.model_.message_tool_feedback.find("Done")!=std::string::npos&&c.model_.message_tool_feedback.find("https://example.org/")!=std::string::npos);
  c.histories_[0][0]=msg(10);c.histories_[0][0].outgoing=true;auto edit=action(c,ui::UiActionType::EditConfirmedMessage,10);edit.draft="edited";edit.message_entities={{MessageEntityKind::Bold,0,6,{},0}};edit.dialog_id+=1;c.dispatch(edit);assert(c.edit_request_id_==0);edit.dialog_id-=1;c.dispatch(edit);assert(c.edit_request_id_!=0&&c.histories_[0][0].text=="body 10");
  auto other=msg(10,999);other.text="not our edit";const auto serial=c.model_.confirmed_edit_serial;c.finish_confirmed_edit(updates(other));assert(c.model_.confirmed_edit_serial==serial&&c.histories_[0][0].text=="body 10");
 }

 static void forum_and_confirmations(const std::string& base){
  AppController c(base+".session",base);seed(c);
  mtproto::ApiContact contact;contact.peer={mtproto::ApiPeerKind::Channel,7001,77};contact.title="Forum";contact.forum=true;contact.from_dialogs=true;c.contacts_.push_back(contact);c.append_canonical_slot();c.recent_dialog_peers_.push_back(contact.peer);
  mtproto::ApiForumTopic topic;topic.id=10;topic.title="Thread";topic.top_message=30;c.forum_topics_.push_back({contact.peer,{topic},1,true});c.rebuild_model();c.model_.selected_dialog=c.dialog_index_for_peer(contact.peer);c.model_.forum_open=true;c.model_.chat_open=true;c.active_forum_peer_=contact.peer;c.active_topic_id_=10;c.model_.active_topic_id=10;
  auto original=msg(30);original.peer={mtproto::ApiPeerType::Channel,7001};original.topic_id=10;original.outgoing=true;original.media_info.kind=mtproto::ApiMediaKind::Photo;original.media="Photo";
  auto* thread=c.forum_topic_history(contact.peer,10,true);thread->messages={original};thread->loaded=true;c.rebuild_model();LocalConnection socket(c);
  auto search_action=action(c,ui::UiActionType::SearchMessages);search_action.draft="thread";c.dispatch(search_action);assert(c.message_tool_.topic_id==10);auto wrong=original;wrong.id=31;wrong.topic_id=20;auto direct=original;direct.id=32;direct.topic_id=0;direct.reply_to_message_id=10;reply(c,history({wrong,original,direct}));assert(c.model_.message_search_results.size()==2&&c.model_.message_search_results[0].id==32&&c.model_.message_search_results[1].id==30);
  auto edit=action(c,ui::UiActionType::EditConfirmedMessage,30);edit.draft="";c.dispatch(edit);assert(c.edit_request_id_&&c.pending_confirmed_edit_.peer.user_id==7001&&c.pending_confirmed_edit_.topic_id==10&&thread->messages[0].text=="body 30");
  mtproto::ConnectionEvent error;error.type=mtproto::ConnectionEventType::RpcError;error.value=c.edit_request_id_;error.detail="MESSAGE_EDIT_TIME_EXPIRED";c.handle_connection_event(error);assert(!c.model_.confirmed_edit_pending&&c.edit_request_id_==0&&thread->messages[0].text=="body 30");
  c.model_.can_react=true;auto react=action(c,ui::UiActionType::ReactToMessage,30);react.draft="👍";react.topic_id=20;c.dispatch(react);assert(!c.reaction_request_id_);react.topic_id=10;c.dispatch(react);assert(c.reaction_request_id_&&c.pending_confirmed_reaction_.peer.user_id==7001&&c.pending_confirmed_reaction_.topic_id==10);c.reaction_request_id_=0;c.pending_confirmed_reaction_={};
  auto forward=action(c,ui::UiActionType::ForwardConfirmedMessage,30);forward.target_dialog_index=0;forward.target_dialog_id=c.model_.dialogs[0].id+1;c.dispatch(forward);assert(!c.pending_send_.active);forward.target_dialog_id=c.model_.dialogs[0].id;c.dispatch(forward);assert(c.pending_send_.active&&c.pending_send_.is_forward&&c.pending_send_.forward_from_peer.user_id==7001&&c.pending_send_.forward_message_id==30);
 }
 static void errors_and_edit_success(const std::string& base){
  AppController c(base+".session",base);seed(c);LocalConnection socket(c);c.histories_[0][0].outgoing=true;
  auto edit=action(c,ui::UiActionType::EditConfirmedMessage,10);edit.draft="edited";edit.message_entities={{MessageEntityKind::Bold,0,6,{},0}};c.dispatch(edit);assert(c.edit_request_id_&&c.pending_confirmed_edit_.account_id==1);
  auto changed=msg(10);changed.outgoing=true;changed.text="edited";c.finish_confirmed_edit(updates(changed));assert(c.histories_[0][0].text=="edited"&&c.histories_[0][0].edited&&c.model_.confirmed_edit_serial==1&&!c.model_.confirmed_edit_pending);
  c.dispatch(edit);assert(c.edit_request_id_);const auto serial=c.model_.confirmed_edit_serial;c.finish_confirmed_edit(updates(changed));assert(c.model_.confirmed_edit_serial==serial+1&&!c.model_.confirmed_edit_pending);
  auto a=action(c,ui::UiActionType::SearchMessages);a.draft="hello";c.dispatch(a);assert(c.message_tool_.request_id);mtproto::ConnectionEvent error;error.type=mtproto::ConnectionEventType::RpcError;error.value=c.message_tool_.request_id;error.detail="FLOOD_WAIT_5";c.handle_connection_event(error);assert(c.flood_wait_until_us_>0&&!c.message_tool_.request_id&&!c.model_.message_search_loading);
  c.flood_wait_until_us_=0;c.dispatch(a);assert(c.message_tool_.request_id);error.value=c.message_tool_.request_id;error.detail="SESSION_REVOKED";c.handle_connection_event(error);assert(c.model_.phase==AppPhase::SessionRevoked&&!c.message_tool_.request_id&&c.model_.message_search_results.empty());
 }
 static void tgs_preview(const std::string& base) {
  AppController c(base+".session",base);seed(c);LocalConnection socket(c);
  mtproto::ApiMedia document;document.kind=mtproto::ApiMediaKind::Sticker;
  document.id=-78001;document.access_hash=84;document.dc_id=2;document.size=538;
  document.mime_type="application/x-tgsticker";document.file_reference={8,4,2};
  c.recent_stickers_={document};
  ui::UiAction a{ui::UiActionType::PreviewSticker};a.account_id=999;a.document_id=document.id;
  c.dispatch(a);assert(!c.maybe_request_sticker_preview()&&!c.pending_media_.active);
  a.account_id=1;a.document_id=111;c.dispatch(a);assert(!c.maybe_request_sticker_preview());
  a.document_id=document.id;c.dispatch(a);assert(c.preview_sticker_id_==document.id);
  assert(c.maybe_request_sticker_preview());
  assert(c.pending_media_.active&&c.pending_media_.silent&&c.pending_media_.media.id==document.id);
  assert(c.pending_media_.kind==AppController::MediaRequestKind::Sticker);
  assert(!c.pending_send_.active&&c.queued_sends_.empty());
  a.document_id=0;c.dispatch(a);assert(!c.maybe_request_sticker_preview());
  assert(c.pending_media_.active&&c.pending_media_.media.id==document.id);
 }
 static void spoiler_previews(const std::string& base) {
  AppController c(base+".session",base);seed(c);
  auto hidden=msg(10);hidden.text="A🔥 secret tail";
  hidden.entities={{mtproto::ApiTextEntityKind::Spoiler,4,6,{},0}};
  c.histories_[0]={hidden};c.dialog_previews_[0]=hidden;c.rebuild_model();
  assert(c.model_.messages.size()==1 && c.model_.messages[0].text==hidden.text);
  assert(c.model_.messages[0].entities.size()==1);
  assert(c.model_.dialogs[0].preview.find("secret")==std::string::npos);
  assert(c.model_.dialogs[0].preview.find("[Spoiler]")!=std::string::npos);
  auto response=msg(11);response.reply_to_message_id=10;c.histories_[0].push_back(response);c.rebuild_model();
  assert(c.model_.messages.back().reply_preview.find("secret")==std::string::npos);
  assert(c.model_.messages.back().reply_preview.find("[Spoiler]")!=std::string::npos);
 }
 static void run(const std::string& root){spoiler_previews(root+"/spoiler");tgs_preview(root+"/tgs-preview");search(root+"/search");shared_media(root+"/media");profiles(root+"/profiles");jump_and_refresh(root+"/jump");actions(root+"/actions");forum_and_confirmations(root+"/forum");errors_and_edit_success(root+"/errors");}
};
}
int main(int argc,char** argv){assert(argc==2);tg3ds::app::AppControllerTestAccess::run(argv[1]);std::cout<<"message tools: request isolation, pagination/context, jump races, live poll refresh, real local RPC paths, confirmation identity passed\n";}
