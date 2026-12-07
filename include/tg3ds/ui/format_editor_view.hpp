#pragma once
#include "tg3ds/ui/draft_editor.hpp"
#include <string>
namespace tg3ds::ui {
constexpr std::size_t kFormatChoices=12;
MessageEntityKind format_choice_kind(std::size_t choice);
std::size_t format_choice_hit(int x,int y);
std::size_t format_page_start(const DraftEditor& editor);
std::size_t format_text_hit(const DraftEditor& editor,int x,int y,std::size_t first);
void draw_format_editor(const DraftEditor& editor,std::size_t choice,bool choosing_style,const std::string& status,std::size_t first);
}
