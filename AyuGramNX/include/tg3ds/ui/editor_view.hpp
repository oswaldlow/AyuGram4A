#pragma once

#include <array>
#include <cstddef>
#include <string>
#include "tg3ds/ui/recent_emoji.hpp"

#include "tg3ds/ui/draft_editor.hpp"

namespace tg3ds::ui {

// Shared by the renderer and the touch handler so a tap lands on exactly the
// key that is drawn. Sizes follow the v2 mockup: the message composer mimics
// the system keyboard (26 px pitch), the search keyboard is the dark compact
// one (24 px pitch).
struct KeyboardGeometry {
    float top;
    float key_h;
    float gap;
    float max_key_w;
    float control_y;
    float control_h;
    std::array<float, 5> control_w;
};

KeyboardGeometry keyboard_geometry(bool search, bool emoji_picker = false);

// Resolves a bottom-screen touch to a text key (row < kTextRows) or a control
// (row == kTextRows).  The message composer also exposes an emoji-category
// strip through DraftEditor::kEmojiCategoryRow. Returns false when nothing
// was hit.
bool keyboard_hit(const DraftEditor& editor, bool search, int px, int py,
                  std::size_t& row, std::size_t& column);

void draw_editor_bottom(const DraftEditor& editor, bool search_mode,
                        const std::string& recipient = {},
                        std::size_t result_count = 0,
                        bool can_send = true,
                        const std::string& status = {},
                        const std::string& reply_author = {},
                        bool editing_message = false,
                        bool server_searching = false,
                        bool native_input = false,
                        const RecentEmoji& recent = {},
                        bool status_is_error = true);

void draw_auth_editor_bottom(const DraftEditor& editor,
                            const std::string& title,
                            const std::string& hint,
                            const std::string& status,
                            const std::string& detail,
                            bool masked, bool link_input = false);

}  // namespace tg3ds::ui
