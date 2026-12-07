#include <algorithm>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "tg3ds/app/cache.hpp"
#include "tg3ds/mtproto/auth.hpp"
#include "tg3ds/mtproto/connection.hpp"
#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
using namespace tg3ds;
using namespace tg3ds::mtproto;

ApiMessage photo(bool ttl, bool spoiler, int truncate_tail=0, bool period=true) {
    TlWriter w;
    w.put_u32(0x1cb5c415);w.put_i32(1);
    w.put_u32(tl_schema::ctor::message);
    w.put_u32((1U<<9)|((ttl&&period)?(1U<<25):0));w.put_u32(0);
    w.put_i32(77);w.put_u32(tl_schema::ctor::peerUser);w.put_i64(123);
    w.put_i32(1700000000);w.put_string("synthetic TTL fixture");
    w.put_u32(tl_schema::ctor::messageMediaPhoto);
    w.put_u32(1U|(ttl?4U:0)|(spoiler?8U:0));
    w.put_u32(0xfb197a65);w.put_u32(0);w.put_i64(1001);w.put_i64(1002);
    w.put_bytes({1,2,3});w.put_i32(1700000000);
    w.put_u32(0x1cb5c415);w.put_i32(1);w.put_u32(0x75c78e60);
    w.put_string("m");w.put_i32(320);w.put_i32(240);w.put_i32(1024);w.put_i32(2);
    if(ttl)w.put_i32(5);
    if(ttl&&period)w.put_i32(60);
    auto bytes=w.take();bytes.resize(bytes.size()-truncate_tail);TlReader reader(bytes);std::vector<ApiMessage> messages;
    bool single=false,complete=false;std::string error;
    assert(parse_message_vector(reader,messages,1,single,complete,error));
    assert(complete==(truncate_tail==0));assert(!single&&reader.remaining()==0&&messages.size()==1);
    return messages.front();
}
std::vector<std::uint8_t> cached(const ApiMessage& m,const std::string& p) {
    app::cache::DialogCacheSnapshot s;
    ApiContact contact;contact.peer={ApiPeerKind::User,123,456};contact.title="Synthetic peer";
    s.contacts={contact};s.histories={{},{m}};s.history_loaded={false,true};
    s.history_complete={false,true};s.unread_counts={0,0};
    s.dialog_previews.resize(2);s.read_inbox_max_ids={0,0};s.server_read_inbox_max_ids={0,0};s.read_outbox_max_ids={0,0};
    std::string error;
    if(!app::cache::save_dialog_cache(p,42,s,error)){std::cerr<<error<<"\n";std::abort();}
    app::cache::DialogCacheSnapshot restored;
    assert(app::cache::load_dialog_cache(p,42,restored,error));
    assert(restored.histories[1].size()==1);
    const auto& loaded = restored.histories[1][0];
    assert(!restored.privacy_metadata_missing);
    assert(loaded.ttl_period == m.ttl_period);
    assert(loaded.media_info.ttl_seconds == m.media_info.ttl_seconds);
    assert(loaded.media_info.spoiler == m.media_info.spoiler);
    assert(loaded.media_info.has_file_reference() == (m.media_info.ttl_seconds == 0));
    if (loaded.media_info.ttl_seconds) {
        assert(loaded.media_info.access_hash==0);
        assert(loaded.media_info.thumbnail.empty());
        assert(loaded.media_info.file_reference.empty());
        assert(loaded.media_info.waveform.empty());
    }
    std::ifstream input(p,std::ios::binary);
    return {std::istreambuf_iterator<char>(input),{}};
}
void transport_error(int code) {
    int server=socket(AF_INET,SOCK_STREAM,0);assert(server>=0);
    sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    assert(bind(server,(sockaddr*)&addr,sizeof(addr))==0);socklen_t size=sizeof(addr);
    assert(getsockname(server,(sockaddr*)&addr,&size)==0);assert(listen(server,1)==0);
    SessionData s;s.server_address="127.0.0.1";s.port=ntohs(addr.sin_port);
    s.user_id=1;s.dc_id=2;s.api_id=1;SessionState st;st.session_id=12345;
    Connection c(s,st);std::string error;assert(c.start(error));
    int peer=accept(server,nullptr,nullptr);assert(peer>=0);c.pump();ConnectionEvent event;
    while(c.pop_event(event)){}
    TlWriter w;w.put_i32(code);auto frame=abridged_frame(w.take());
    assert(send(peer,frame.data(),frame.size(),0)==ssize_t(frame.size()));
    usleep(10000);bool saw=false;
    for(int i=0;i<20;++i){c.pump();while(c.pop_event(event))if(event.type==ConnectionEventType::Error){
        saw=true;std::cout<<"wire_error="<<code<<" application_error="<<event.error_code<<" detail="<<event.detail<<"\n";
        assert(event.error_code==code);assert(event.detail=="Telegram transport error "+std::to_string(code));
    }}
    assert(saw);c.close();close(peer);close(server);
}

