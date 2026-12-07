#include "tg3ds/app/controller.hpp"
#include "tg3ds/ui/message_tools_view.hpp"
#include <algorithm>
#include <ctime>
#include <limits>

namespace tg3ds::app {
namespace {
bool same_peer(const mtproto::ApiInputPeer& a,const mtproto::ApiInputPeer& b) {
    return a.kind==b.kind && a.user_id==b.user_id;
}
bool message_in_context(const mtproto::ApiMessage& message,
                        const mtproto::ApiInputPeer& peer,
                        std::int64_t account_id, std::int32_t topic_id) {
    const auto type = peer.kind == mtproto::ApiPeerKind::Channel ? mtproto::ApiPeerType::Channel :
        peer.kind == mtproto::ApiPeerKind::Chat ? mtproto::ApiPeerType::Chat : mtproto::ApiPeerType::User;
    const auto id = peer.kind == mtproto::ApiPeerKind::Self ? account_id : peer.user_id;
    return message.id > 0 && message.peer.type == type && message.peer.id == id &&
        (topic_id == 0 || message.topic_id == topic_id ||
         (message.topic_id == 0 &&
          (message.id == topic_id || message.reply_to_message_id == topic_id)));
}
}

const std::vector<mtproto::ApiMessage>* AppController::action_history(std::size_t index) const {
    if(model_.forum_open && index==model_.selected_dialog && active_topic_id_>0) {
        const auto* saved=forum_topic_history(active_forum_peer_,active_topic_id_);
        return saved?&saved->messages:nullptr;
    }
    const auto canonical=history_index_for_dialog(index);
    return canonical<histories_.size()?&histories_[canonical]:nullptr;
}

bool AppController::message_tool_context_matches(const MessageToolRequest& request) const {
    return request.account_id==session_.user_id && session_.user_id>0 && model_.chat_open &&
        request.connection_generation == connection_generation_ &&
        request.topic_id==active_topic_id_ && same_peer(request.peer,
            model_.forum_open?active_forum_peer_:peer_for_dialog(model_.selected_dialog));
}
void AppController::reset_message_tools() {
    model_.peer_profile={};++model_.peer_profile_serial;
    message_tool_={};
    model_.message_search_loading=false;
    model_.message_tool_pending=false;
    model_.message_search_results.clear();
    model_.message_search_query.clear();
    model_.message_search_filter=MessageSearchFilter::Text;
    model_.message_search_more=false;
    model_.message_search_error.clear();
    model_.message_tool_feedback.clear();
}
bool AppController::send_message_tool(MessageToolRequest request,std::vector<std::uint8_t> bytes) {
    if(bytes.empty() || !connection_ || connection_->phase()!=mtproto::ConnectionPhase::Open ||
        model_.cached_read_only || model_.phase==AppPhase::SessionRevoked ||
        logout_request_id_!=0 || auth_mode_ || flood_wait_active()) {
        model_.message_tool_feedback="Reconnect and try again";
        model_.message_search_error=model_.message_tool_feedback;
        model_.message_search_loading=false;
        ++model_.message_tool_feedback_serial;
        return false;
    }
    if(!api_initialized_) bytes=mtproto::make_initial_api_query(session_.api_id,bytes);
    std::string error;
    if(!connection_->send_rpc(bytes,request.request_id,error)) {
        model_.message_tool_feedback="Could not send request. Try again";
        model_.message_search_error=model_.message_tool_feedback;
        model_.message_search_loading=false;
        ++model_.message_tool_feedback_serial;
        return false;
    }
    api_initialized_=true;
    request.connection_generation = connection_generation_;
    model_.peer_profile.loading=request.kind==MessageToolKind::Profile;
    message_tool_=std::move(request);
    model_.message_tool_pending=message_tool_.kind!=MessageToolKind::Search;
    if(model_.message_tool_pending) model_.message_search_loading=false;
    return true;
}

void AppController::dispatch_message_tool(const ui::UiAction& action) {
    if(!history_action_matches(action)) return;
    if(action.type==ui::UiActionType::ClearPeerProfile) {
        if(message_tool_.kind==MessageToolKind::Profile){message_tool_={};model_.message_tool_pending=false;}
        model_.peer_profile={};++model_.peer_profile_serial;return;
    }
    if(action.type==ui::UiActionType::ClearMessageSearch) {
        if(message_tool_.kind==MessageToolKind::Search) message_tool_={};
        model_.message_search_query.clear();model_.message_search_results.clear();
        model_.message_search_filter=MessageSearchFilter::Text;
        model_.message_search_loading=false;model_.message_search_more=false;
        model_.message_search_error.clear();return;
    }
    if(message_tool_.request_id && message_tool_.kind!=MessageToolKind::Search&&message_tool_.kind!=MessageToolKind::Profile) {
        model_.message_tool_feedback="Wait for the current action";
        if(action.type==ui::UiActionType::LoadPeerProfile){model_.peer_profile.loading=false;model_.peer_profile.error="Wait for the current action, then Y to retry";++model_.peer_profile_serial;}
        ++model_.message_tool_feedback_serial;
        return;
    }
    MessageToolRequest request;
    request.account_id=session_.user_id;
    request.peer=model_.forum_open?active_forum_peer_:peer_for_dialog(model_.selected_dialog);
    request.topic_id=active_topic_id_;
    request.message_id=action.value;
    if(action.type==ui::UiActionType::LoadPeerProfile) {
        request.kind=MessageToolKind::Profile;
        const auto& dialog=model_.dialogs[model_.selected_dialog];
        if(model_.peer_profile.dialog_id!=dialog.id){model_.peer_profile={};model_.peer_profile.dialog_id=dialog.id;}
        if(model_.peer_profile.title.empty())model_.peer_profile.title=dialog.title;
        model_.peer_profile.error.clear();model_.peer_profile.loading=true;++model_.peer_profile_serial;
        auto bytes=mtproto::make_get_peer_profile(request.peer);
        if(bytes.empty()){model_.peer_profile.loading=false;model_.peer_profile.error="Profile access details unavailable. Refresh chats";return;}
        if(!send_message_tool(std::move(request),std::move(bytes))){model_.peer_profile.loading=false;model_.peer_profile.error=model_.message_tool_feedback;++model_.peer_profile_serial;}
        return;
    }
    if(action.type==ui::UiActionType::SearchMessages || action.type==ui::UiActionType::LoadMoreMessageSearch) {
        request.kind=MessageToolKind::Search;
        request.append=action.type==ui::UiActionType::LoadMoreMessageSearch;
        if(request.append && (model_.message_search_loading || !model_.message_search_more)) return;
        request.query=request.append?model_.message_search_query:action.draft;
        request.filter=request.append?model_.message_search_filter:action.search_filter;
        if(static_cast<unsigned>(request.filter)>static_cast<unsigned>(MessageSearchFilter::Voice)) return;
        if((request.query.empty() && request.filter==MessageSearchFilter::Text) || request.query.size()>256) {
            model_.message_search_loading=false;
            model_.message_search_error="Search text must be 1 to 256 bytes";
            return;
        }
        std::int32_t offset=0;
        if(request.append && !model_.message_search_results.empty())
            offset=static_cast<std::int32_t>(model_.message_search_results.back().id);
        else model_.message_search_results.clear();
        model_.message_search_query=request.query;
        model_.message_search_filter=request.filter;
        request.offset_id=offset;
        model_.message_search_error.clear();model_.message_search_loading=true;
        auto bytes=mtproto::make_search_messages(request.peer,request.query,20,offset,request.topic_id,request.filter);
        (void)send_message_tool(std::move(request),std::move(bytes));return;
    }
    const auto* history=action_history(model_.selected_dialog);
    if(action.type==ui::UiActionType::JumpToMessage) {
        if(action.value<=0) return;
        if(history && std::any_of(history->begin(),history->end(),[&](const auto& m){return m.id==action.value;})) {
            model_.history_focus_message_id=action.value;
            ++model_.history_navigation_serial;
            history_view_peer_=request.peer;history_view_topic_id_=request.topic_id;
            history_view_anchor_id_=action.value;return;
        }
        request.kind=MessageToolKind::Jump;
        auto bytes=mtproto::make_get_history_around_message(request.peer,action.value,30,request.topic_id);
        model_.message_tool_feedback="Loading the original message";
        (void)send_message_tool(std::move(request),std::move(bytes));return;
    }
    if(!history) return;
    const auto found=std::find_if(history->begin(),history->end(),[&](const auto& m){return m.id==action.value;});
    if(found==history->end()) return;
    std::vector<std::uint8_t> bytes;
    if(action.type==ui::UiActionType::VoteInPoll) {
        const auto& poll=found->poll;
        if(!poll.id || poll.closed || poll.truncated || action.choices.empty() ||
            (!poll.multiple_choice && action.choices.size()!=1)) return;
        const bool voted=std::any_of(poll.options.begin(),poll.options.end(),[](const auto& o){return o.chosen;});
        if(voted && (poll.quiz || poll.revoting_disabled)) {
            model_.message_tool_feedback="This vote cannot be changed";return;
        }
        std::vector<std::vector<std::uint8_t>> options;
        for(const auto index:action.choices) {
            if(index>=poll.options.size()) return;
            const auto& option=poll.options[index].option;
            if(std::find(options.begin(),options.end(),option)!=options.end()) return;
            options.push_back(option);
        }
        request.kind=MessageToolKind::Vote;
        bytes=mtproto::make_send_vote(request.peer,action.value,options);
    } else if(action.type==ui::UiActionType::ActivateBotButton) {
        std::vector<const BotButton*> buttons;
        for(const auto& row:found->reply_markup.rows) for(const auto& button:row.buttons) buttons.push_back(&button);
        if(action.choices.size()!=1 || action.choices[0]>=buttons.size()) return;
        const auto& button=*buttons[action.choices[0]];
        if(button.kind==BotButtonKind::Text) {
            const auto committed=model_.durable_submission_serial;
            (void)send_message_to_selected(button.text,{},request.message_id,request.topic_id);
            if(model_.durable_submission_serial==committed)
                model_.message_tool_feedback="Could not queue this bot reply";
            else model_.message_tool_feedback="Bot reply queued";
            ++model_.message_tool_feedback_serial;
            return;
        }
        if(button.kind!=BotButtonKind::Callback || button.requires_password) {
            model_.message_tool_feedback="Open this action in Telegram on your phone";return;
        }
        request.kind=MessageToolKind::Callback;
        bytes=mtproto::make_get_bot_callback_answer(request.peer,action.value,button.data);
    }
    if(!bytes.empty()) {
        model_.message_tool_feedback="Waiting for Telegram";
        (void)send_message_tool(std::move(request),std::move(bytes));
    }
}

Message AppController::project_message_tool(const mtproto::ApiMessage& source) const {
    Message message{source.id,source.outgoing?"You":source.sender_title,source.text,{},source.outgoing};
    const std::time_t stamp=source.timestamp;
    char date[32]{};std::tm time{};
    if(stamp>0) {
        if(const auto* local=std::localtime(&stamp)) time=*local;
        std::strftime(date,sizeof(date),"%d %b %Y %H:%M",&time);
    }
    message.time=date;message.timestamp=source.timestamp;
    message.ttl_period=source.ttl_period;
    message.edited=source.edited;message.service=source.service;
    message.no_forwards=source.no_forwards;message.forwarded=source.forwarded;
    message.reply_to_message_id=source.reply_to_message_id;
    message.attachment=source.media;
    message.media.file_name=source.media_info.file_name;
    message.media.spoiler=source.media_info.spoiler;
    message.media.ttl_seconds=source.media_info.ttl_seconds;
    message.poll=source.poll;message.contact=source.contact;
    message.location=source.location;message.reply_markup=source.reply_markup;
    const auto payload=ui::message_payload_text(message);
    if(!payload.empty()) message.text+=(message.text.empty()?"":"\n")+payload;
    for(const auto& e:source.entities) message.entities.push_back({static_cast<MessageEntityKind>(e.kind),
        e.offset,e.length,e.data,e.related_id,e.collapsed});
    return message;
}

void AppController::finish_message_tool(const std::vector<std::uint8_t>& body) {
    const auto request=message_tool_;
    message_tool_={};model_.message_tool_pending=false;
    if(!message_tool_context_matches(request)) {model_.message_search_loading=false;model_.peer_profile.loading=false;++model_.peer_profile_serial;return;}
    std::string error;
    if(request.kind==MessageToolKind::Profile) {
        model_.peer_profile.loading=false;++model_.peer_profile_serial;
        mtproto::ApiPeerProfile info;
        const auto expected_type=request.peer.kind==mtproto::ApiPeerKind::Channel?mtproto::ApiPeerType::Channel:request.peer.kind==mtproto::ApiPeerKind::Chat?mtproto::ApiPeerType::Chat:mtproto::ApiPeerType::User;
        const auto expected_id=request.peer.kind==mtproto::ApiPeerKind::Self?request.account_id:request.peer.user_id;
        if(!mtproto::parse_peer_profile(body,info,error)||info.peer.type!=expected_type||info.peer.id!=expected_id){model_.peer_profile.error="Could not read this profile. Try again";return;}
        PeerProfileInfo profile;profile.dialog_id=model_.dialogs[model_.selected_dialog].id;
        profile.loaded=true;profile.title=info.title.empty()?model_.dialogs[model_.selected_dialog].title:info.title;
        profile.kind=info.peer.type==mtproto::ApiPeerType::User?(info.bot?"Bot":"Personal profile"):(info.broadcast?"Channel":"Group");
        profile.username=info.username;profile.phone=info.phone;profile.about=info.about;
        profile.members_count=info.members_count;profile.admins_count=info.admins_count;profile.online_count=info.online_count;profile.common_chats_count=info.common_chats_count;
        profile.blocked=info.blocked;profile.members_hidden=info.members_hidden;
        if(info.status==1)profile.status=info.status_time>std::time(nullptr)?"Online at last refresh":"Last seen recently";
        else if(info.status==2&&info.status_time>0){const std::time_t stamp=info.status_time;char value[40]{};if(const auto* time=std::localtime(&stamp)){std::strftime(value,sizeof(value),"Last seen %d %b %Y %H:%M",time);profile.status=value;}}
        else if(info.status==3)profile.status="Last seen recently";
        else if(info.status==4)profile.status="Last seen within a week";
        else if(info.status==5)profile.status="Last seen within a month";
        for(const auto& member:info.members)profile.members.push_back((member.name.empty()?"User "+std::to_string(member.id):member.name)+(member.role.empty()?"":" · "+member.role));
        model_.peer_profile=std::move(profile);return;
    }
    if(request.kind==MessageToolKind::Callback) {
        mtproto::BotCallbackAnswer answer;
        if(!mtproto::parse_bot_callback_answer(body,answer,error)) {
            model_.message_tool_feedback="Could not read the bot response";
        } else {
            model_.message_tool_feedback=answer.message.empty()?"Bot action completed":answer.message;
            if(answer.has_url) model_.message_tool_feedback+="\n"+answer.url;
        }
        ++model_.message_tool_feedback_serial;return;
    }
    if(request.kind==MessageToolKind::Vote) {
        mtproto::UpdatesResult updates;
        const bool parsed=mtproto::parse_updates(body,updates,error);
        if(parsed) (void)apply_updates(updates);
        MessageToolRequest refresh=request;refresh.kind=MessageToolKind::Refresh;
        auto bytes=mtproto::make_get_messages(request.peer,{request.message_id});
        model_.message_tool_feedback=parsed?"Updating poll results":"Checking whether Telegram accepted the vote";
        (void)send_message_tool(std::move(refresh),std::move(bytes));return;
    }
    mtproto::HistoryResult result;
    if(!mtproto::parse_history_result(body,result,error) || result.requires_single_record) {
        model_.message_search_loading=false;
        model_.message_search_error="Could not read these messages. Try again";
        model_.message_tool_feedback=model_.message_search_error;return;
    }
    if(request.kind==MessageToolKind::Search) {
        if(request.query!=model_.message_search_query || request.filter!=model_.message_search_filter) return;
        model_.message_search_loading=false;
        if(!request.append) model_.message_search_results.clear();
        std::size_t appended=0;
        std::sort(result.messages.begin(),result.messages.end(),[](const auto& a,const auto& b){return a.id>b.id;});
        for(const auto& message:result.messages) {
            if(message_expired(message)) continue;
            if(!message_in_context(message,request.peer,request.account_id,request.topic_id) ||
                (request.offset_id>0 && message.id>=request.offset_id) ||
                std::any_of(model_.message_search_results.begin(),model_.message_search_results.end(),
                [&](const auto& known){return known.id==message.id;})) continue;
            model_.message_search_results.push_back(project_message_tool(message));++appended;
        }
        // A bounded search page remains navigable: discard oldest displayed
        // pages only after the user explicitly asks for the next page.
        if(model_.message_search_results.size()>100) model_.message_search_results.erase(
            model_.message_search_results.begin(),model_.message_search_results.end()-100);
        model_.message_search_more=result.messages.size()>=20 && appended>0;
        return;
    }
    if(request.kind==MessageToolKind::Refresh) {
        if(request.changes.invalidated) {
            model_.message_tool_feedback="Poll changed while loading. Try again";
            ++model_.message_tool_feedback_serial;
            return;
        }
        bool refreshed=false;
        for(auto message:result.messages) if(message.id==request.message_id &&
            message_in_context(message,request.peer,request.account_id,request.topic_id)) {
            bool deleted=false;
            for(const auto& change:request.changes.mutations) if(change.message.id==message.id) {
                if(change.deleted) deleted=true;
                else if(!deleted) message=change.message;
            }
            if(deleted) continue;
            refreshed=apply_edited_message(message,false)||refreshed;
        }
        rebuild_model();std::string save_error;(void)save_dialog_cache(save_error);
        model_.message_tool_feedback=refreshed?"Poll updated":"Poll is no longer available";
        ++model_.message_tool_feedback_serial;return;
    }
    if(request.kind!=MessageToolKind::Jump) return;
    if(request.changes.invalidated) {model_.message_tool_feedback="History changed. Try the jump again";return;}
    std::vector<mtproto::ApiMessage> window=std::move(result.messages);
    window.erase(std::remove_if(window.begin(),window.end(),[&](const auto& message){
        return !message_in_context(message,request.peer,request.account_id,request.topic_id);
    }),window.end());
    std::sort(window.begin(),window.end(),[](const auto& a,const auto& b){return a.id<b.id;});
    window.erase(std::unique(window.begin(),window.end(),[](const auto& a,const auto& b){return a.id==b.id;}),window.end());
    const auto min=window.empty()?0:window.front().id,max=window.empty()?0:window.back().id;
    for(const auto& change:request.changes.mutations) {
        const auto id=change.message.id;
        auto position=std::lower_bound(window.begin(),window.end(),id,[](const auto& m,int value){return m.id<value;});
        if(position!=window.end() && position->id==id) {
            if(change.deleted) window.erase(position); else *position=change.message;
        } else if(!change.deleted && !change.edited && id>=min && id<=max) window.insert(position,change.message);
    }
    if(std::none_of(window.begin(),window.end(),[&](const auto& message){return message.id==request.message_id;})) {
        model_.message_tool_feedback="Original message is unavailable or deleted";return;
    }
    // Replace with one contiguous server window. Never join two separated
    // ranges and pretend the messages between them were loaded.
    invalidate_history_load();topic_history_request_id_=0;topic_history_loading_=false;
    if(request.topic_id>0) {
        auto* saved=forum_topic_history(request.peer,request.topic_id,true);
        if(!saved) return;
        for(auto& message:window) if(message.topic_id==0) message.topic_id=request.topic_id;
        saved->messages=std::move(window);saved->complete=false;saved->loaded=true;
    } else {
        const auto index=history_index_for_dialog(model_.selected_dialog);
        if(index>=histories_.size()) return;
        histories_[index]=std::move(window);history_loaded_[index]=true;history_complete_[index]=false;
    }
    history_view_peer_=request.peer;history_view_topic_id_=request.topic_id;
    history_view_anchor_id_=request.message_id;
    rebuild_model();
    model_.history_focus_message_id=request.message_id;++model_.history_navigation_serial;
    model_.message_tool_feedback.clear();
    std::string save_error;(void)save_dialog_cache(save_error);
}

bool AppController::handle_message_tool_event(const mtproto::ConnectionEvent& event) {
    using Type=mtproto::ConnectionEventType;
    if(event.type==Type::Closed || event.type==Type::Error) {
        if(message_tool_.request_id) {
            if(message_tool_.kind==MessageToolKind::Profile){model_.peer_profile.loading=false;model_.peer_profile.error="Connection interrupted. Y: retry";++model_.peer_profile_serial;}
            message_tool_={};model_.message_tool_pending=false;model_.message_search_loading=false;
            model_.message_tool_feedback="Connection interrupted. Try again";
            model_.message_search_error=model_.message_tool_feedback;
        }
        return false;
    }
    if(!message_tool_.request_id || event.value!=message_tool_.request_id) return false;
    if(event.type==Type::OutgoingMessageRetried) {message_tool_.request_id=event.replacement_message_id;return true;}
    if(event.type==Type::RpcResult) {finish_message_tool(event.body);return true;}
    if(event.type==Type::RpcError) {
        if(message_tool_.kind==MessageToolKind::Profile){model_.peer_profile.loading=false;model_.peer_profile.error="Profile unavailable: "+event.detail;++model_.peer_profile_serial;}
        message_tool_={};model_.message_search_loading=false;model_.message_tool_pending=false;
        model_.message_tool_feedback="Telegram could not complete this action: "+event.detail;
        model_.message_search_error=model_.message_tool_feedback;++model_.message_tool_feedback_serial;
        // The common controller handler must still process FLOOD_WAIT and
        // revoked-session errors, even when this request owned the UI error.
        return false;
    }
    return false;
}
} // namespace tg3ds::app
