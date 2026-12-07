#include <citro2d.h>

#include "tg3ds/ui/peer_profile_view.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include <algorithm>
namespace tg3ds::ui {
namespace r=render;
namespace {
const std::vector<std::string>& rows(const AppModel& model){
    static std::uint64_t revision=~std::uint64_t{0};static float font=0;
    static const AppModel* owner=nullptr;static std::vector<std::string> lines;
    const auto width=r::text_width(r::type::body,"M");
    if(owner==&model&&revision==model.peer_profile_serial&&font==width)return lines;
    owner=&model;revision=model.peer_profile_serial;font=width;
    const auto& p=model.peer_profile;std::string text;
    if(!p.error.empty())text=p.error+"\n\n";
    if(p.loading)text+="Loading from Telegram…\n\n";
    if(p.loaded){
        if(!p.status.empty())text+=p.status+"\n";
        if(!p.username.empty())text+="@"+p.username+"\n";
        if(!p.phone.empty())text+="Phone: +"+p.phone+"\n";
        if(p.blocked)text+="This account is blocked\n";
        if(p.members_count>=0)text+=std::to_string(p.members_count)+(p.kind=="Channel"?" subscribers\n":" members\n");
        if(p.admins_count>=0)text+=std::to_string(p.admins_count)+" administrators\n";
        if(p.online_count>=0)text+=std::to_string(p.online_count)+" online\n";
        if(p.common_chats_count>0)text+=std::to_string(p.common_chats_count)+" groups in common\n";
        if(!p.about.empty())text+="\n"+p.about+"\n";
        if(p.members_hidden)text+="\nMember list is hidden by Telegram\n";
        if(!p.members.empty()){text+="\nMembers\n";for(const auto& name:p.members)text+=name+"\n";}
        if(text.empty())text="No additional details shared";
    } else if(text.empty())text="Opening profile…";
    lines=wrap_verbatim_lines({nullptr,[](void*,float size,const std::string& value){return r::text_width(size,value);}},text,r::type::body,372);
    return lines;
}
std::string title(const AppModel& model){return model.peer_profile.title.empty()&&model.selected_dialog<model.dialogs.size()?model.dialogs[model.selected_dialog].title:model.peer_profile.title;}
}
std::size_t peer_profile_line_count(const AppModel& model){return rows(model).size();}
void draw_peer_profile_top(const AppModel& model,std::size_t scroll){
    r::begin_top();r::line(12,3,r::type::title,r::color::ink,title(model),376);
    r::line(12,25,r::type::meta,r::color::dim,model.peer_profile.kind.empty()?"Profile and chat info":model.peer_profile.kind,376);
    const auto& text=rows(model);const auto first=std::min(scroll,text.size()>10?text.size()-10:0);
    for(std::size_t i=first;i<text.size()&&i<first+10;++i)r::line(12,46+(i-first)*17,r::type::body,r::color::ink,text[i],372);
    // The keys are chips on the lower screen; this line says where the
    // reader is, which the footer cannot.
    if(text.size()>10)r::line((r::surface_width() - 12),222,r::type::meta,r::color::dim,
        std::to_string(first+1)+" - "+std::to_string(std::min(first+10,text.size()))+
        " of "+std::to_string(text.size()),376,C2D_AlignRight);
}
void draw_peer_profile_bottom(const AppModel& model){
    r::begin_bottom();r::line(12,8,r::type::title,r::color::ink,"Profile and chat info",296);
    if(model.selected_dialog<model.dialogs.size())r::dialog_avatar(model,model.dialogs[model.selected_dialog],38,64,22);
    else r::avatar(38,64,22,0,r::initials(title(model)));
    r::line(72,45,r::type::body,r::color::ink,title(model),232);
    const bool callable=model.selected_dialog<model.dialogs.size()&&model.dialogs[model.selected_dialog].kind==DialogKind::Direct&&model.peer_profile.kind!="Bot";
    // The call button used to spell its key inside its own label - the only
    // button on the screen that did - while the footer never mentioned X at
    // all. One button style here, one place that names keys: the footer.
    if(callable){r::rounded(72,64,154,30,9,r::color::panel_high);r::centered(149,72,r::type::body,r::color::blue,"Audio call",140);}
    if (model.peer_profile.loading) r::waiting_dots(292, 20, r::color::blue);
    const char* labels[]={"Shared media",model.peer_profile.loading?"Loading…":"Refresh profile","Back to chat"};
    for(int i=0;i<3;++i){const float y=98+i*40;r::rounded(12,y,296,36,10,r::color::panel_high);r::centered(r::surface_width() / 2,y+10,r::type::body,i==0?r::color::blue:r::color::ink,labels[i],278);}
    r::footer();
    float x=r::key_hint(8,"A","Media");
    x=r::key_hint(x,"B","Back");
    if(callable)x=r::key_hint(x,"X","Call");
    x=r::key_hint(x,"Y","Refresh");
    if(peer_profile_line_count(model)>10)r::key_hint(x,"U/D","Read");
}
}
