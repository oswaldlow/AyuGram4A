#include <cassert>
#include <iostream>
#include "tg3ds/app/presence.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
#include "profile_fixture.hpp"
using namespace tg3ds;
using namespace tg3ds::mtproto;
namespace c=tg3ds::mtproto::tl_schema::ctor;
std::vector<std::uint8_t> typing(ApiPeerType kind,int topic,std::uint32_t action) {
    TlWriter w;w.put_u32(c::updateShort);
    if(kind==ApiPeerType::User){w.put_u32(c::updateUserTyping);w.put_u32(topic?1:0);w.put_i64(42);if(topic)w.put_i32(topic);}
    if(kind==ApiPeerType::Chat){w.put_u32(c::updateChatUserTyping);w.put_i64(7);w.put_u32(c::peerUser);w.put_i64(42);}
    if(kind==ApiPeerType::Channel){w.put_u32(c::updateChannelUserTyping);w.put_u32(topic?1:0);w.put_i64(7);if(topic)w.put_i32(topic);w.put_u32(c::peerUser);w.put_i64(42);}
    w.put_u32(action);if(action==c::sendMessageUploadDocumentAction)w.put_i32(30);
    w.put_i32(1700000000);return w.take();
}
void protocol() {
    std::string err;UpdatesResult result;
    for(auto kind:{ApiPeerType::User,ApiPeerType::Chat,ApiPeerType::Channel})for(int topic:{0,55}){
        if(kind==ApiPeerType::Chat&&topic)continue;
        for(auto action:{c::sendMessageTypingAction,c::sendMessageCancelAction,c::sendMessageRecordAudioAction,c::sendMessageUploadDocumentAction}) {
            const auto bytes=typing(kind,topic,action);assert(parse_updates(bytes,result,err));
            assert(!result.has_unhandled&&result.updates.size()==1);
            const auto u=result.updates[0];assert(u.kind==ApiUpdateKind::Typing&&u.peer.type==kind&&u.peer.id==(kind==ApiPeerType::User?42:7)&&u.actor.id==42&&u.actor.type==ApiPeerType::User&&u.topic_id==topic);
            assert(!u.channel_scoped&&u.pts==0&&u.pts_count==0);
            assert(u.activity==(action==c::sendMessageTypingAction?ApiActivity::Typing:action==c::sendMessageRecordAudioAction?ApiActivity::RecordVoice:action==c::sendMessageUploadDocumentAction?ApiActivity::UploadFile:ApiActivity::None));
            for(std::size_t n=0;n<bytes.size();++n)assert(!parse_updates({bytes.begin(),bytes.begin()+n},result,err));
        }
    }
    for(auto ctor:{c::userStatusEmpty,c::userStatusOnline,c::userStatusOffline,c::userStatusRecently,c::userStatusLastWeek,c::userStatusLastMonth}) {
        TlWriter w;w.put_u32(c::updateShort);w.put_u32(c::updateUserStatus);w.put_i64(42);w.put_u32(ctor);
        if(ctor!=c::userStatusEmpty)w.put_i32(ctor==c::userStatusOnline||ctor==c::userStatusOffline?1700000030:0);
        w.put_i32(1700000000);const auto bytes=w.take();assert(parse_updates(bytes,result,err));
        const auto u=result.updates[0];assert(!result.has_unhandled&&u.kind==ApiUpdateKind::UserStatus&&u.peer.id==42&&u.presence!=ApiPresence::Unknown);
        if(ctor==c::userStatusOnline||ctor==c::userStatusOffline)assert(u.presence_time==1700000030);
        for(std::size_t n=0;n<bytes.size();++n)assert(!parse_updates({bytes.begin(),bytes.begin()+n},result,err));
        // Initial User snapshots use the same privacy/status mapping as updates.
        TlWriter users;profile_fixture::vector(users,1);users.put_u32(c::user);users.put_u32(2|64);users.put_u32(0);users.put_i64(42);users.put_string("Alice");users.put_u32(ctor);
        if(ctor!=c::userStatusEmpty)users.put_i32(ctor==c::userStatusOnline||ctor==c::userStatusOffline?1700000030:0);
        auto data=users.take();TlReader reader(data);std::vector<ApiUser> parsed;assert(parse_user_vector(reader,parsed,err));assert(parsed.size()==1&&parsed[0].presence==u.presence);
    }
}
void tracker() {
    app::PresenceTracker p;ApiPeerRef peer{ApiPeerType::User,42};
    ApiUser alice;alice.id=42;alice.first_name="Alice";alice.presence=ApiPresence::Online;alice.presence_time=1700000030;p.observe_user(alice);
    assert(p.describe(peer,0,0,1700000000)=="Online");assert(p.describe(peer,0,0,1700000030)=="Last seen recently");
    ApiUpdate u;u.kind=ApiUpdateKind::Typing;u.peer=peer;u.actor=peer;u.activity=ApiActivity::Typing;
    p.apply(u,100,1);assert(p.describe(peer,0,6000099,1700000000)=="typing…");assert(p.describe(peer,0,6000100,1700000000)=="Online");
    p.apply(u,7000000,1);u.activity=ApiActivity::None;p.apply(u,7000001,1);assert(p.describe(peer,0,7000002,1700000000)=="Online");
    u.activity=ApiActivity::RecordVoice;u.peer={ApiPeerType::Channel,7};u.topic_id=55;p.apply(u,0,1);
    assert(p.describe(u.peer,55,1,1700000000)=="Alice: recording voice…");assert(p.describe(u.peer,56,1,1700000000).empty());assert(p.describe({ApiPeerType::Chat,7},55,1,1700000000).empty());
    u.actor.id=43;p.apply(u,2,1);assert(p.describe(u.peer,55,3,1700000000)=="2 people active…");
    u.activity=ApiActivity::None;p.apply(u,4,1);assert(p.describe(u.peer,55,5,1700000000)=="Alice: recording voice…");
    ApiUpdate msg;msg.kind=ApiUpdateKind::NewMessage;msg.message.peer=u.peer;msg.message.sender={ApiPeerType::User,42};msg.message.topic_id=55;p.apply(msg,6,1);assert(p.describe(u.peer,55,7,1700000000).empty());
    u.actor.id=1;u.activity=ApiActivity::Typing;p.apply(u,8,1);assert(p.describe(u.peer,55,9,1700000000).empty());
    alice.presence=ApiPresence::LastWeek;p.observe_user(alice);assert(p.describe(peer,0,10,1700000000)=="Last seen within a week");
    alice.min=true;alice.presence=ApiPresence::Online;p.observe_user(alice);assert(p.describe(peer,0,10,1700000000)=="Last seen within a week");
    alice.min=false;alice.presence=ApiPresence::Hidden;p.observe_user(alice);assert(p.describe(peer,0,10,1700000000).empty());
    alice.presence=ApiPresence::Offline;alice.presence_time=1699999940;p.observe_user(alice);assert(p.describe(peer,0,10,1700000000)=="Last seen 1 min ago");
    p.reset();assert(p.describe(peer,0,10,1700000000).empty());
    for(int i=1;i<2000;++i){u.actor.id=i+100;u.peer={ApiPeerType::Chat,i};u.topic_id=0;p.apply(u,i,1);alice.id=i;p.observe_user(alice);}
    assert(p.describe({ApiPeerType::Chat,1},0,2000,1700000000).empty());
    assert(p.describe({ApiPeerType::User,1},0,2000,1700000000).empty());
}
int main(){protocol();tracker();std::cout<<"Presence parser, privacy, expiry, cancellation, topic isolation and bounds PASS\n";}
