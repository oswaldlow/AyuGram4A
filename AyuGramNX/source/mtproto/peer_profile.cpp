#include "tg3ds/mtproto/api.hpp"
#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/tl_walker.hpp"
#include <algorithm>
#include <limits>
namespace tg3ds::mtproto {
namespace {
namespace c=tl_schema::ctor;
namespace f=tl_schema::field;
class ProfileVisitor final : public TlVisitor {
public:
    ApiPeerProfile out;
    bool valid=true;
    bool begin_object(std::uint32_t ctor,std::size_t depth,std::uint32_t parent,std::uint16_t field) override {
        if(depth==0&&ctor!=c::users_userFull&&ctor!=c::messages_chatFull)return false;
        if(ctor==c::userFull)out.peer.type=ApiPeerType::User;
        if(ctor==c::chatFull)out.peer.type=ApiPeerType::Chat;
        if(ctor==c::channelFull)out.peer.type=ApiPeerType::Channel;
        const bool records=(parent==c::users_userFull&&(field==f::users_userFull_users||field==f::users_userFull_chats))||
            (parent==c::messages_chatFull&&(field==f::messages_chatFull_users||field==f::messages_chatFull_chats));
        if(records){record_={};record_id_=0;record_depth_=depth;record_active_=true;record_type_=ctor==c::user||ctor==c::userEmpty?ApiPeerType::User:ctor==c::chat||ctor==c::chatForbidden||ctor==c::chatEmpty?ApiPeerType::Chat:ApiPeerType::Channel;last_name_.clear();}
        if(ctor==c::chatParticipantsForbidden)out.members_hidden=true;
        if(ctor==c::chatParticipant||ctor==c::chatParticipantCreator||ctor==c::chatParticipantAdmin){member_id_=0;member_depth_=depth;role_=ctor==c::chatParticipantCreator?"Owner":ctor==c::chatParticipantAdmin?"Admin":"";}
        if(record_active_&&parent==c::user&&field==f::user_status) {
            record_.status=ctor==c::userStatusOnline?1:ctor==c::userStatusOffline?2:ctor==c::userStatusRecently?3:ctor==c::userStatusLastWeek?4:ctor==c::userStatusLastMonth?5:0;
        }
        return true;
    }
    void end_object(std::uint32_t ctor,std::size_t depth) override {
        if((ctor==c::chatParticipant||ctor==c::chatParticipantCreator||ctor==c::chatParticipantAdmin)&&depth==member_depth_&&member_id_>0){
            if(out.members.size()<200)out.members.push_back({member_id_,{},role_});
        }
        if(!record_active_||depth!=record_depth_)return;
        record_active_=false;
        if(!last_name_.empty()){if(!record_.title.empty())record_.title+=' ';record_.title+=last_name_;}
        if(record_id_==out.peer.id&&record_type_==out.peer.type){
            out.title=record_.title;out.username=record_.username;out.phone=record_.phone;
            out.bot=record_.bot;out.broadcast=record_.broadcast;out.status=record_.status;out.status_time=record_.status_time;
            if(out.members_count<0)out.members_count=record_.members_count;
        }
        if(record_type_==ApiPeerType::User)for(auto& member:out.members)if(member.id==record_id_)member.name=record_.title;
    }
    void on_integer(std::uint32_t ctor,std::uint16_t field,std::int64_t value) override {
        if((ctor==c::userFull&&field==f::userFull_id)||(ctor==c::chatFull&&field==f::chatFull_id)||(ctor==c::channelFull&&field==f::channelFull_id))out.peer.id=value;
        if(ctor==c::userFull&&field==f::userFull_flags)out.blocked=(value&1)!=0;
        if(ctor==c::userFull&&field==f::userFull_common_chats_count)out.common_chats_count=count(value);
        if(ctor==c::channelFull){
            if(field==f::channelFull_participants_count)out.members_count=count(value);
            if(field==f::channelFull_admins_count)out.admins_count=count(value);
            if(field==f::channelFull_online_count)out.online_count=count(value);
            if(field==f::channelFull_flags2)out.members_hidden=(value&4)!=0;
        }
        if((ctor==c::chatParticipant&&field==f::chatParticipant_user_id)||(ctor==c::chatParticipantCreator&&field==f::chatParticipantCreator_user_id)||(ctor==c::chatParticipantAdmin&&field==f::chatParticipantAdmin_user_id))member_id_=value;
        if(!record_active_)return;
        if((ctor==c::user&&field==f::user_id)||(ctor==c::userEmpty&&field==f::userEmpty_id)||
            (ctor==c::chat&&field==f::chat_id)||(ctor==c::chatForbidden&&field==f::chatForbidden_id)||(ctor==c::chatEmpty&&field==f::chatEmpty_id)||
            (ctor==c::channel&&field==f::channel_id)||(ctor==c::channelForbidden&&field==f::channelForbidden_id))record_id_=value;
        if(ctor==c::user&&field==f::user_flags)record_.bot=(value&(1<<14))!=0;
        if(ctor==c::channel&&field==f::channel_flags)record_.broadcast=(value&(1<<5))!=0;
        if((ctor==c::chat&&field==f::chat_participants_count)||(ctor==c::channel&&field==f::channel_participants_count))record_.members_count=count(value);
        if((ctor==c::userStatusOnline&&field==f::userStatusOnline_expires)||(ctor==c::userStatusOffline&&field==f::userStatusOffline_was_online))record_.status_time=count(value);
    }
    void on_string(std::uint32_t ctor,std::uint16_t field,const std::string& value) override {
        if((ctor==c::userFull&&field==f::userFull_about)||(ctor==c::chatFull&&field==f::chatFull_about)||(ctor==c::channelFull&&field==f::channelFull_about)){if(value.size()>4096)valid=false;else out.about=value;}
        if(!record_active_)return;
        if(value.size()>4096){valid=false;return;}
        if((ctor==c::user&&field==f::user_first_name)||(ctor==c::chat&&field==f::chat_title)||(ctor==c::chatForbidden&&field==f::chatForbidden_title)||(ctor==c::channel&&field==f::channel_title)||(ctor==c::channelForbidden&&field==f::channelForbidden_title))record_.title=value;
        if(ctor==c::user&&field==f::user_last_name)last_name_=value;
        if((ctor==c::user&&field==f::user_username)||(ctor==c::channel&&field==f::channel_username))record_.username=value;
        if(ctor==c::user&&field==f::user_phone)record_.phone=value;
    }
private:
    int count(std::int64_t value){if(value<0||value>std::numeric_limits<std::int32_t>::max()){valid=false;return -1;}return static_cast<int>(value);}
    ApiPeerProfile record_;
    ApiPeerType record_type_=ApiPeerType::User;
    std::int64_t record_id_=0,member_id_=0;
    std::size_t record_depth_=0,member_depth_=0;
    bool record_active_=false;
    std::string last_name_,role_;
};
bool parse_impl(const std::vector<std::uint8_t>& body,ApiPeerProfile& result,std::string& error,int depth){
    if(depth>4||body.size()>4U*1024U*1024U){error="Profile response is too large";return false;}
    TlReader probe(body);std::uint32_t ctor=0;
    if(!probe.get_u32(ctor)){error="Missing profile response";return false;}
    if(ctor==0x3072cfa1){std::vector<std::uint8_t> packed,unpacked;if(!probe.get_bytes(packed)||probe.remaining()||!unpack_gzip_packed(packed,unpacked,error))return false;return parse_impl(unpacked,result,error,depth+1);}
    if(ctor!=c::users_userFull&&ctor!=c::messages_chatFull){error="Unexpected profile response";return false;}
    TlReader reader(body);ProfileVisitor visitor;
    if(!walk_object(reader,tl_schema::kAnyType,&visitor,error)||reader.remaining()!=0||!visitor.valid||visitor.out.peer.id<=0){if(error.empty())error="Invalid profile response";return false;}
    result=std::move(visitor.out);return true;
}
}
std::vector<std::uint8_t> make_get_peer_profile(const ApiInputPeer& peer){
    TlWriter w;
    if(peer.kind==ApiPeerKind::Self){w.put_u32(0xb60f5918);w.put_u32(0xf7c1b13f);}
    else if(peer.kind==ApiPeerKind::User&&peer.user_id>0&&peer.access_hash!=0){w.put_u32(0xb60f5918);w.put_u32(0xf21158c6);w.put_i64(peer.user_id);w.put_i64(peer.access_hash);}
    else if(peer.kind==ApiPeerKind::Chat&&peer.user_id>0){w.put_u32(0xaeb00b34);w.put_i64(peer.user_id);}
    else if(peer.kind==ApiPeerKind::Channel&&peer.user_id>0&&peer.access_hash!=0){w.put_u32(0x08736a09);w.put_u32(0xf35aec28);w.put_i64(peer.user_id);w.put_i64(peer.access_hash);}
    return w.take();
}
bool parse_peer_profile(const std::vector<std::uint8_t>& body,ApiPeerProfile& result,std::string& error){
    result={};error.clear();ApiPeerProfile parsed;if(!parse_impl(body,parsed,error,0))return false;result=std::move(parsed);return true;
}
}
