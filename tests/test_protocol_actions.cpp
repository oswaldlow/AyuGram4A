#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <vector>
#include <zlib.h>
#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"

using namespace tg3ds::mtproto;
namespace s = tg3ds::mtproto::tl_schema;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint32_t vector_ctor = 0x1cb5c415U;

void vec(TlWriter& w, int n) { w.put_u32(vector_ctor); w.put_i32(n); }
void f64(TlWriter& w, double v) { std::uint64_t bits; std::memcpy(&bits,&v,8); w.put_u64(bits); }
std::uint32_t u32(TlReader& r) { std::uint32_t v; assert(r.get_u32(v));return v; }
std::int32_t i32(TlReader& r) { std::int32_t v; assert(r.get_i32(v));return v; }
std::int64_t i64(TlReader& r) { std::int64_t v; assert(r.get_i64(v));return v; }
std::string str(TlReader& r) { std::string v;assert(r.get_string(v));return v; }
void channel_peer(TlReader& r) { assert(u32(r)==0x27bcbbfc); assert(i64(r)==123);assert(i64(r)==456); }
const ApiInputPeer channel{ApiPeerKind::Channel,123,456};

Bytes message(int id, const Bytes& media={}, const Bytes& markup={}, const Bytes& entities={}, std::uint32_t extra_flags=0) {
 TlWriter w;w.put_u32(s::ctor::message);
 w.put_u32(extra_flags|(media.empty()?0U:1U<<9)|(markup.empty()?0U:1U<<6)|(entities.empty()?0U:1U<<7));
 w.put_u32(0);w.put_i32(id);w.put_u32(s::ctor::peerUser);w.put_i64(10);
 w.put_i32(1800000000);w.put_string("message body");w.put_raw(media);w.put_raw(markup);w.put_raw(entities);return w.take();
}
HistoryResult history(const Bytes& first) {
 TlWriter w;w.put_u32(0x1d73e7ea);vec(w,2);w.put_raw(first);w.put_raw(message(99));vec(w,0);vec(w,0);vec(w,0);
 HistoryResult r;std::string e;assert(parse_history_result(w.take(),r,e));assert(!r.requires_single_record);assert(r.messages.size()==2);assert(r.messages[1].id==99);return r;
}
void text_entities(TlWriter& w,const std::string& text) { w.put_u32(s::ctor::textWithEntities);w.put_string(text);vec(w,0); }
Bytes poll_media(int options=2, bool oversized=false) {
 TlWriter w;w.put_u32(s::ctor::messageMediaPoll);w.put_u32(0);w.put_u32(s::ctor::poll);w.put_i64(800);
 w.put_u32(2|4|8|128);text_entities(w,"When shall we meet?");vec(w,options);
 for(int n=0;n<options;++n){w.put_u32(s::ctor::pollAnswer);w.put_u32(0);text_entities(w,"Option "+std::to_string(n));w.put_bytes(oversized?Bytes(101,7):Bytes{0,static_cast<std::uint8_t>(n)});}
 w.put_i64(0);w.put_u32(s::ctor::pollResults);w.put_u32(2|4);vec(w,2);
 for(int n=0;n<2;++n){w.put_u32(s::ctor::pollAnswerVoters);w.put_u32(4|(n==1?1:0));w.put_bytes({0,static_cast<std::uint8_t>(n)});w.put_i32(n+3);vec(w,0);}
 w.put_i32(7);return w.take();
}
Bytes venue(double lat=36.2,double lon=29.4) {
 TlWriter w;w.put_u32(s::ctor::messageMediaVenue);w.put_u32(s::ctor::geoPoint);w.put_u32(0);f64(w,lon);f64(w,lat);w.put_i64(9);
 w.put_string("Meeting point");w.put_string("Kalkan harbour");w.put_string("provider");w.put_string("id");w.put_string("type");return w.take();
}
void inline_button(TlWriter& w,const std::string& text,std::uint32_t type,const Bytes& payload={}) {
 w.put_u32(s::ctor::keyboardInlineButton);w.put_u32(0);w.put_string(text);w.put_u32(type);w.put_raw(payload);
}
Bytes inline_markup(int rows=1,int buttons=4) {
 TlWriter w;w.put_u32(s::ctor::replyInlineMarkup);w.put_u32(0);vec(w,rows);
 for(int row=0;row<rows;++row){w.put_u32(s::ctor::keyboardInlineButtonRow);vec(w,buttons);
  for(int n=0;n<buttons;++n){TlWriter p;if(n%4==0){p.put_u32(1);p.put_bytes({0,255,10});inline_button(w,"Callback",s::ctor::inlineButtonTypeCallback,p.take());}
   else if(n%4==1){p.put_string("https://example.org/");inline_button(w,"URL",s::ctor::inlineButtonTypeUrl,p.take());}
   else if(n%4==2)inline_button(w,"Disabled",s::ctor::inlineButtonTypeDisabled);
   else {p.put_string("copy me");inline_button(w,"Copy",s::ctor::inlineButtonTypeCopy,p.take());}
  }
 }return w.take();
}
void test_structured_messages() {
 auto r=history(message(1,poll_media()));auto& p=r.messages[0].poll;
 assert(p.id==800&&p.question=="When shall we meet?"&&p.options.size()==2);
 assert(p.options[1].option==Bytes({0,1})&&p.options[1].voters==4&&p.options[1].chosen);
 assert(p.total_voters==7&&p.has_results&&p.has_total_voters&&p.options[1].has_voters&&p.multiple_choice&&p.quiz&&p.public_voters&&p.revoting_disabled&&!p.closed&&!p.truncated);
 auto over=history(message(1,poll_media(40)));assert(over.messages[0].poll.options.size()==kMaxPollOptions&&over.messages[0].poll.truncated);
 auto bad=history(message(1,poll_media(2,true)));assert(bad.messages[0].poll.options.empty()&&bad.messages[0].poll.truncated);
 TlWriter c;c.put_u32(s::ctor::messageMediaContact);c.put_string("+905550000000");c.put_string("Jane");c.put_string("Doe");c.put_string("large vcard ignored");c.put_i64(12);
 auto contact=history(message(2,c.take())).messages[0].contact;
 assert(contact.present&&contact.phone_number=="+905550000000"&&contact.first_name=="Jane"&&contact.last_name=="Doe"&&contact.user_id==12);
 auto geo=history(message(3,venue())).messages[0].location;
 assert(geo.present&&std::abs(geo.latitude-36.2)<1e-8&&std::abs(geo.longitude-29.4)<1e-8&&geo.title=="Meeting point"&&geo.address=="Kalkan harbour");
 assert(!history(message(3,venue(std::numeric_limits<double>::quiet_NaN()))).messages[0].location.present);
 assert(!history(message(3,venue(91))).messages[0].location.present);
 TlWriter empty;empty.put_u32(s::ctor::messageMediaGeo);empty.put_u32(0x1117dd5f);assert(!history(message(3,empty.take())).messages[0].location.present);
 auto markup=history(message(4,{},inline_markup())).messages[0].reply_markup;
 assert(markup.kind==ApiReplyMarkupKind::Inline&&markup.rows.size()==1&&markup.rows[0].buttons.size()==4);
 auto& b=markup.rows[0].buttons;assert(b[0].kind==ApiBotButtonKind::Callback&&b[0].requires_password&&b[0].data==Bytes({0,255,10}));assert(b[1].url=="https://example.org/"&&b[1].data.empty());assert(b[2].kind==ApiBotButtonKind::Unsupported);assert(b[3].kind==ApiBotButtonKind::Copy&&b[3].value=="copy me");
 auto many=history(message(4,{},inline_markup(20,8))).messages[0].reply_markup;
 std::size_t count=0;for(auto& row:many.rows)count+=row.buttons.size();assert(count<=kMaxBotButtons&&many.rows.size()<=kMaxBotButtonRows&&many.truncated);
 TlWriter keyboard;keyboard.put_u32(s::ctor::replyKeyboardMarkup);keyboard.put_u32(2|4|8|16);vec(keyboard,1);keyboard.put_u32(s::ctor::keyboardButtonRow);vec(keyboard,2);
 keyboard.put_u32(s::ctor::keyboardButton);keyboard.put_u32(0);keyboard.put_string("Next");keyboard.put_u32(s::ctor::buttonTypeDefault);
 keyboard.put_u32(s::ctor::keyboardButton);keyboard.put_u32(0);keyboard.put_string("Phone");keyboard.put_u32(s::ctor::buttonTypeRequestPhone);keyboard.put_string("Choose an action");
 auto kb=history(message(5,{},keyboard.take())).messages[0].reply_markup;
 assert(kb.kind==ApiReplyMarkupKind::Keyboard&&kb.single_use&&kb.selective&&kb.persistent&&kb.placeholder=="Choose an action");assert(kb.rows[0].buttons[0].kind==ApiBotButtonKind::Text&&kb.rows[0].buttons[1].kind==ApiBotButtonKind::RequestPhone);
 // Full update messages use a different visitor: doubles and payloads must
 // survive both incoming-push and history-query routes.
 TlWriter updates;updates.put_u32(s::ctor::updates);vec(updates,1);updates.put_u32(s::ctor::updateNewMessage);updates.put_raw(message(7,venue(),inline_markup()));updates.put_i32(10);updates.put_i32(1);vec(updates,0);vec(updates,0);updates.put_i32(1800000000);updates.put_i32(1);
 UpdatesResult push;std::string error;assert(parse_updates(updates.take(),push,error));assert(push.updates.size()==1&&push.updates[0].message.location.present&&push.updates[0].message.reply_markup.rows.size()==1);
}
Bytes packed_gzip(const Bytes& input) {
 z_stream z{}; assert(deflateInit2(&z,Z_DEFAULT_COMPRESSION,Z_DEFLATED,15+16,8,Z_DEFAULT_STRATEGY)==Z_OK);
 Bytes output(input.size()+128); z.next_in=const_cast<Bytef*>(input.data());z.avail_in=static_cast<uInt>(input.size());z.next_out=output.data();z.avail_out=static_cast<uInt>(output.size());assert(deflate(&z,Z_FINISH)==Z_STREAM_END);output.resize(z.total_out);deflateEnd(&z);TlWriter w;w.put_u32(0x3072cfa1);w.put_bytes(output);return w.take();
}
void test_builders() {
 auto request=make_search_messages(channel,"needle",10,900,22);TlReader r(request);assert(u32(r)==0x29ee847a&&u32(r)==2);channel_peer(r);assert(str(r)=="needle"&&i32(r)==22&&u32(r)==0x57e2f66c);assert(i32(r)==0&&i32(r)==0&&i32(r)==900&&i32(r)==0&&i32(r)==10&&i32(r)==0&&i32(r)==0&&i64(r)==0&&r.remaining()==0);
 assert(make_search_messages(channel,std::string(257,'a')).empty());assert(make_search_messages({},"x",20,0,22).empty());assert(make_search_messages(channel,"x",20,-1).empty());
 request=make_read_discussion(channel,22,999);TlReader read(request);assert(u32(read)==0xf731a9f4);channel_peer(read);assert(i32(read)==22&&i32(read)==999&&read.remaining()==0);assert(make_read_discussion(channel,0,999).empty());
 request=make_get_history_around_message(channel,900,20,22);TlReader around(request);assert(u32(around)==0x22ddd30c);channel_peer(around);assert(i32(around)==22&&i32(around)==900&&i32(around)==0&&i32(around)==-10&&i32(around)==20);
 request=make_get_messages(channel,{5,7});TlReader ids(request);assert(u32(ids)==0xad8c9a23&&u32(ids)==0xf35aec28&&i64(ids)==123&&i64(ids)==456&&u32(ids)==vector_ctor&&i32(ids)==2);assert(u32(ids)==0xa676a322&&i32(ids)==5&&u32(ids)==0xa676a322&&i32(ids)==7&&ids.remaining()==0);assert(make_get_messages(channel,{0}).empty());assert(make_get_messages(channel,std::vector<std::int32_t>(101,1)).empty());
 request=make_get_bot_callback_answer(channel,77,{0,255});TlReader cb(request);assert(u32(cb)==0x9342ca07&&u32(cb)==1);channel_peer(cb);assert(i32(cb)==77&&str(cb)==std::string("\0\xff",2)&&cb.remaining()==0);assert(make_get_bot_callback_answer(channel,77,Bytes(65)).empty());
 request=make_send_vote(channel,77,{{0,255},{1}});TlReader vote(request);assert(u32(vote)==0x10ea6184);channel_peer(vote);assert(i32(vote)==77&&u32(vote)==vector_ctor&&i32(vote)==2&&str(vote)==std::string("\0\xff",2)&&str(vote)==std::string("\1",1)&&vote.remaining()==0);assert(!make_send_vote(channel,77,{}).empty());assert(make_send_vote(channel,77,{{1},{1}}).empty());assert(make_send_vote(channel,77,{{}}).empty());
 TlWriter answer;answer.put_u32(0x36585ea4);answer.put_u32(1|2|4|8);answer.put_string("Confirmed");answer.put_string("https://example.org");answer.put_i32(30);BotCallbackAnswer parsed;std::string error;auto body=answer.take();assert(parse_bot_callback_answer(body,parsed,error)&&parsed.alert&&parsed.has_url&&parsed.cache_time==30&&parsed.message=="Confirmed");assert(parse_bot_callback_answer(packed_gzip(body),parsed,error)&&parsed.message=="Confirmed");assert(!parse_bot_callback_answer(packed_gzip(packed_gzip(body)),parsed,error));body.push_back(0);assert(!parse_bot_callback_answer(body,parsed,error)&&parsed.message.empty());
}
struct EntityVisitor : TlVisitor { std::vector<std::uint32_t> constructors; bool begin_object(std::uint32_t c,std::size_t,std::uint32_t,std::uint16_t) override {constructors.push_back(c);return true;} };
void test_edit_entities() {
 const std::string text="A😀 example";
 for(int raw=0;raw<=static_cast<int>(ApiTextEntityKind::CustomEmoji);++raw){
  ApiTextEntity entity;entity.kind=static_cast<ApiTextEntityKind>(raw);entity.offset=0;entity.length=1;entity.collapsed=true;
  if(entity.kind==ApiTextEntityKind::TextUrl)entity.data="https://example.org";
  if(entity.kind==ApiTextEntityKind::Pre)entity.data="cpp";
  if(entity.kind==ApiTextEntityKind::MentionName)entity.related_id=321;
  if(entity.kind==ApiTextEntityKind::CustomEmoji){entity.related_id=-99;entity.offset=1;entity.length=2;entity.data="😀";}
  auto request=make_edit_message(channel,55,text,{entity});assert(!request.empty());TlReader r(request);assert(u32(r)==0xb106e66c&&u32(r)==((1U<<11)|(1U<<3)));channel_peer(r);assert(i32(r)==55&&str(r)==text&&u32(r)==vector_ctor&&i32(r)==1);
  EntityVisitor visitor;std::string error;assert(walk_object(r,s::type::MessageEntity,&visitor,error)&&r.remaining()==0);
  if(entity.kind==ApiTextEntityKind::MentionName){assert(visitor.constructors[0]==0x208e68c9&&std::find(visitor.constructors.begin(),visitor.constructors.end(),0x1da448e2)!=visitor.constructors.end());}
  if(entity.kind==ApiTextEntityKind::CustomEmoji)assert(visitor.constructors[0]==0xc8cf05f8);
 }
 std::vector<ApiTextEntity> nested={{ApiTextEntityKind::Bold,0,4,{},0},{ApiTextEntityKind::Spoiler,1,2,{},0}};assert(valid_edit_text_entities(text,nested));nested[1].offset=2;assert(!valid_edit_text_entities(text,nested));assert(!make_edit_message(channel,55,"",{}).empty());assert(make_edit_message(channel,55,std::string(4097,'a')).empty());assert(!valid_edit_text_entities(text,std::vector<ApiTextEntity>(65)));
 // Received collapsed blockquote must retain the flag needed by edit.
 TlWriter e;vec(e,1);e.put_u32(0xf1ccaaac);e.put_u32(1);e.put_i32(0);e.put_i32(7);
 assert(history(message(8,{}, {},e.take())).messages[0].entities[0].collapsed);
}

