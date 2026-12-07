#include "tg3ds/app/presence.hpp"
#include <algorithm>
#include <ctime>
#include <limits>

namespace tg3ds::app {
namespace {
bool same(mtproto::ApiPeerRef a,mtproto::ApiPeerRef b) { return a.type==b.type&&a.id==b.id; }
const char* verb(mtproto::ApiActivity a) {
    using A=mtproto::ApiActivity;
    switch(a) {
        case A::Typing: return "typing…";
        case A::RecordVoice: return "recording voice…";
        case A::RecordVideo: return "recording video…";
        case A::UploadVoice: return "sending voice…";
        case A::UploadVideo: return "sending video…";
        case A::UploadPhoto: return "sending photo…";
        case A::UploadFile: return "sending file…";
        case A::ChooseSticker: return "choosing sticker…";
        case A::ChooseContact: return "choosing contact…";
        case A::Location: return "sharing location…";
        case A::Game: return "playing a game…";
        default: return "";
    }
}
std::string last_seen(std::int32_t when,std::int64_t now) {
    if(when<=0||when>now) return "Last seen recently";
    const auto age=now-when;
    if(age<60) return "Last seen just now";
    if(age<3600) return "Last seen "+std::to_string(age/60)+" min ago";
    if(age<86400) return "Last seen "+std::to_string(age/3600)+" h ago";
    const std::time_t t=when;std::tm date{};
    if(!localtime_r(&t,&date)) return "Last seen recently";
    char buf[32];std::strftime(buf,sizeof(buf),"Last seen %d %b %Y",&date);return buf;
}
}
void PresenceTracker::reset() { users_.clear();activities_.clear(); }
void PresenceTracker::observe_user(const mtproto::ApiUser& u) {
    if(u.id<=0||u.min) return; // Partial records cannot erase privacy/status data.
    auto it=std::find_if(users_.begin(),users_.end(),[&](const User& e){return e.id==u.id;});
    if(it==users_.end()) {
        if(users_.size()>=512)users_.erase(users_.begin());
        users_.push_back({u.id,{},mtproto::ApiPresence::Unknown,0});it=users_.end()-1;
    }
    if(!u.first_name.empty()||!u.last_name.empty()) {
        it->name=u.first_name.empty()?u.last_name:u.first_name;
        const auto line=it->name.find_first_of("\r\n\t");if(line!=std::string::npos)it->name.resize(line);
        // No byte truncation: a display name must remain valid UTF-8.
        if(it->name.size()>256)it->name="Member";
    }
    if(u.deleted||u.bot) {it->state=mtproto::ApiPresence::Hidden;it->time=0;}
    else if(u.presence!=mtproto::ApiPresence::Unknown) {it->state=u.presence;it->time=u.presence_time;}
}
void PresenceTracker::apply(const mtproto::ApiUpdate& u,std::int64_t now,std::int64_t self) {
    if(u.kind==mtproto::ApiUpdateKind::UserStatus) {
        if(u.peer.type!=mtproto::ApiPeerType::User||u.peer.id==self)return;
        mtproto::ApiUser user;user.id=u.peer.id;user.presence=u.presence;user.presence_time=u.presence_time;observe_user(user);return;
    }
    if(u.kind==mtproto::ApiUpdateKind::NewMessage) {
        activities_.erase(std::remove_if(activities_.begin(),activities_.end(),[&](const Activity& e){
            return same(e.peer,u.message.peer)&&same(e.actor,u.message.sender)&&e.topic==u.message.topic_id;
        }),activities_.end());return;
    }
    if(u.kind!=mtproto::ApiUpdateKind::Typing||u.peer.id<=0||u.actor.id<=0||u.topic_id<0||
       u.peer.type==mtproto::ApiPeerType::None||u.actor.type==mtproto::ApiPeerType::None||
       (u.actor.type==mtproto::ApiPeerType::User&&u.actor.id==self))return;
    activities_.erase(std::remove_if(activities_.begin(),activities_.end(),[&](const Activity& e){
        return e.expiry<=now||(same(e.peer,u.peer)&&same(e.actor,u.actor)&&e.topic==u.topic_id);
    }),activities_.end());
    if(u.activity==mtproto::ApiActivity::None||now<0||now>std::numeric_limits<std::int64_t>::max()-6000000)return;
    if(activities_.size()>=64)activities_.erase(activities_.begin());
    activities_.push_back({u.peer,u.actor,u.topic_id,u.activity,now+6000000});
}
std::string PresenceTracker::describe(mtproto::ApiPeerRef peer,std::int32_t topic,std::int64_t now,std::int64_t utc) {
    activities_.erase(std::remove_if(activities_.begin(),activities_.end(),[&](const Activity& e){return e.expiry<=now;}),activities_.end());
    const Activity* latest=nullptr;unsigned count=0;
    for(const auto& e:activities_)if(same(e.peer,peer)&&e.topic==topic){latest=&e;++count;}
    if(count>1)return std::to_string(count)+" people active…";
    if(latest) {
        if(peer.type==mtproto::ApiPeerType::User)return verb(latest->action);
        const auto it=std::find_if(users_.begin(),users_.end(),[&](const User& e){return latest->actor.type==mtproto::ApiPeerType::User&&e.id==latest->actor.id;});
        const std::string name=it==users_.end()||it->name.empty()?"Someone":it->name;
        return name+": "+verb(latest->action);
    }
    if(peer.type!=mtproto::ApiPeerType::User)return {};
    const auto it=std::find_if(users_.begin(),users_.end(),[&](const User& e){return e.id==peer.id;});
    if(it==users_.end())return {};
    using P=mtproto::ApiPresence;
    switch(it->state) {
        case P::Online: return it->time>utc?"Online":"Last seen recently";
        case P::Offline: return last_seen(it->time,utc);
        case P::Recently: return "Last seen recently";
        case P::LastWeek: return "Last seen within a week";
        case P::LastMonth: return "Last seen within a month";
        default: return {};
    }
}
}
