#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/peer_profile_view.hpp"
#include <algorithm>
namespace tg3ds::ui {
void TelegramUi::open_peer_profile(){
    if(!model_.chat_open||model_.selected_dialog>=model_.dialogs.size())return;
    close_message_actions();pending_media_open_id_=0;peer_profile_open_=true;peer_profile_scroll_=0;
    UiAction action{UiActionType::LoadPeerProfile,model_.selected_dialog};action.dialog_id=selected_dialog_id();action.topic_id=model_.active_topic_id;queue(std::move(action));
}
void TelegramUi::close_peer_profile(){
    peer_profile_open_=false;
    UiAction action{UiActionType::ClearPeerProfile,model_.selected_dialog};action.dialog_id=selected_dialog_id();action.topic_id=model_.active_topic_id;queue(std::move(action));
}
void TelegramUi::handle_peer_profile_input(u32 down,u32 held,const touchPosition& touch){
    const bool callable=model_.selected_dialog<model_.dialogs.size()&&model_.dialogs[model_.selected_dialog].kind==DialogKind::Direct&&model_.peer_profile.kind!="Bot";
    if(callable&&(down&KEY_X || (down&KEY_TOUCH&&touch.px>=72&&touch.px<226&&touch.py>=64&&touch.py<94))){
        prepare_call_audio();UiAction action{UiActionType::StartCall,model_.selected_dialog};action.account_id=model_.account_id;action.dialog_id=selected_dialog_id();queue(std::move(action));return;
    }
    const auto count=peer_profile_line_count(model_),maximum=count>10?count-10:0;
    peer_profile_scroll_=std::min(peer_profile_scroll_,maximum);
    if(down&KEY_TOUCH){if(touch.py>=98&&touch.py<134)down|=KEY_A;else if(touch.py>=138&&touch.py<174)down|=KEY_Y;else if(touch.py>=178&&touch.py<214)down|=KEY_B;}
    if(down&KEY_B){close_peer_profile();return;}
    if(down&KEY_A){close_peer_profile();open_message_search(false);return;}
    if(down&KEY_Y){if(!model_.peer_profile.loading){UiAction action{UiActionType::LoadPeerProfile,model_.selected_dialog};action.dialog_id=selected_dialog_id();action.topic_id=model_.active_topic_id;queue(std::move(action));}return;}
    if(repeated(down,held,KEY_UP|KEY_CPAD_UP)){if(peer_profile_scroll_)--peer_profile_scroll_;return;}
    if(repeated(down,held,KEY_DOWN|KEY_CPAD_DOWN)){peer_profile_scroll_=std::min(peer_profile_scroll_+1,maximum);return;}
    if(down&KEY_L)peer_profile_scroll_=peer_profile_scroll_>8?peer_profile_scroll_-8:0;
    if(down&KEY_R)peer_profile_scroll_=std::min(peer_profile_scroll_+8,maximum);
}
}
