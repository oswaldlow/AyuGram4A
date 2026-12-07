#include "tg3ds/app/controller.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include "tg3ds/mtproto/tl.hpp"
#include <algorithm>
#include <limits>

namespace tg3ds::app {
namespace {
std::int64_t id_for(const mtproto::ApiPeerRef& p) {
    if(p.id<=0 || p.id>(std::numeric_limits<std::int64_t>::max()-1)/2)return 0;
    if(p.type==mtproto::ApiPeerType::User)return p.id;
    if(p.type==mtproto::ApiPeerType::Chat)return -p.id*2;
    if(p.type==mtproto::ApiPeerType::Channel)return -(p.id*2+1);
    return 0;
}
std::string entity_text(const std::string& text,int start,int length) {
    if(start<0||length<=0||start>std::numeric_limits<int>::max()-length)return {};
    int units=0;std::size_t begin=std::string::npos;
    for(std::size_t i=0;i<=text.size();) {
        if(units==start)begin=i;
        if(units==start+length)return begin==std::string::npos?std::string{}:text.substr(begin,i-begin);
        if(i==text.size())break;
        const auto cp=ui::utf8_decode(text,i);if(!cp.valid||!cp.width)return {};
        units+=cp.value>0xffff?2:1;i+=cp.width;
    }
    return {};
}
CloudDraftValue from_api(const mtproto::ApiDraft& d) {
    CloudDraftValue v;v.supported=d.supported && !d.no_webpage;v.no_webpage=d.no_webpage;
    v.state.text=d.text;v.state.reply_to_message_id=d.reply_to_message_id;
    for(const auto& e:d.entities) {
        if(e.kind==mtproto::ApiTextEntityKind::MentionName){v.supported=false;continue;}
        v.state.entities.push_back({e.offset,e.length,e.related_id,
            e.kind==mtproto::ApiTextEntityKind::CustomEmoji ? entity_text(d.text,e.offset,e.length) : e.data,
            static_cast<MessageEntityKind>(e.kind),e.collapsed});
    }
    v.state.cursor=ui::utf8_codepoint_count(v.state.text);
    if(!ui::DraftEditor::valid_state(v.state)) {
        v.supported=false;v.state.entities.clear();v.state.reply_to_message_id=0;
        // Bounded preview only; the original unsupported draft stays remote.
        if(!ui::DraftEditor::valid_state(v.state))v.state={};
    }
    return v;
}
mtproto::ApiDraft to_api(const CloudDraftValue& v) {
    mtproto::ApiDraft d;d.supported=v.supported;d.no_webpage=v.no_webpage;
    d.text=v.state.text;d.reply_to_message_id=v.state.reply_to_message_id;
    for(const auto& e:v.state.entities) {
        mtproto::ApiTextEntity a;a.kind=static_cast<mtproto::ApiTextEntityKind>(e.kind);a.collapsed=e.collapsed;
        a.offset=e.offset;a.length=e.length;a.related_id=e.document_id;a.data=e.alt;d.entities.push_back(a);
    }
    return d;
}
bool same_stored_value(const CloudDraftValue& a, const CloudDraftValue& b) {
    return same_draft(a,b) && a.state.cursor==b.state.cursor && a.state.layout==b.state.layout;
}
bool same_stored_record(const CloudDraftRecord& a, const CloudDraftRecord& b) {
    return a.dialog_id==b.dialog_id && a.topic_id==b.topic_id &&
        a.registered==b.registered && a.known==b.known && a.dirty==b.dirty &&
        a.conflict==b.conflict && same_stored_value(a.local,b.local) &&
        same_stored_value(a.base,b.base) && same_stored_value(a.remote,b.remote);
}
enum class DraftApplied { Ignored, Unchanged, Changed };
DraftApplied apply_draft(std::vector<CloudDraftRecord>& records, const mtproto::ApiUpdate& u) {
    if(u.topic_id<0 || u.draft.separate_scope)return DraftApplied::Ignored;
    const auto id=id_for(u.peer);if(!id)return DraftApplied::Ignored;
    auto it=std::find_if(records.begin(),records.end(),[&](const auto& r){return r.dialog_id==id&&r.topic_id==u.topic_id;});
    const bool added=it==records.end();
    if(added) {
        if(records.size()>=256)return DraftApplied::Ignored;
        CloudDraftRecord r;r.dialog_id=id;r.topic_id=u.topic_id;records.push_back(r);it=records.end()-1;
    }
    const auto before=*it;
    // Keep revision/causal bookkeeping even for identical pushes. A server
    // observation racing a save ACK or getAllDrafts still has its identity.
    receive_draft(*it,from_api(u.draft));
    return added || !same_stored_record(before,*it) ? DraftApplied::Changed : DraftApplied::Unchanged;
}
}
void AppController::reconcile_cloud_context() {
    if(cloud_account_!=session_.user_id) {
        cloud_account_=session_.user_id;model_.cloud_drafts.clear();cloud_request_=0;
        CloudDraftLoadStatus load_status = CloudDraftLoadStatus::Missing;
        cloud_storage_ok_=cloud_account_==0||load_cloud_drafts(state_path_+".draft-sync",cloud_account_,model_.cloud_drafts,&load_status);
        // The codec keeps account isolation; the controller may start a fresh
        // cloud preflight for a new login without overwriting the old file.
        // Only an actual save for this account will rotate that generation.
        if (load_status == CloudDraftLoadStatus::ForeignAccount) cloud_storage_ok_ = true;
        model_.cloud_draft_status=cloud_storage_ok_?"":"Draft sync storage unavailable";
        cloud_due_us_=0;++model_.cloud_draft_serial;
    }
    if(cloud_generation_!=connection_generation_) {
        cloud_generation_=connection_generation_;cloud_request_=0;cloud_due_us_=0;
    }
}
bool AppController::persist_cloud_drafts() {
    cloud_storage_ok_=save_cloud_drafts(state_path_+".draft-sync",cloud_account_,model_.cloud_drafts);
    if(!cloud_storage_ok_)model_.cloud_draft_status="Draft kept locally; SD sync save failed";
    ++model_.cloud_draft_serial;return cloud_storage_ok_;
}
void AppController::dispatch_cloud_draft(const ui::UiAction& a) {
    reconcile_cloud_context();
    if(a.account_id==0||a.account_id!=cloud_account_||a.dialog_id==0||a.topic_id<0)return;
    // A UI action must bind an actual account/peer/topic, never an index or hashed draft key.
    const auto visible=std::find_if(model_.dialogs.begin(),model_.dialogs.end(),[&](const auto& d){return d.id==a.dialog_id&&d.kind!=DialogKind::Folder;});
    if(visible==model_.dialogs.end() && std::none_of(model_.cloud_drafts.begin(),model_.cloud_drafts.end(),[&](const auto& r){return r.dialog_id==a.dialog_id&&r.topic_id==a.topic_id;}))return;
    auto& records=model_.cloud_drafts;
    auto it=std::find_if(records.begin(),records.end(),[&](const auto& r){return r.dialog_id==a.dialog_id&&r.topic_id==a.topic_id;});
    if(it==records.end()) {
        if(records.size()>=256){model_.cloud_draft_status="Draft sync limit reached; kept locally";return;}
        CloudDraftRecord r;r.dialog_id=a.dialog_id;r.topic_id=a.topic_id;records.push_back(r);it=records.end()-1;
    }
    auto& r=*it;
    const auto before=r;
    if(a.type==ui::UiActionType::ResolveDraft) {
        if(a.draft_revision!=r.revision||!r.remote.supported)return;
        if(a.value==1)r.local=r.remote;
        r.base=r.remote;r.conflict=false;reconcile_draft(r);++r.revision;
    } else {
        CloudDraftValue local=r.local;
        if(!local.supported)local.no_webpage=false; // Separate local text must not inherit unsupported options.
        local.supported=true;
        local.state.text=a.draft;local.state.entities=a.entities;
        local.state.reply_to_message_id=a.reply_to_message_id;
        local.state.cursor=ui::utf8_codepoint_count(a.draft);
        if(!ui::DraftEditor::valid_state(local.state))return;
        if(a.type==ui::UiActionType::BeginDraft && a.value==1 && !r.registered) r.base={};
        if(a.type==ui::UiActionType::BeginDraft && a.value==2) {r.base={};r.base.supported=false;}
        r.registered=true;
        r.editing=a.type!=ui::UiActionType::EndDraft;
        r.local=std::move(local);r.dirty=!same_draft(r.local,r.base);
        reconcile_draft(r);++r.revision;
    }
    const bool unchanged=same_stored_record(before,r) && cloud_storage_ok_;
    if(unchanged)++model_.cloud_draft_serial; // Editing/revision are runtime-only.
    if(unchanged || persist_cloud_drafts())model_.cloud_draft_status=r.conflict?"Draft differs on another device":r.dirty?"Draft waiting to sync":"Draft saved";
    cloud_due_us_=platform::monotonic_time_microseconds()+1000000;
}
void AppController::apply_cloud_draft(const mtproto::ApiUpdate& u) {
    reconcile_cloud_context();if(cloud_account_==0)return;
    const auto result=apply_draft(model_.cloud_drafts,u);
    if(result==DraftApplied::Ignored)return;
    ++cloud_live_serial_;
    if(result==DraftApplied::Changed || !cloud_storage_ok_)(void)persist_cloud_drafts();
    else ++model_.cloud_draft_serial;
}
void AppController::pump_cloud_drafts() {
    reconcile_cloud_context();const auto now=static_cast<std::uint64_t>(platform::monotonic_time_microseconds());
    if(cloud_account_ && !cloud_storage_ok_ && !model_.cloud_drafts.empty() && now>=cloud_due_us_) {
        if(!persist_cloud_drafts()){cloud_due_us_=now+30000000;return;}
    }
    if(!cloud_account_||cloud_request_||now<cloud_due_us_||!cloud_storage_ok_||!connection_||
       connection_->phase()!=mtproto::ConnectionPhase::Open||!api_initialized_||auth_mode_||
       model_.cached_read_only||logout_request_id_||flood_wait_active()||model_.phase!=AppPhase::Ready)return;
    cloud_saving_=false;cloud_fetch_serial_=cloud_live_serial_;
    std::string error;
    if(!connection_->send_rpc(mtproto::make_get_all_drafts(),cloud_request_,error))cloud_request_=0;
    cloud_due_us_=now+30000000;
}
bool AppController::handle_cloud_draft_event(const mtproto::ConnectionEvent& event) {
    using T=mtproto::ConnectionEventType;
    reconcile_cloud_context();
    if(event.type==T::Closed||event.type==T::Error){cloud_request_=0;cloud_due_us_=0;return false;}
    if(!cloud_request_||event.value!=cloud_request_)return false;
    if(event.type==T::OutgoingMessageRetried){cloud_request_=event.replacement_message_id;return true;}
    if(event.type==T::RpcError){cloud_request_=0;model_.cloud_draft_status="Draft kept locally; sync will retry";return false;}
    if(event.type!=T::RpcResult)return false;
    cloud_request_=0;
    if(cloud_saving_) {
        mtproto::TlReader rd(event.body);std::uint32_t result=0;
        if(!rd.get_u32(result)||result!=0x997275b5U||rd.remaining()!=0){model_.cloud_draft_status="Draft kept locally; sync will retry";return true;}
        if(cloud_save_index_<model_.cloud_drafts.size()) {
            auto& r=model_.cloud_drafts[cloud_save_index_];
            const auto before=r;
            // A newer push/editor change is not acknowledged by this earlier save.
            if(r.revision==cloud_save_revision_)r.remote=cloud_submitted_;
            r.base=cloud_submitted_;reconcile_draft(r);++r.revision;
            const bool unchanged=same_stored_record(before,r) && cloud_storage_ok_;
            if(unchanged)++model_.cloud_draft_serial;
            if(unchanged || persist_cloud_drafts())model_.cloud_draft_status=r.conflict?"Draft differs on another device":"Draft synced";
        }
        cloud_due_us_=platform::monotonic_time_microseconds()+1000000;return true;
    }
    mtproto::UpdatesResult updates;std::string error;
    if(!mtproto::parse_updates(event.body,updates,error)||updates.too_long||updates.has_unhandled||updates.updates.size()>256)return true;
    // Do not let a travelling snapshot roll back newer pushes.
    if(cloud_fetch_serial_!=cloud_live_serial_){cloud_due_us_=0;return true;}
    if(std::any_of(updates.updates.begin(),updates.updates.end(),[](const auto& u){return u.kind!=mtproto::ApiUpdateKind::Draft;}))return true;
    std::size_t added=0;
    for(const auto& u:updates.updates)if(!u.draft.separate_scope&&id_for(u.peer)&&
        std::none_of(model_.cloud_drafts.begin(),model_.cloud_drafts.end(),[&](const auto& r){return r.dialog_id==id_for(u.peer)&&r.topic_id==u.topic_id;}))++added;
    if(model_.cloud_drafts.size()+added>256){model_.cloud_draft_status="Too many cloud drafts; local copies kept";return true;}
    for(const auto& u:updates.users)(void)ensure_user_dialog(u);
    for(const auto& c:updates.chats)(void)ensure_chat_dialog(c);
    bool changed=false;
    for(const auto& u:updates.updates)if(u.kind==mtproto::ApiUpdateKind::Draft) {
        const auto result=apply_draft(model_.cloud_drafts,u);
        if(result!=DraftApplied::Ignored)++cloud_live_serial_;
        changed=changed || result==DraftApplied::Changed;
    }
    for(auto& r:model_.cloud_drafts) {
        const bool present=std::any_of(updates.updates.begin(),updates.updates.end(),[&](const auto& u){return u.kind==mtproto::ApiUpdateKind::Draft&&!u.draft.separate_scope&&id_for(u.peer)==r.dialog_id&&u.topic_id==r.topic_id;});
        if(!present) {
            const auto before=r;receive_draft(r,{});
            changed=changed || !same_stored_record(before,r);
        }
    }
    // One durable generation for the complete snapshot, before any outgoing
    // saveDraft. Failed checkpoints must retry even if the next reply is equal.
    if(changed || !cloud_storage_ok_) {
        if(!persist_cloud_drafts())return true;
    } else ++model_.cloud_draft_serial;
    for(std::size_t i=0;i<model_.cloud_drafts.size();++i) {
        auto& r=model_.cloud_drafts[i];
        if(!r.known||!r.dirty||r.conflict||r.editing||!r.remote.supported)continue;
        mtproto::ApiInputPeer peer;bool found=false;
        if(r.dialog_id==session_.user_id){peer.kind=mtproto::ApiPeerKind::Self;found=true;}
        for(const auto& c:contacts_)if(id_for(peer_ref_for(c.peer))==r.dialog_id){peer=c.peer;found=true;break;}
        if(!found)continue;
        const auto bytes=mtproto::make_save_draft(peer,to_api(r.local),r.topic_id);if(bytes.empty())continue;
        cloud_saving_=true;cloud_save_index_=i;cloud_save_revision_=r.revision;cloud_submitted_=r.local;
        if(!connection_->send_rpc(bytes,cloud_request_,error))cloud_request_=0;
        break; // One write per fresh snapshot. Pending records remain durable.
    }
    return true;
}
} // namespace tg3ds::app
