#pragma once
#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include "tg3ds/mtproto/tl_schema_table.hpp"
namespace profile_fixture {
using tg3ds::mtproto::TlWriter;
namespace c=tg3ds::mtproto::tl_schema::ctor;
inline void vector(TlWriter& w,int size){w.put_u32(0x1cb5c415);w.put_i32(size);}
inline void user(TlWriter& w,int id,const std::string& name){
 w.put_u32(c::user);w.put_u32(2|4|8|16|64);w.put_u32(0);w.put_i64(id);w.put_string(name);w.put_string("Example");w.put_string("example");w.put_string("905550001122");w.put_u32(c::userStatusOffline);w.put_i32(1700000000);
}
inline void notify(TlWriter& w){w.put_u32(0x99622c0c);w.put_u32(0);}
inline std::vector<std::uint8_t> personal(int id=1){
 TlWriter w;w.put_u32(c::users_userFull);w.put_u32(c::userFull);w.put_u32(3);w.put_u32(0);w.put_i64(id);w.put_string("A biography with a link https://example.org");w.put_u32(0xf47741f7);w.put_u32(0);notify(w);w.put_i32(2);vector(w,0);vector(w,1);user(w,id,"Alice");return w.take();
}
inline std::vector<std::uint8_t> group(){
 TlWriter w;w.put_u32(c::messages_chatFull);w.put_u32(c::chatFull);w.put_u32(0);w.put_i64(7);w.put_string("Group description");
 w.put_u32(c::chatParticipants);w.put_i64(7);vector(w,2);w.put_u32(c::chatParticipantCreator);w.put_u32(0);w.put_i64(1);w.put_u32(c::chatParticipant);w.put_u32(0);w.put_i64(2);w.put_i64(1);w.put_i32(0);w.put_i32(1);notify(w);
 vector(w,1);w.put_u32(c::chat);w.put_u32(0);w.put_i64(7);w.put_string("Small group");w.put_u32(0x37c1011c);w.put_i32(2);w.put_i32(0);w.put_i32(0);
 vector(w,2);user(w,1,"Alice");user(w,2,"Bob");return w.take();
}
inline std::vector<std::uint8_t> channel(){
 TlWriter w;w.put_u32(c::messages_chatFull);w.put_u32(c::channelFull);w.put_u32(1|2|(1<<13));w.put_u32(4);w.put_i64(8);w.put_string("Channel description");w.put_i32(10);w.put_i32(2);w.put_i32(3);w.put_i32(0);w.put_i32(0);w.put_i32(0);w.put_u32(0x2331b22d);w.put_i64(0);notify(w);vector(w,0);w.put_i32(0);
 vector(w,1);w.put_u32(c::channel);w.put_u32((1<<13)|(1<<6)|(1<<5));w.put_u32(0);w.put_i64(8);w.put_i64(88);w.put_string("News channel");w.put_string("news_example");w.put_u32(0x37c1011c);w.put_i32(0);vector(w,0);return w.take();
}
}