void video(double duration, int expected, bool ttl=false, bool spoiler=false) {
    TlWriter w;
    w.put_u32(tl_schema::ctor::messageMediaDocument);
    w.put_u32(1U|(ttl?4U:0)|(spoiler?16U:0));
    w.put_u32(tl_schema::ctor::document);w.put_u32(0);
    w.put_i64(2001);w.put_i64(2002);w.put_bytes({7,8,9});
    w.put_i32(1700000000);w.put_string("video/mp4");w.put_i64(8192);w.put_i32(2);
    w.put_u32(0x1cb5c415);w.put_i32(1);w.put_u32(tl_schema::ctor::documentAttributeVideo);
    w.put_u32(0);std::uint64_t bits=0;std::memcpy(&bits,&duration,sizeof(bits));w.put_u64(bits);
    w.put_i32(320);w.put_i32(240);if(ttl)w.put_i32(3);
    w.put_u32(0x12345678);auto bytes=w.take();TlReader reader(bytes);ApiMedia media;std::string error;
    assert(parse_media_object(reader,media,error));
    assert(media.kind==ApiMediaKind::Video&&media.id==2001);
    assert(media.duration==(ttl?0:expected));
    assert(media.ttl_seconds==(ttl?3:0));
    assert(media.spoiler==(!ttl&&spoiler));
    assert(media.has_file_reference()==!ttl);
    std::uint32_t sentinel=0;assert(reader.get_u32(sentinel)&&sentinel==0x12345678&&reader.remaining()==0);
}
void standalone_photo() {
    TlWriter w;w.put_u32(0xfb197a65);w.put_u32(0);w.put_i64(1001);w.put_i64(1002);
    w.put_bytes({1,2,3});w.put_i32(1700000000);w.put_u32(0x1cb5c415);w.put_i32(1);
    w.put_u32(0x75c78e60);w.put_string("m");w.put_i32(320);w.put_i32(240);w.put_i32(1024);w.put_i32(2);
    w.put_u32(0x12345678);auto bytes=w.take();TlReader reader(bytes);ApiMedia media;std::string error;
    assert(parse_photo_object(reader,media,error));assert(media.id==1001&&media.has_file_reference());
    assert(media.kind==ApiMediaKind::Photo&&media.width==320&&media.height==240);
    std::uint32_t sentinel=0;assert(reader.get_u32(sentinel)&&sentinel==0x12345678&&reader.remaining()==0);
}
void entities() {
    TlWriter w;w.put_u32(0x1cb5c415);w.put_i32(3);
    for(auto range:std::vector<std::pair<int,int>>{{0,2},{1,1},{2,1}}) {
        w.put_u32(0xbd610bc9);w.put_i32(range.first);w.put_i32(range.second);
    }
    w.put_u32(0x12345678);auto bytes=w.take();TlReader reader(bytes);std::vector<ApiTextEntity> result;std::string error;
    assert(parse_text_entity_vector(reader,"😀x",result,error));
    assert(result.size()==2&&result[0].offset==0&&result[0].length==2&&result[1].offset==2);
    std::uint32_t sentinel=0;assert(reader.get_u32(sentinel)&&sentinel==0x12345678&&reader.remaining()==0);
}
void short_and_service_ttl() {
    for(auto constructor : {tl_schema::ctor::updateShortMessage,
                            tl_schema::ctor::updateShortChatMessage,
                            tl_schema::ctor::updateShortSentMessage}) {
        TlWriter w;w.put_u32(constructor);w.put_u32(1U<<25);w.put_i32(77);
        if(constructor!=tl_schema::ctor::updateShortSentMessage) {
            w.put_i64(123);
            if(constructor==tl_schema::ctor::updateShortChatMessage) w.put_i64(456);
            w.put_string("short TTL");
        }
        w.put_i32(10);w.put_i32(1);w.put_i32(1700000000);w.put_i32(60);
        UpdatesResult result;std::string error;assert(parse_updates(w.take(),result,error));
        assert(result.updates.size()==1&&result.updates[0].message.ttl_period==60);
        assert(result.updates[0].message.timestamp==1700000000);
    }
    TlWriter w;w.put_u32(0x1cb5c415);w.put_i32(1);w.put_u32(tl_schema::ctor::messageService);
    w.put_u32(1U<<25);w.put_i32(77);w.put_u32(tl_schema::ctor::peerUser);w.put_i64(123);
    w.put_i32(1700000000);w.put_u32(0xb6aef7b0);w.put_i32(60);
    auto bytes=w.take();TlReader reader(bytes);std::vector<ApiMessage> messages;
    bool single=false,complete=false;std::string error;
    assert(parse_message_vector(reader,messages,1,single,complete,error));
    assert(complete&&messages.size()==1&&messages[0].ttl_period==60&&messages[0].service);
}
void legacy(const std::string& fixture) {
    app::cache::DialogCacheSnapshot s;std::string error;
    assert(app::cache::load_dialog_cache(fixture,42,s,error));
    assert(s.privacy_metadata_missing);
}
int main(int argc,char**argv){
    assert(argc==3);std::string root=argv[1];
    auto plain=photo(false,false), ttl=photo(true,false), hidden=photo(false,true);
    assert(plain.ttl_period==0&&plain.media_info.ttl_seconds==0&&!plain.media_info.spoiler);
    assert(ttl.ttl_period==60&&ttl.media_info.ttl_seconds==5&&!ttl.media_info.has_file_reference());
    assert(ttl.no_forwards&&ttl.media.find("open on your phone")!=std::string::npos);
    assert(hidden.media_info.spoiler&&hidden.media_info.has_file_reference());
    auto ordinary=cached(plain,root+"/ordinary.cache");
    auto expiring=cached(ttl,root+"/expiring.cache");
    auto spoiler=cached(hidden,root+"/spoiler.cache");
    assert(ordinary!=expiring&&ordinary!=spoiler);
    auto partial = photo(true,false,8);
    assert(partial.ttl_period==1&&partial.timestamp==1&&partial.text.empty());
    assert(partial.media_info.kind==ApiMediaKind::None&&!partial.media_info.has_file_reference());
    auto partial_media = photo(true,false,4,false);
    assert(partial_media.ttl_period==0&&partial_media.media_info.ttl_seconds==1);
    assert(!partial_media.media_info.has_file_reference()&&partial_media.media_info.thumbnail.empty());
    auto unsafe_cache_input=plain;
    unsafe_cache_input.media_info.ttl_seconds=7;
    unsafe_cache_input.media_info.file_reference.assign(16,0xe1);
    unsafe_cache_input.media_info.thumbnail.assign(16,0xe2);
    unsafe_cache_input.media_info.waveform.assign(16,0xe3);
    const auto protected_bytes=cached(unsafe_cache_input,root+"/ttl-defense.cache");
    for(auto byte:{0xe1,0xe2,0xe3}) {
        std::vector<std::uint8_t> needle(16,byte);
        assert(std::search(protected_bytes.begin(),protected_bytes.end(),needle.begin(),needle.end())==protected_bytes.end());
    }
    short_and_service_ttl();
    legacy(argv[2]);
    video(67.25,68);video(0,0);video(-1,0);video(std::numeric_limits<double>::infinity(),0);
    video(std::numeric_limits<double>::quiet_NaN(),0);video(double(std::numeric_limits<int>::max())+1,0);
    video(67.25,68,false,true);video(67.25,68,true,true);standalone_photo();entities();
    transport_error(-404);transport_error(-429);transport_error(-444);
    std::cout<<"PASS: TTL fail-closed, spoiler/cache-v17 preservation, legacy privacy marker, video double bounds, standalone parser/entity boundaries, transport error codes\n";
}
