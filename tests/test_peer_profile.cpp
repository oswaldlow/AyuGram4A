#include "profile_fixture.hpp"
#include <cassert>
#include <iostream>
using namespace tg3ds::mtproto;
int main(){
 ApiPeerProfile p;std::string error;
 assert(parse_peer_profile(profile_fixture::personal(),p,error));
 assert(p.peer.id==1&&p.peer.type==ApiPeerType::User&&p.title=="Alice Example"&&p.username=="example"&&p.phone=="905550001122"&&p.blocked&&p.status==2&&p.status_time==1700000000&&p.common_chats_count==2);
 assert(parse_peer_profile(profile_fixture::group(),p,error));
 assert(p.peer.id==7&&p.title=="Small group"&&p.members_count==2&&p.members.size()==2&&p.members[0].name=="Alice Example"&&p.members[0].role=="Owner"&&p.members[1].name=="Bob Example");
 if(!parse_peer_profile(profile_fixture::channel(),p,error)){std::cerr<<error<<'\n';return 1;}
 assert(p.peer.id==8&&p.peer.type==ApiPeerType::Channel&&p.broadcast&&p.members_count==10&&p.online_count==3&&p.admins_count==2&&p.members_hidden&&p.username=="news_example");
 for(const auto& body:{profile_fixture::personal(),profile_fixture::group(),profile_fixture::channel()})for(std::size_t n=0;n<body.size();++n){auto truncated=std::vector<std::uint8_t>(body.begin(),body.begin()+n);assert(!parse_peer_profile(truncated,p,error)&&p.title.empty());}
 auto extra=profile_fixture::personal();extra.push_back(0);assert(!parse_peer_profile(extra,p,error));
 const ApiInputPeer peers[]={{},{ApiPeerKind::User,3,33},{ApiPeerKind::Chat,7,0},{ApiPeerKind::Channel,8,88}};
 const std::uint32_t methods[]={0xb60f5918,0xb60f5918,0xaeb00b34,0x08736a09};
 for(int i=0;i<4;++i){auto bytes=make_get_peer_profile(peers[i]);TlReader r(bytes);std::uint32_t method;assert(r.get_u32(method)&&method==methods[i]);assert(bytes.size()==(i==0?8:i==2?12:24));}
 assert(make_get_peer_profile({ApiPeerKind::User,3,0}).empty());assert(make_get_peer_profile({ApiPeerKind::Channel,0,88}).empty());
 std::cout<<"profile: users/basic groups/channels, member names/counts, status/privacy, request types, all truncations and trailing data passed\n";
}
