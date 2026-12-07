#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/render.hpp"
#include <algorithm>
namespace tg3ds::ui {
bool TelegramUi::handle_touch_scroll(u32& down,u32 held,touchPosition& touch) {
    enum {None,History,Dialogs,Forum,Search,Links,Details,Attachments,Profile};
    int view=None,top=0,bottom=0;
    const bool readable=model_.phase==AppPhase::Ready||model_.phase==AppPhase::SyncingDialogs||model_.phase==AppPhase::NetworkUnavailable||model_.phase==AppPhase::Error||(model_.phase==AppPhase::SessionRevoked&&model_.cached_read_only);
    const bool ordinary=(editor_mode_==EditorMode::None||attachment_picker_open_)&&!debug_open_&&!voice_recording_open_&&!voice_preview_open_&&!media_viewer_open_&&!sticker_picker_open_&&readable;
    if(ordinary) {
        if(attachment_picker_open_){if(!attachment_preview_open_){view=Attachments;top=43;bottom=198;}}
        else if(peer_profile_open_){view=Profile;top=32;bottom=214;}
        else if(message_search_open_){view=Search;top=70;bottom=188;}
        else if(settings_open_){}
        else if(link_viewer_open_){view=Links;top=40;bottom=180;}
        else if(message_details_open_){view=Details;top=38;bottom=203;}
        else if(reaction_picker_open_||forward_picker_open_||message_actions_open_||recovery_open_){}
        else if(model_.chat_open){view=History;top=24;bottom=static_cast<int>(render::metric::compose_bar_y);}
        else if(model_.forum_open){view=Forum;top=52;bottom=218;}
        else {view=Dialogs;top=82;bottom=218;}
    }
    const TouchContext context{model_.account_id,view==Dialogs?0:selected_dialog_id(),model_.active_topic_id,view,
        view==Search?static_cast<int>(model_.message_search_filter):static_cast<int>(model_.dialog_section)};
    const auto result=touch_scroll_.update(down&KEY_TOUCH,held&KEY_TOUCH,down&~KEY_TOUCH,touch.px,touch.py,
        view!=None&&touch.py>=top&&touch.py<bottom&&(view!=Links||touch.px<292),context);
    if(result.kind==TouchScroll::Kind::Pass)return false;
    if(result.kind==TouchScroll::Kind::Tap){down|=KEY_TOUCH;touch.px=result.x;touch.py=result.y;touch_scroll_remainder_=0;return false;}
    if(result.kind==TouchScroll::Kind::Wait){if(down&KEY_TOUCH)touch_scroll_remainder_=0;return true;}
    if(view==History) {
        if(result.delta<0&&effective_conversation_scroll()<=0.5f)request_older_messages();
        const float before=effective_conversation_scroll();
        scroll_conversation(static_cast<float>(result.delta));
        // A throw that has reached the end of the history is finished. Letting
        // it decay against the stop would swallow the next touch for no motion.
        if(touch_scroll_.flinging()&&effective_conversation_scroll()==before)touch_scroll_.stop_fling();
        return true;
    }
    touch_scroll_remainder_+=result.delta;
    const int step=(view==Links||view==Details||view==Profile)?17:28;
    const int rows=touch_scroll_remainder_/step;touch_scroll_remainder_-=rows*step;
    for(int i=0;i<std::abs(rows);++i) {
        const auto key=rows>0?KEY_CPAD_DOWN:KEY_CPAD_UP;
        if(view==Dialogs)queue({rows>0?UiActionType::SelectNext:UiActionType::SelectPrevious,0,{}});
        else if(view==Forum)handle_forum_input(key,0,{});
        else if(view==Search)handle_message_search_input(key,0,{});
        else if(view==Links)handle_link_viewer_input(key,0,{});
        else if(view==Details)handle_message_details_input(key,0,{});
        else if(view==Attachments)handle_attachment_input(key,0,{});
        else if(view==Profile)handle_peer_profile_input(key,0,{});
    }
    return true;
}
}
