#pragma once
#include "tg3ds/model.hpp"
#include <cstddef>
namespace tg3ds::ui {
std::string message_payload_text(const Message& message);
std::string message_details_text(const Message& message,const std::string& feedback);
std::size_t message_details_line_count(const Message& message,const std::string& feedback);
std::size_t message_details_choice_count(const Message& message);
const BotButton* message_bot_button(const Message& message,std::size_t index);
void draw_message_details_top(const Message&,std::size_t scroll,const std::string& feedback);
void draw_message_details_bottom(const Message&,std::size_t selected,const std::vector<std::size_t>& votes,bool pending,const std::string& feedback = {});
void draw_message_search_top(const AppModel&,std::size_t selected);
void draw_message_search_bottom(const AppModel&,std::size_t selected);
}
