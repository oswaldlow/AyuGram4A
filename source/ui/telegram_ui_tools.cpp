#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/platform/native_keyboard.hpp"
#include "tg3ds/ui/editor_view.hpp"
#include "tg3ds/ui/message_tools_view.hpp"
#include "tg3ds/ui/unicode.hpp"
#include <algorithm>

namespace tg3ds::ui {
void TelegramUi::open_message_search(bool edit_query) {
    pending_media_open_id_=0;close_message_actions();message_search_open_=true;
    if(!edit_query)return;
    DraftState draft;draft.text=model_.message_search_query;
    draft.cursor=utf8_codepoint_count(draft.text);
    editor_.open(draft);editor_mode_=EditorMode::MessageSearch;
    native_keyboard_requested_=platform::native_keyboard_enabled()&&!native_keyboard_failed_;
}
void TelegramUi::submit_message_search() {
    UiAction action{UiActionType::SearchMessages,model_.selected_dialog,editor_.text()};
    action.dialog_id=selected_dialog_id();action.topic_id=model_.active_topic_id;
    action.search_filter=model_.message_search_filter;
    message_search_choice_=0;
    editor_.close();editor_mode_=EditorMode::None;
    queue(std::move(action));
}
void TelegramUi::handle_message_search_input(u32 down,u32 held,const touchPosition& touch) {
    if(editor_mode_==EditorMode::MessageSearch) {
        if(down&KEY_B){editor_.close();editor_mode_=EditorMode::None;return;}
        if(down&KEY_Y){submit_message_search();return;}
        if(down&KEY_X){editor_.cycle_layout();return;}
        if(platform::native_keyboard_enabled()&&!native_keyboard_failed_) {
            if(down&(KEY_A|KEY_TOUCH))native_keyboard_requested_=true;
            return;
        }
        if(repeated(down,held,KEY_UP|KEY_CPAD_UP))editor_.move_focus(-1,0);
        else if(repeated(down,held,KEY_DOWN|KEY_CPAD_DOWN))editor_.move_focus(1,0);
        else if(repeated(down,held,KEY_LEFT|KEY_CPAD_LEFT))editor_.move_focus(0,-1);
        else if(repeated(down,held,KEY_RIGHT|KEY_CPAD_RIGHT))editor_.move_focus(0,1);
        else if(down&KEY_A)(void)editor_.activate_focused();
        else if(down&KEY_TOUCH) {
            std::size_t row=0,column=0;
            if(keyboard_hit(editor_,true,touch.px,touch.py,row,column)) {
                if(row==DraftEditor::kTextRows && column==4)submit_message_search();
                else if(row<=DraftEditor::kTextRows){editor_.set_focus(row,column);(void)editor_.activate_focused();}
            }
        }
        return;
    }
    if(down&KEY_B){message_search_open_=false;return;}
    if(down&KEY_X){open_message_search(true);return;}
    if((down&(KEY_DLEFT|KEY_DRIGHT|KEY_Y)) ||
       ((down&KEY_TOUCH)&&touch.py>=32&&touch.py<62&&touch.px>=10&&touch.px<310)) {
        int next=static_cast<int>(model_.message_search_filter);
        if(down&KEY_DLEFT)next=(next+5)%6;
        if(down&KEY_DRIGHT)next=(next+1)%6;
        if(down&KEY_TOUCH)next=(touch.px-10)/50;
        const auto filter=static_cast<MessageSearchFilter>(next);
        if(filter==MessageSearchFilter::Text && !(down&KEY_Y)) {
            UiAction clear{UiActionType::ClearMessageSearch,model_.selected_dialog};
            clear.dialog_id=selected_dialog_id();clear.topic_id=model_.active_topic_id;queue(std::move(clear));
            open_message_search(true);return;
        }
        UiAction action{UiActionType::SearchMessages,model_.selected_dialog,
            (down&KEY_Y)?model_.message_search_query:std::string{}};
        action.dialog_id=selected_dialog_id();action.topic_id=model_.active_topic_id;
        action.search_filter=filter;message_search_choice_=0;queue(std::move(action));return;
    }
    const auto count=model_.message_search_results.size();
    if(count)message_search_choice_=std::min(message_search_choice_,count-1);
    if(repeated(down,held,KEY_UP|KEY_CPAD_UP)){if(message_search_choice_)--message_search_choice_;return;}
    if(repeated(down,held,KEY_DOWN|KEY_CPAD_DOWN)){
        if(message_search_choice_+1<count)++message_search_choice_;
        return;
    }
    if(down&KEY_R) {
        UiAction action{UiActionType::LoadMoreMessageSearch,model_.selected_dialog};
        action.dialog_id=selected_dialog_id();action.topic_id=model_.active_topic_id;queue(std::move(action));return;
    }
    if(((down&KEY_A) || ((down&KEY_TOUCH)&&touch.py>=70&&touch.py<188)) && count) {
        return_to_search_=true;
        jump_to_message(static_cast<std::int32_t>(model_.message_search_results[message_search_choice_].id));
        message_search_open_=false;
    }
}
void TelegramUi::jump_to_message(std::int32_t id) {
    if(id<=0)return;
    const auto* source=selected_message();
    if(!return_message_id_ && source && source->id>0)return_message_id_=source->id;
    close_message_actions();pending_media_open_id_=0;
    UiAction action{UiActionType::JumpToMessage,model_.selected_dialog,{},id};
    action.dialog_id=selected_dialog_id();action.topic_id=model_.active_topic_id;queue(std::move(action));
}
void TelegramUi::apply_history_navigation() {
    if(last_navigation_serial_==model_.history_navigation_serial)return;
    last_navigation_serial_=model_.history_navigation_serial;
    const auto found=std::find_if(model_.messages.begin(),model_.messages.end(),[this](const auto& message){
        return message.id==model_.history_focus_message_id;
    });
    if(found==model_.messages.end())return;
    focused_message_=static_cast<std::size_t>(found-model_.messages.begin());
    focused_message_id_=found->id;follow_latest_=false;
    const auto& metrics=measure_conversation(model_,layout_);
    if(focused_message_<metrics.offsets.size()){
        conversation_scroll_=std::min(metrics.offsets[focused_message_],std::max(0.0f,metrics.total-metrics.viewport));
        focused_content_offset_=metrics.offsets[focused_message_];
    }
}
void TelegramUi::open_message_details() {
    if(!message_actions_open_)open_message_actions();
    const auto* message=selected_message();if(!message)return;
    message_details_open_=true;message_details_choice_=0;message_details_line_=0;
    poll_vote_choices_.clear();
    for(std::size_t i=0;i<message->poll.options.size();++i)
        if(message->poll.options[i].chosen)poll_vote_choices_.push_back(i);
}
void TelegramUi::handle_message_details_input(u32 down,u32 held,const touchPosition& touch) {
    const auto* message=selected_message();
    if(!message){close_message_actions();return;}
    if(down&KEY_B){message_details_open_=false;return;}
    const auto lines=message_details_line_count(*message,model_.message_tool_feedback);
    const auto maximum=lines>11?lines-11:0;
    if(repeated(down,held,KEY_CPAD_UP)||down&KEY_L){if(message_details_line_)--message_details_line_;return;}
    if(repeated(down,held,KEY_CPAD_DOWN)||down&KEY_R){message_details_line_=std::min(message_details_line_+1,maximum);return;}
    const auto count=message_details_choice_count(*message);
    if(count)message_details_choice_=std::min(message_details_choice_,count-1);
    if(repeated(down,held,KEY_DUP)){if(message_details_choice_)--message_details_choice_;return;}
    if(repeated(down,held,KEY_DDOWN)){if(message_details_choice_+1<count)++message_details_choice_;return;}
    UiAction action;action.dialog_index=model_.selected_dialog;action.dialog_id=selected_dialog_id();
    action.topic_id=model_.active_topic_id;action.value=static_cast<std::int32_t>(message->id);
    if(down&KEY_Y && message->poll.id && !model_.message_tool_pending) {
        action.type=UiActionType::VoteInPoll;action.choices=poll_vote_choices_;queue(std::move(action));return;
    }
    if(down&KEY_TOUCH && touch.py>=38 && touch.py<203) {
        const auto first=message_details_choice_<5?0:message_details_choice_-4;
        const auto choice=first+(touch.py-38)/33;
        if(choice>=count)return;
        message_details_choice_=choice;
    } else if(!(down&KEY_A))return;
    if(message_details_choice_<message->poll.options.size()) {
        if(message->poll.closed || message->poll.truncated)return;
        const auto found=std::find(poll_vote_choices_.begin(),poll_vote_choices_.end(),message_details_choice_);
        if(found!=poll_vote_choices_.end())poll_vote_choices_.erase(found);
        else {if(!message->poll.multiple_choice)poll_vote_choices_.clear();poll_vote_choices_.push_back(message_details_choice_);}
        return;
    }
    const auto button_index=message_details_choice_-message->poll.options.size();
    const auto* button=message_bot_button(*message,button_index);if(!button)return;
    if(button->kind==BotButtonKind::Url || button->kind==BotButtonKind::WebView || button->kind==BotButtonKind::UserProfile) {
        const auto target=button->kind==BotButtonKind::UserProfile?"tg://user?id="+std::to_string(button->user_id):button->url;
        if(target.empty())return;
        link_targets_={{button->text,target}};link_target_choice_=0;link_scroll_line_=0;link_viewer_open_=true;return;
    }
    if(button->kind==BotButtonKind::Copy || button->kind==BotButtonKind::Text) {
        // A keyboard text button opens a reviewable draft; Send retains the
        // ordinary durable queue and retry semantics, including topic scope.
        DraftState draft;draft.text=button->kind==BotButtonKind::Copy?button->value:button->text;
        draft.cursor=utf8_codepoint_count(draft.text);close_message_actions();open_composer(&draft);return;
    }
    if(model_.message_tool_pending)return;
    action.type=UiActionType::ActivateBotButton;action.choices={button_index};queue(std::move(action));
}
}
