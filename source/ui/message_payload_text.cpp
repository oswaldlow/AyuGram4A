#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/ui/message_tools_view.hpp"
#include <cstdio>

namespace tg3ds::ui {
std::string message_payload_text(const Message& message) {
    std::string result;
    const auto add=[&](const std::string& line){if(!result.empty())result+='\n';result+=line;};
    if(message.poll.id) {
        const auto& poll=message.poll;
        add(poll.question);
        for(std::size_t i=0;i<poll.options.size();++i) {
            const auto& option=poll.options[i];
            std::string row=std::to_string(i+1)+". "+option.text;
            if(option.has_voters) row+=" — "+std::to_string(option.voters);
            if(option.chosen) row+=" [chosen]";
            if(option.correct) row+=" [correct]";
            add(row);
        }
        if(poll.has_total_voters) add(std::to_string(poll.total_voters)+" votes");
        if(poll.closed)add("Poll closed");
        if(poll.truncated)add("Open Telegram on your phone for all options");
    }
    if(message.contact.present) {
        add(message.contact.first_name+" "+message.contact.last_name);
        add(message.contact.phone_number);
    }
    if(message.location.present) {
        if(!message.location.title.empty())add(message.location.title);
        if(!message.location.address.empty())add(message.location.address);
        char coordinates[80];std::snprintf(coordinates,sizeof(coordinates),"%.6f, %.6f",
            message.location.latitude,message.location.longitude);add(coordinates);
        if(message.location.live)add("Live location — last received position");
    }
    return result;
}
std::string message_details_text(const Message& message,const std::string& feedback) {
    std::string text=spoiler_safe_text(message);
    const auto payload=message_payload_text(message);
    if(!payload.empty() && (text.size()<payload.size() || text.compare(text.size()-payload.size(),payload.size(),payload)!=0)) {
        if(!text.empty())text+="\n\n";
        text+=payload;
    }
    if(!message.reply_markup.rows.empty()) {
        for(const auto& row:message.reply_markup.rows) for(const auto& button:row.buttons) {
            text+="\n"+button.text;
            if(button.kind==BotButtonKind::Url || button.kind==BotButtonKind::WebView)text+="\n"+button.url;
            if(button.kind==BotButtonKind::Copy)text+="\n"+button.value;
        }
    }
    if(!feedback.empty())text+="\n\n"+feedback;
    return text;
}
std::size_t message_details_choice_count(const Message& message) {
    std::size_t count=message.poll.options.size();
    for(const auto& row:message.reply_markup.rows)count+=row.buttons.size();
    return count;
}
const BotButton* message_bot_button(const Message& message,std::size_t index) {
    for(const auto& row:message.reply_markup.rows)for(const auto& button:row.buttons) {
        if(!index)return &button;
        --index;
    }
    return nullptr;
}
}
