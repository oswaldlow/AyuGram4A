#include "tg3ds/app/controller.hpp"
#include "tg3ds/mtproto/compression.hpp"
#include "tg3ds/mtproto/message_parser.hpp"
#include "tg3ds/platform/slow_trace.hpp"
#include "tg3ds/ui/message_links.hpp"
#include <algorithm>
#include <limits>

namespace tg3ds::app {
namespace {
constexpr std::int64_t kCacheUs=300000000, kRetryUs=30000000;
MessageMedia project_media(const mtproto::ApiMedia& a) {
    MessageMedia m;
    m.kind=static_cast<MediaKind>(a.kind);m.id=a.id;m.access_hash=a.access_hash;
    m.dc_id=a.dc_id;m.size=a.size;m.width=a.width;m.height=a.height;
    m.duration=a.duration;m.mime_type=a.mime_type;m.file_name=a.file_name;
    m.alt=a.sticker_alt;m.thumbnail_type=a.thumbnail_type;m.thumbnail=a.thumbnail;
    m.spoiler=a.spoiler;m.ttl_seconds=a.ttl_seconds;
    m.thumbnail_fingerprint=1469598103934665603ULL;
    for(auto b:m.thumbnail){m.thumbnail_fingerprint^=b;m.thumbnail_fingerprint*=1099511628211ULL;}
    return m;
}
Message project_ad(const SponsoredState::Ad& ad) {
    const auto& a=ad.data;Message m;
    m.id=ad.ui_id;m.author=a.title;m.text=a.text;m.no_forwards=true;
    m.media=project_media(a.media);
    for(const auto& e:a.entities){
        MessageEntity v;v.kind=static_cast<MessageEntityKind>(e.kind);
        v.offset=e.offset;v.length=e.length;v.data=e.data;
        v.related_id=e.related_id;v.collapsed=e.collapsed;m.entities.push_back(std::move(v));
    }
    m.sponsored=std::make_shared<SponsoredMessageInfo>();auto& s=*m.sponsored;
    s.random_id=a.random_id;s.url=a.url;s.title=a.title;s.button_text=a.button_text;
    s.sponsor_info=a.sponsor_info;s.additional_info=a.additional_info;
    s.recommended=a.recommended;s.can_report=a.can_report;s.color=a.color;
    s.photo=project_media(a.photo);return m;
}
bool same(const mtproto::ApiInputPeer& a,const mtproto::ApiInputPeer& b) {
    return a.kind==b.kind && a.user_id==b.user_id;
}
}
void AppController::reset_sponsored() {
    sponsored_={};sponsored_.account=session_.user_id;
    model_.messages.erase(std::remove_if(model_.messages.begin(),model_.messages.end(),
        [](const Message& m){return static_cast<bool>(m.sponsored);}),model_.messages.end());
    const auto revision=model_.sponsored_report.revision+1;
    model_.sponsored_report={};model_.sponsored_report.revision=revision;
}
void AppController::pump_sponsored() {
    if(sponsored_.account!=session_.user_id)reset_sponsored();
    const auto now=platform::monotonic_time_microseconds();
    bool changed=false;
    for(auto it=sponsored_.requests.begin();it!=sponsored_.requests.end();) {
        if(now-it->second.sent_at<kRetryUs){++it;continue;}
        const auto request=it->second;
        auto c=sponsored_.channels.find(request.channel);
        if(c!=sponsored_.channels.end()&&c->second.generation==request.generation){
            if(request.kind==SponsoredState::Kind::Query){c->second.pending=false;c->second.retry_at=now+kRetryUs;}
            for(auto& ad:c->second.ads)if(request.kind==SponsoredState::Kind::View&&ad.data.random_id==request.random_id){
                ad.view_pending=false;ad.view_retry_at=now+kRetryUs;
            }
        }
        if(request.kind==SponsoredState::Kind::Report&&model_.sponsored_report.random_id==request.random_id){
            model_.sponsored_report.pending=false;
            model_.sponsored_report.feedback="Could not send report. Try again.";
            ++model_.sponsored_report.revision;
        }
        it=sponsored_.requests.erase(it);
    }
    for(auto& entry:sponsored_.channels) {
        auto& c=entry.second;
        if(c.loaded && now-c.fetched_at>=kCacheUs){
            changed=changed||!c.ads.empty();c.ads.clear();c.loaded=false;
        }
    }
    if(changed)rebuild_model();
    if(suspended_||auth_mode_||session_.user_id<=0||model_.account_id!=session_.user_id||!model_.chat_open||model_.forum_open||
       model_.cached_read_only||model_.selected_dialog>=model_.dialogs.size()||
       model_.dialogs[model_.selected_dialog].kind!=DialogKind::Channel||
       !connection_||connection_->phase()!=mtproto::ConnectionPhase::Open||
       !api_initialized_||flood_wait_active())return;
    const auto peer=peer_for_dialog(model_.selected_dialog);
    if(peer.kind!=mtproto::ApiPeerKind::Channel)return;
    auto found=sponsored_.channels.find(peer.user_id);
    if(found==sponsored_.channels.end()){
        if(sponsored_.channels.size()>=4){
            auto oldest=std::min_element(sponsored_.channels.begin(),sponsored_.channels.end(),
                [](const auto& a,const auto& b){return a.second.fetched_at<b.second.fetched_at;});
            sponsored_.channels.erase(oldest);
        }
        SponsoredState::Channel c;c.peer=peer;c.generation=++sponsored_.serial;
        found=sponsored_.channels.emplace(peer.user_id,std::move(c)).first;
    }
    auto& channel=found->second;
    if(channel.loaded||channel.pending||channel.retry_at>now||sponsored_.requests.size()>=32)return;
    const auto bytes=mtproto::make_get_sponsored_messages(peer);
    std::int64_t request_id=0;std::string error;
    if(bytes.empty()||!connection_->send_rpc(bytes,request_id,error)){channel.retry_at=now+kRetryUs;return;}
    channel.pending=true;
    SponsoredState::Request request;request.kind=SponsoredState::Kind::Query;
    request.generation=channel.generation;
    request.channel=peer.user_id;request.sent_at=now;
    sponsored_.requests.emplace(request_id,std::move(request));
}
void AppController::append_sponsored_messages() {
    if(sponsored_.account!=session_.user_id||!model_.chat_open||model_.forum_open||
       model_.selected_dialog>=model_.dialogs.size()||
       model_.dialogs[model_.selected_dialog].kind!=DialogKind::Channel||model_.history_loading||model_.messages.empty())return;
    const auto peer=peer_for_dialog(model_.selected_dialog);
    const auto found=sponsored_.channels.find(peer.user_id);
    const auto index=history_index_for_dialog(model_.selected_dialog);
    if(found==sponsored_.channels.end()||!found->second.loaded||index>=histories_.size()||
       index>=history_loaded_.size()||!history_loaded_[index]||
       platform::monotonic_time_microseconds()-found->second.fetched_at>=kCacheUs)return;
    std::int32_t last=0;
    for(const auto& message:histories_[index])last=std::max(last,message.id);
    if(last<latest_known_message_id(index))return;
    for(auto& ad:found->second.ads){
        while(std::any_of(model_.messages.begin(),model_.messages.end(),[&](const Message& m){return m.id==ad.ui_id;}))
            ad.ui_id=std::numeric_limits<std::int64_t>::min()+static_cast<std::int64_t>(++sponsored_.serial);
        model_.messages.push_back(project_ad(ad));
    }
}
void AppController::dispatch_sponsored(const ui::UiAction& action) {
    if(action.account_id!=session_.user_id||sponsored_.account!=session_.user_id||
       !model_.chat_open||model_.forum_open||action.topic_id!=0||
       model_.selected_dialog>=model_.dialogs.size()||
       action.dialog_id!=model_.dialogs[model_.selected_dialog].id||
       !connection_||connection_->phase()!=mtproto::ConnectionPhase::Open||suspended_||auth_mode_||flood_wait_active())return;
    const auto peer=peer_for_dialog(model_.selected_dialog);
    const auto entry=sponsored_.channels.find(peer.user_id);
    if(entry==sponsored_.channels.end()||!same(entry->second.peer,peer))return;
    const auto now=platform::monotonic_time_microseconds();
    if(!entry->second.loaded||now-entry->second.fetched_at>=kCacheUs)return;
    auto ad=std::find_if(entry->second.ads.begin(),entry->second.ads.end(),[&](const auto& a){return a.data.random_id==action.random_id;});
    if(ad==entry->second.ads.end()||sponsored_.requests.size()>=32)return;
    SponsoredState::Request request;request.channel=peer.user_id;request.random_id=action.random_id;
    request.generation=entry->second.generation;
    request.sent_at=now;request.source_dialog=action.dialog_id;
    std::vector<std::uint8_t> bytes;
    if(action.type==ui::UiActionType::LoadSponsoredMedia){
        if(action.value<0||action.value>1||ad->media_requested[action.value]||
           pending_media_.active||media_request_id_||requested_media_.active||flood_wait_active())return;
        const auto& media=action.value?ad->data.photo:ad->data.media;
        if(!media.thumbnail.empty()||!media.has_file_reference()||media.dc_id<=0)return;
        // Fetch a bounded poster/avatar into RAM; never create a normal
        // history attachment or mark any user message as read.
        const auto thumb=media.thumbnail_type;
        if(thumb.empty())return;
        PendingMedia pending;pending.active=true;pending.silent=true;
        pending.kind=MediaRequestKind::SponsoredThumbnail;pending.peer=peer;pending.media=media;
        pending.sponsored_random_id=action.random_id;pending.sponsored_account=session_.user_id;
        pending.sponsored_photo=action.value==1;pending.sponsored_generation=entry->second.generation;
        const auto request_bytes=media.kind==mtproto::ApiMediaKind::Photo?
            mtproto::make_get_file_for_photo(media,thumb,0,128*1024):
            mtproto::make_get_file_for_document(media,0,128*1024,thumb);
        if(queue_media_request(pending,request_bytes))ad->media_requested[action.value]=true;
        return;
    }else if(action.type==ui::UiActionType::ViewSponsoredMessage){
        if(ad->viewed||ad->view_pending||now<ad->view_retry_at)return;
        request.kind=SponsoredState::Kind::View;bytes=mtproto::make_view_sponsored_message(action.random_id);
    }else if(action.type==ui::UiActionType::ClickSponsoredMessage){
        request.kind=SponsoredState::Kind::Click;bytes=mtproto::make_click_sponsored_message(action.random_id,action.value);
    }else if(action.type==ui::UiActionType::ReportSponsoredMessage){
        if(!ad->data.can_report||model_.sponsored_report.pending)return;
        if(!action.report_option.empty()){
            if(model_.sponsored_report.random_id!=action.random_id||
               std::none_of(model_.sponsored_report.options.begin(),model_.sponsored_report.options.end(),[&](const auto& o){return o.second==action.report_option;}))return;
        }
        request.kind=SponsoredState::Kind::Report;
        bytes=mtproto::make_report_sponsored_message(action.random_id,action.report_option);
    }else if(action.type==ui::UiActionType::OpenSponsoredLink){
        if(!can_open_telegram_link(action.path)||!parse_sponsored_telegram_link(action.path,request.link))return;
        // UI may pass an entity target as well as the main CTA. Only URLs
        // actually carried by this sponsored message can initiate resolving.
        bool allowed=action.path==ad->data.url;
        for(const auto& link:ui::message_links(project_ad(*ad),false))if(link.target==action.path)allowed=true;
        if(!allowed)return;
        request.kind=SponsoredState::Kind::Resolve;
        mtproto::TlWriter w;w.put_u32(0x725afbbc);w.put_u32(0);w.put_string(request.link.username);bytes=w.take();
    }else return;
    std::int64_t id=0;std::string error;
    if(bytes.empty()||!connection_->send_rpc(bytes,id,error))return;
    if(request.kind==SponsoredState::Kind::View)ad->view_pending=true;
    if(request.kind==SponsoredState::Kind::Report){
        model_.sponsored_report.random_id=action.random_id;model_.sponsored_report.pending=true;
        model_.sponsored_report.feedback.clear();++model_.sponsored_report.revision;
    }
    sponsored_.requests.emplace(id,std::move(request));
}
void AppController::complete_sponsored_media(const PendingMedia& pending,
                                            std::vector<std::uint8_t> bytes) {
    if(pending.sponsored_account!=session_.user_id||sponsored_.account!=session_.user_id)return;
    const auto channel=sponsored_.channels.find(pending.peer.user_id);
    if(channel==sponsored_.channels.end()||channel->second.generation!=pending.sponsored_generation||!channel->second.loaded||
       platform::monotonic_time_microseconds()-channel->second.fetched_at>=kCacheUs)return;
    for(auto& ad:channel->second.ads)if(ad.data.random_id==pending.sponsored_random_id){
        auto& media=pending.sponsored_photo?ad.data.photo:ad.data.media;
        if(media.id!=pending.media.id)return;
        ad.media_requested[pending.sponsored_photo?1:0]=false;
        if(bytes.empty()||bytes.size()>=128U*1024U)return;
        media.thumbnail=std::move(bytes);rebuild_model();return;
    }
}
bool AppController::handle_sponsored_event(const mtproto::ConnectionEvent& event) {
    using E=mtproto::ConnectionEventType;using K=SponsoredState::Kind;
    if(event.type==E::Closed||event.type==E::Error){
        sponsored_.requests.clear();
        for(auto& pair:sponsored_.channels){pair.second.pending=false;for(auto& ad:pair.second.ads)ad.view_pending=false;}
        if(model_.sponsored_report.pending){model_.sponsored_report.pending=false;model_.sponsored_report.feedback="Connection lost. Try again.";++model_.sponsored_report.revision;}
        return false;
    }
    if(event.type==E::OutgoingMessageRetried){
        const auto it=sponsored_.requests.find(event.value);
        if(it!=sponsored_.requests.end()){
            auto request=it->second;sponsored_.requests.erase(it);
            sponsored_.requests.emplace(event.replacement_message_id,std::move(request));
        }
        return false;
    }
    if(event.type!=E::RpcResult&&event.type!=E::RpcError)return false;
    const auto pending=sponsored_.requests.find(event.value);
    if(pending==sponsored_.requests.end())return false;
    const auto request=pending->second;sponsored_.requests.erase(pending);
    if(sponsored_.account!=session_.user_id)return true;
    auto entry=sponsored_.channels.find(request.channel);
    if(entry==sponsored_.channels.end()||entry->second.generation!=request.generation)return true;
    auto& channel=entry->second;const auto now=platform::monotonic_time_microseconds();
    std::string error;
    if(request.kind==K::Query){
        channel.pending=false;mtproto::SponsoredResult result;
        if(event.type==E::RpcResult&&mtproto::parse_sponsored_messages(event.body,result,error)){
            channel.ads.clear();channel.loaded=true;channel.fetched_at=now;
            for(auto& m:result.messages){
                SponsoredState::Ad ad;ad.data=std::move(m);
                ad.ui_id=std::numeric_limits<std::int64_t>::min()+static_cast<std::int64_t>(++sponsored_.serial);
                channel.ads.push_back(std::move(ad));
            }
            rebuild_model();
        }else channel.retry_at=now+kRetryUs;
    }else if(request.kind==K::View){
        for(auto& ad:channel.ads)if(ad.data.random_id==request.random_id){
            ad.view_pending=false;ad.view_retry_at=now+kRetryUs;
            std::vector<std::uint8_t> bytes;
            ad.viewed=event.type==E::RpcResult&&mtproto::unwrap_sponsored_rpc_body(event.body,bytes,error)&&
                bytes==std::vector<std::uint8_t>({0xb5,0x75,0x72,0x99});
        }
    }else if(request.kind==K::Report){
        if(model_.sponsored_report.random_id!=request.random_id)return true;
        auto& view=model_.sponsored_report;view.pending=false;view.options.clear();
        mtproto::SponsoredReportResult result;
        if(event.type==E::RpcResult&&mtproto::parse_sponsored_report(event.body,result,error)){
            view.title=result.title;
            for(auto& o:result.options)view.options.emplace_back(std::move(o.text),std::move(o.option));
            if(result.reported||result.hidden){
                view.feedback=result.hidden?"Ads hidden":"Report sent";
                if(result.hidden)for(auto& c:sponsored_.channels)c.second.ads.clear();
                else channel.ads.erase(std::remove_if(channel.ads.begin(),channel.ads.end(),[&](const auto& a){return a.data.random_id==request.random_id;}),channel.ads.end());
                rebuild_model();
            }
        }else view.feedback="Could not send report. Try again.";
        ++view.revision;
    }else if(request.kind==K::Resolve){
        if(!model_.chat_open||model_.selected_dialog>=model_.dialogs.size()||
           model_.dialogs[model_.selected_dialog].id!=request.source_dialog)return true;
        std::vector<std::uint8_t> bytes;
        if(event.type!=E::RpcResult||!mtproto::unwrap_sponsored_rpc_body(event.body,bytes,error)){
            model_.status="Link unavailable";model_.detail="Could not open this Telegram link";return true;
        }
        mtproto::TlReader r(bytes);std::uint32_t ctor=0,peer_ctor=0;std::int64_t peer_id=0;
        std::vector<mtproto::ApiChat> chats;std::vector<mtproto::ApiUser> users;
        if(!r.get_u32(ctor)||ctor!=0x7f077ad9||!r.get_u32(peer_ctor)||!r.get_i64(peer_id)||
           !mtproto::parse_chat_vector(r,chats,error)||!mtproto::parse_user_vector(r,users,error)||r.remaining())return true;
        std::size_t canonical=std::numeric_limits<std::size_t>::max();
        for(const auto& user:users)if(peer_ctor==0x59511722&&user.id==peer_id)canonical=ensure_user_dialog(user,false);
        for(const auto& chat:chats)if((peer_ctor==0xa2a5371e&&chat.peer.type==mtproto::ApiPeerType::Channel)||
            (peer_ctor==0x36c6019a&&chat.peer.type==mtproto::ApiPeerType::Chat))if(chat.peer.id==peer_id)canonical=ensure_chat_dialog(chat,false);
        if(canonical==0||canonical>contacts_.size())return true;
        const auto peer=contacts_[canonical-1].peer;
        mtproto::ApiPeerRef ref;ref.id=peer.user_id;
        ref.type=peer.kind==mtproto::ApiPeerKind::Channel?mtproto::ApiPeerType::Channel:
            peer.kind==mtproto::ApiPeerKind::Chat?mtproto::ApiPeerType::Chat:mtproto::ApiPeerType::User;
        touch_recent(ref);model_.contact_filter.clear();model_.archive_open=false;
        model_.dialog_section=DialogSection::All;reset_message_tools();rebuild_model();
        for(std::size_t i=0;i<model_.dialogs.size();++i)if(same(peer_for_dialog(i),peer)){
            model_.selected_dialog=i;
            ui::UiAction open{ui::UiActionType::OpenDialog};dispatch(open);
            if(request.link.post>0){ui::UiAction jump{ui::UiActionType::JumpToMessage,i,{},request.link.post};jump.account_id=session_.user_id;jump.dialog_id=model_.dialogs[i].id;dispatch(jump);}
            break;
        }
    }
    return true;
}
}  // namespace tg3ds::app
