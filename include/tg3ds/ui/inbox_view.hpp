#pragma once

#include <string>

#include "tg3ds/model.hpp"
#include "tg3ds/ui/draft_editor.hpp"

namespace tg3ds::ui {

void draw_boot_top(const AppModel& model);
void draw_boot_bottom(const AppModel& model);
void draw_session_revoked_bottom(const AppModel& model);
void draw_inbox_top(const AppModel& model, const DraftMap& drafts,
                    bool filtering, const std::string& filter_text);
void draw_inbox_bottom(const AppModel& model, const DraftMap& drafts);
void draw_forum_top(const AppModel& model);
void draw_forum_bottom(const AppModel& model);

}  // namespace tg3ds::ui