Bytes notify_settings(std::uint32_t flags, std::int32_t mute_until=0) {
 TlWriter w;w.put_u32(s::ctor::peerNotifySettings);w.put_u32(flags);
 if(flags&4)w.put_i32(mute_until);return w.take();
}
UpdatesResult one_update(const Bytes& update) {
 TlWriter w;w.put_u32(s::ctor::updateShort);w.put_raw(update);w.put_i32(1800000000);
 UpdatesResult r;std::string error;assert(parse_updates(w.take(),r,error));assert(r.updates.size()==1);return r;
}
void test_notify_and_discussion() {
 assert(history(message(1,{}, {},{},1U<<13)).messages[0].silent);
 assert(!history(message(1)).messages[0].silent);
 TlWriter short_msg;short_msg.put_u32(s::ctor::updateShortMessage);short_msg.put_u32(1U<<13);short_msg.put_i32(7);short_msg.put_i64(123);short_msg.put_string("quiet");short_msg.put_i32(1);short_msg.put_i32(1);short_msg.put_i32(1800000000);
 UpdatesResult short_result;std::string error;assert(parse_updates(short_msg.take(),short_result,error)&&short_result.updates[0].message.silent);
 for(auto scope:{s::ctor::notifyPeer,s::ctor::notifyUsers,s::ctor::notifyChats,s::ctor::notifyBroadcasts,s::ctor::notifyForumTopic}) {
  TlWriter u;u.put_u32(s::ctor::updateNotifySettings);u.put_u32(scope);
  if(scope==s::ctor::notifyPeer||scope==s::ctor::notifyForumTopic){u.put_u32(s::ctor::peerChannel);u.put_i64(123);}
  if(scope==s::ctor::notifyForumTopic)u.put_i32(22);
  u.put_raw(notify_settings(4,1900000000));auto result=one_update(u.take());auto& n=result.updates[0];
  assert(!result.has_unhandled&&n.kind==ApiUpdateKind::NotifySettings&&n.notify_settings.known&&n.notify_settings.has_mute_until&&n.notify_settings.mute_until==1900000000);
  if(scope==s::ctor::notifyPeer)assert(n.notify_scope==ApiNotifyScope::Peer&&n.peer.type==ApiPeerType::Channel&&n.peer.id==123);
  if(scope==s::ctor::notifyForumTopic)assert(n.notify_scope==ApiNotifyScope::ForumTopic&&n.topic_id==22&&n.peer.id==123);
 }
 for(auto c:{s::ctor::updateReadChannelDiscussionInbox,s::ctor::updateReadChannelDiscussionOutbox}) {
  TlWriter u;u.put_u32(c);if(c==s::ctor::updateReadChannelDiscussionInbox)u.put_u32(0);u.put_i64(123);u.put_i32(22);u.put_i32(999);auto result=one_update(u.take());auto& read=result.updates[0];
  assert(!result.has_unhandled&&read.channel_scoped&&read.peer.type==ApiPeerType::Channel&&read.peer.id==123&&read.topic_id==22&&read.max_id==999&&read.pts==0&&read.pts_count==0);
  assert(read.kind==(c==s::ctor::updateReadChannelDiscussionInbox?ApiUpdateKind::ReadDiscussionInbox:ApiUpdateKind::ReadDiscussionOutbox));
 }
 for(int mute:{0,1900000000,-1}) {
  TlWriter d;d.put_u32(s::ctor::messages_dialogs);vec(d,1);d.put_u32(s::ctor::dialog);d.put_u32(0);d.put_u32(s::ctor::peerUser);d.put_i64(123);
  for(int n=0;n<7;++n)d.put_i32(0);d.put_raw(notify_settings(4,mute));vec(d,0);vec(d,0);vec(d,0);
  DialogsResult result;assert(parse_dialogs_result(d.take(),result,error));assert(result.dialogs.size()==1);
  assert(result.dialogs[0].notify_settings.known==(mute>=0));if(mute>=0)assert(result.dialogs[0].notify_settings.mute_until==mute&&result.dialogs[0].notify_settings.has_mute_until);
 }
 TlWriter forum;vec(forum,1);forum.put_u32(s::ctor::forumTopic);forum.put_u32(0);forum.put_i32(22);forum.put_i32(1800000000);forum.put_u32(s::ctor::peerChannel);forum.put_i64(123);forum.put_string("Topic");forum.put_i32(0);for(int n=0;n<7;++n)forum.put_i32(0);forum.put_u32(s::ctor::peerUser);forum.put_i64(10);forum.put_raw(notify_settings(4,1900000000));auto forum_bytes=forum.take();TlReader forum_reader(forum_bytes);std::vector<ApiForumTopic> topics;assert(parse_forum_topic_vector(forum_reader,topics,error)&&topics.size()==1&&topics[0].notify_settings.known&&topics[0].notify_settings.mute_until==1900000000);
 ApiNotifySettings parsed;assert(parse_notify_settings(notify_settings(0),parsed,error)&&parsed.known&&!parsed.has_mute_until);
 assert(parse_notify_settings(notify_settings(4,0),parsed,error)&&parsed.known&&parsed.has_mute_until&&parsed.mute_until==0);
 assert(!parse_notify_settings(notify_settings(4,-1),parsed,error)&&!parsed.known);
 assert(parse_notify_settings(packed_gzip(notify_settings(4,1900000000)),parsed,error)&&parsed.mute_until==1900000000);
 auto request=make_get_notify_settings(ApiNotifyScope::Users);TlReader users(request);assert(u32(users)==0x12b3ad31&&u32(users)==0x193b4417&&users.remaining()==0);
 request=make_get_notify_settings(ApiNotifyScope::ForumTopic,channel,22);TlReader topic(request);assert(u32(topic)==0x12b3ad31&&u32(topic)==0x5c467992);channel_peer(topic);assert(i32(topic)==22&&topic.remaining()==0);
 assert(make_get_notify_settings(ApiNotifyScope::Unsupported).empty());assert(make_get_notify_settings(ApiNotifyScope::ForumTopic,channel,0).empty());
}
int main(){test_builders();test_edit_entities();test_structured_messages();test_notify_and_discussion();std::cout<<"protocol actions: builders, all entity kinds, structured history/push, notifications/discussion, bounds passed\n";}
