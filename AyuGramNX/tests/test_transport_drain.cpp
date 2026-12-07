#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "tg3ds/mtproto/connection.hpp"
#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/mtproto/tl.hpp"
using namespace tg3ds;using namespace tg3ds::mtproto;
std::vector<std::uint8_t> packet(SessionData& s,SessionState& st,std::int64_t id){
 TlWriter w;w.put_i64(1);w.put_i64(st.session_id);w.put_i64(id);w.put_i32(0);w.put_i32(4);w.put_u32(0x11223344);auto plain=w.take();plain.resize(64,0x55);auto key=derive_msg_key(s.auth_key,plain,false);auto mat=derive_aes_material(s.auth_key,key,false);std::vector<std::uint8_t> enc;assert(aes_ige_encrypt(mat.key,mat.iv,plain,enc));auto kid=derive_auth_key_id(s.auth_key);std::vector<std::uint8_t> p(kid.begin(),kid.end());p.insert(p.end(),key.begin(),key.end());p.insert(p.end(),enc.begin(),enc.end());return abridged_frame(p);
}
int main(){
 int server=socket(AF_INET,SOCK_STREAM,0);assert(server>=0);sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);assert(bind(server,(sockaddr*)&addr,sizeof(addr))==0);socklen_t size=sizeof(addr);getsockname(server,(sockaddr*)&addr,&size);assert(listen(server,1)==0);
 SessionData session;session.server_address="127.0.0.1";session.port=ntohs(addr.sin_port);session.user_id=1;session.dc_id=2;session.api_id=1;SessionState state;state.session_id=12345;std::string error;Connection c(session,state);assert(c.start(error));int peer=accept(server,nullptr,nullptr);assert(peer>=0);c.pump();ConnectionEvent event;while(c.pop_event(event)){}
 auto id=(platform::unix_time_microseconds()/1000000LL<<32)|1;std::vector<std::uint8_t> batch;for(int i=0;i<9;++i){auto p=packet(session,state,id+4*i);batch.insert(batch.end(),p.begin(),p.end());}assert(send(peer,batch.data(),batch.size(),0)==ssize_t(batch.size()));
 usleep(10000);int count=0;for(int i=0;i<20;++i){c.pump();while(c.pop_event(event)){if(event.type==ConnectionEventType::IncomingMessage)++count;else if(event.type==ConnectionEventType::Error)std::cout<<"error="<<event.detail<<"\n";}}
 assert(count==9);assert(c.phase()==ConnectionPhase::Open);std::cout<<"sent_frames=9 sent_bytes="<<batch.size()<<" after_20_pumps_received="<<count<<"\n";
 std::uint8_t extra=22;assert(send(peer,&extra,1,0)==1);usleep(10000);for(int i=0;i<20;++i){c.pump();while(c.pop_event(event)){if(event.type==ConnectionEventType::IncomingMessage)++count;}}
 assert(count==9);std::cout<<"buffer drain without new bytes passed\n";c.close();close(peer);close(server);
}
