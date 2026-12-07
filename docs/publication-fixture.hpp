#pragma once
// Offline publication fixture. Real native renderer, fictional English data.
#include "tg3ds/ui/telegram_ui.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/draft_store.hpp"
#include <memory>
namespace tg3ds::ui {
struct NativeUiAcceptance {
    std::string label;
    static Message msg(int id,const char* text,bool outgoing=false) {
        Message m{id,outgoing?"You":"Alex",text,"10:42",outgoing};
        m.timestamp=1788858000;return m;
    }
    bool step(AppModel& model,std::unique_ptr<TelegramUi>& ui,unsigned frame) {
        label.clear();const unsigned scene=frame/150, phase=frame%150;
        if(scene>=5)return false;
        if(phase==0) {
            model=AppModel{};model.phase=AppPhase::Ready;model.connected=true;
            model.can_compose=model.can_react=model.can_forward=true;
            model.account_id=42;model.account_name="Jamie";
            model.status="Ready";model.chat_open=scene!=0;model.selected_dialog=0;
            model.dialogs={{100,"Alex","See you at the beach!","10:42",0},
                           {101,"Weekend plans","Who is bringing the camera?","10:35",3},
                           {102,"Pocket photography","Golden hour by the sea","09:50",1},
                           {103,"Saved Messages","Ideas for the next adventure","Yesterday",0}};
            model.dialogs[0].kind=DialogKind::Direct;model.dialogs[1].kind=DialogKind::Group;
            model.dialogs[2].kind=DialogKind::Channel;model.dialogs[3].kind=DialogKind::Saved;
            model.dialogs[2].writable=false;
            model.messages={msg(1001,"Ready for a little adventure?"),
                            msg(1002,"Already packed. Camera, snacks...",true),
                            msg(1003,"And your 3DS?"),msg(1004,u8"Always. See you at the beach! ☀️",true)};
            if(scene==2) {
                model.messages={msg(1001,"What should we bring?"),msg(1002,"The essentials",true)};
                auto& m=model.messages.back();m.text="Camera. Good music. Great company.";
                m.reply_to_message_id=1001;m.reply_author="Alex";m.reply_preview="What should we bring?";
                m.entities={{MessageEntityKind::Bold,0,7,{},0}};
                m.reactions={{MessageReactionKind::Emoji,u8"❤️",0,2,true}};
            }
            if(scene==3) {
                model.messages={msg(1001,"Beach day confirmed!"),msg(1002,u8"🏖️",true)};
            }
            if(scene==4) {
                model.call.phase=calls::CallPhase::Active;model.call.title="Alex";
                model.call.peer_id=100;model.call.revision=1;model.call.duration_seconds=67;
                model.call.verification={u8"🐶",u8"🍉",u8"🚀",u8"🎸"};
            }
            ui=std::make_unique<TelegramUi>(model);
            ui->preferences_.theme=scene==2?ThemePreference::Light:ThemePreference::Dark;
            render::set_light_theme(scene==2);
            ui->handle_input(0,0,touchPosition{});
            if(scene==3) {
                DraftState draft;draft.text="See you soon ";draft.cursor=13;
                ui->open_composer(&draft);ui->native_keyboard_requested_=false;
                ui->handle_input(KEY_X,0,touchPosition{});
            }
        }
        if(phase==100)label="public-"+std::to_string(scene);
        return true;
    }
    const char* capture_label() const{return label.empty()?nullptr:label.c_str();}
};
}
