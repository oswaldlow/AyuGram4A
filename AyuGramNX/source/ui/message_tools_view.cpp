#include <citro2d.h>

#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/ui/message_tools_view.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include <algorithm>
#include <memory>
#include <string>
namespace tg3ds::ui {
namespace r=render;
namespace {
std::string search_preview(const Message& message) {
    std::string text=message.media.file_name;
    if(!message.text.empty()) {if(!text.empty())text+=" — ";text+=spoiler_safe_text(message);}
    if(text.empty())text=message.attachment;
    return text;
}
std::shared_ptr<const std::vector<std::string>> lines(const Message& message,const std::string& feedback) {
    struct Cache {
        std::int64_t message_id=0;
        std::string text;
        float font_width=0;
        std::shared_ptr<const std::vector<std::string>> rows;
    };
    static Cache cache;
    std::string text=message_details_text(message,feedback);
    const float font_width=r::text_width(r::type::body,"M");
    if(cache.rows && cache.message_id==message.id && cache.text==text && cache.font_width==font_width)
        return cache.rows;
    auto rows=std::make_shared<std::vector<std::string>>(wrap_verbatim_lines(
        {nullptr,[](void*,float size,const std::string& value){return r::text_width(size,value);}},
        text,r::type::body,372));
    std::size_t bytes=text.capacity()+rows->capacity()*sizeof(std::string);
    for(const auto& row:*rows)bytes+=row.capacity();
    cache={};
    // One selected detail page, bounded retained storage. A pathological
    // larger payload still renders completely but is released after use.
    if(bytes<=256U*1024U)cache={message.id,std::move(text),font_width,rows};
    return rows;
}
}
std::size_t message_details_line_count(const Message& message,const std::string& feedback) {return lines(message,feedback)->size();}
void draw_message_details_top(const Message& message,std::size_t scroll,const std::string& feedback) {
    const char* title=message.poll.id?"Poll":message.contact.present?"Contact":message.location.present?"Location":"Message details";
    r::begin_top();r::line(12,4,r::type::title,r::color::ink,title,376);
    const auto text=lines(message,feedback);
    for(std::size_t i=scroll;i<text->size() && i<scroll+11;++i)
        r::line(12,31+(i-scroll)*17,r::type::body,r::color::ink,(*text)[i],372);
    // The footer on the lower screen already names the key. Spend this line
    // on what it cannot say: where in the text the reader is.
    if(text->size()>11)r::line((r::surface_width() - 12),222,r::type::meta,r::color::dim,
        std::to_string(scroll+1)+" - "+std::to_string(std::min(scroll+11,text->size()))+
        " of "+std::to_string(text->size()),300,C2D_AlignRight);
}
void draw_message_details_bottom(const Message& message,std::size_t selected,const std::vector<std::size_t>& votes,bool pending,const std::string& feedback) {
    const auto count=message_details_choice_count(message),first=selected<5?0:selected-4;
    const char* title=message.poll.id?"Choose an option":count?"Bot buttons":message.contact.present?"Contact":message.location.present?"Location":"Message details";
    r::begin_bottom();r::line(12,10,r::type::title,r::color::ink,title,296);
    if(!count)r::line(12,68,r::type::body,r::color::muted,"Read details on the top screen",296);
    for(std::size_t i=first;i<count && i<first+5;++i) {
        std::string label;
        const bool option=i<message.poll.options.size();
        const bool voted=option&&std::find(votes.begin(),votes.end(),i)!=votes.end();
        if(option) label=message.poll.options[i].text;
        else if(const auto* button=message_bot_button(message,i-message.poll.options.size()))label=button->text;
        const float y=38+(i-first)*33;
        r::rounded(10,y,300,29,8,i==selected?r::color::blue:r::color::panel_high);
        const u32 ink=i==selected?r::color::white:r::color::ink;
        if(option) {
            // A drawn check box instead of "[x]" text.
            r::rounded(18,y+8,13,13,3,voted?ink:r::color::border);
            if(!voted) r::rounded(19,y+9,11,11,2,i==selected?r::color::blue:r::color::panel_high);
            else r::icon(r::Icon::Check,24.5f,y+14.5f,7,i==selected?r::color::blue:r::color::panel_high,ink);
        }
        r::line(option?38:18,y+7,r::type::secondary,ink,label,option?264:284);
    }
    if(pending) {
        r::line(12,207,r::type::meta,r::color::warning,"Waiting for Telegram",258);
        r::waiting_dots(292,213,r::color::warning);
    }
    r::footer();float x=8;
    if(count)x=r::key_hint(x,"A","Choose");
    x=r::key_hint(x,"B","Back");
    // A poll still moves with the pad; dropping that hint for "Y Vote" left
    // the only movement key on the screen unnamed.
    if(count) {
        if(message.poll.id)x=r::key_hint(x,"Y","Vote");
        x=r::key_hint(x,"U/D","Move");
    }
    if(message_details_line_count(message,feedback)>11)r::key_hint(x,"CPad","Read");
}
void draw_message_search_top(const AppModel& model,std::size_t selected) {
    r::begin_top();r::line(10,2,r::type::title,r::color::ink,"Find in this conversation",(r::surface_width() - 20));
    r::line(12,26,r::type::secondary,r::color::muted,std::string(message_search_filter_label(model.message_search_filter))+
        (model.message_search_query.empty()?"":" / "+model.message_search_query),376);
    const auto count=model.message_search_results.size(),first=selected<4?0:selected-3;
    for(std::size_t i=first;i<count && i<first+4;++i) {
        const auto& message=model.message_search_results[i];const float y=49+(i-first)*45;
        r::rounded(6,y,(r::surface_width() - 12),42,7,i==selected?r::color::panel_high:r::color::panel);
        if(i==selected)r::focus_rail(7,y+4,34);
        r::line(15,y+3,r::type::meta,r::color::dim,message.author+" · "+message.time,374);
        r::line(15,y+20,r::type::body,r::color::ink,search_preview(message),374);
    }
    if(!count)r::line(14,100,r::type::body,r::color::muted,
        model.message_search_loading?"Searching Telegram…":model.message_search_error.empty()?
        (model.message_search_filter==MessageSearchFilter::Text&&model.message_search_query.empty()?"Pick a category below, or search for a word":"No results"):model.message_search_error,372);
}
void draw_message_search_bottom(const AppModel& model,std::size_t selected) {
    r::begin_bottom();r::line(12,5,r::type::title,r::color::ink,"Messages and shared media",296);
    for(int i=0;i<6;++i) {
        const auto filter=static_cast<MessageSearchFilter>(i);const bool active=model.message_search_filter==filter;
        r::rounded(10+i*50,32,48,30,6,active?r::color::blue_dark:r::color::panel_high);
        r::centered(34+i*50,41,r::type::meta,active?r::color::blue:r::color::dim,message_search_filter_label(filter),46);
    }
    if(selected<model.message_search_results.size()) {
        const auto& message=model.message_search_results[selected];
        const auto preview=r::wrap(search_preview(message),r::type::body,288,6);
        for(std::size_t i=0;i<preview.size();++i)r::line(14,73+i*17,r::type::body,r::color::ink,preview[i],288);
    }
    // This slot carried "Y: retry" / "R: more results" / "X: query ·
    // Left/Right: category" - a third hint style, in prose, three pixels
    // from a bar of chips that named a different set of keys. It reports
    // state now; every key it used to name is a chip below.
    const bool failed=!model.message_search_error.empty();
    if (model.message_search_loading) r::waiting_dots(292, 196, r::color::blue);
    r::line(14,193,r::type::meta,failed?r::color::danger:r::color::dim,
        model.message_search_loading?"Searching Telegram":
        failed?model.message_search_error:
        model.message_search_more?"More results available":
        model.message_search_results.empty()?"Nothing found yet":"End of results",258);
    r::footer();float x=8;
    if(!model.message_search_results.empty())x=r::key_hint(x,"A","Open");
    x=r::key_hint(x,"B","Back");
    x=r::key_hint(x,"X","Query");
    if(failed)x=r::key_hint(x,"Y","Retry");
    else if(model.message_search_more)x=r::key_hint(x,"R","More");
    r::key_hint(x,"Pad","Category");
}
}
