#pragma once

#include <cstddef>
#include <cstdint>
#include <algorithm>

#include "tg3ds/model.hpp"

namespace tg3ds::ui {

// Bottom-screen action sheet for a confirmed Telegram message. Forwarding is
// available for normal messages; edit/delete remain deliberately limited to
// the account's own confirmed plain text. Reactions have a separate picker,
// but start from this sheet so a message tap stays unambiguous.
enum class MessageAction : std::uint8_t {
    ToggleQuote,
    ToggleSpoiler,
    OpenLink,
    JumpToReply,
    Details,
    React,
    Forward,
    Edit,
    Delete,
};

struct MessageActions {
    bool link=false, react=false, forward=false, edit=false, remove=false;
    bool reply=false, details=false;
    bool spoiler=false, spoiler_revealed=false;
    bool quote=false, quote_expanded=false;
};

struct MessageActionRowGeometry {
    float y;
    float height;
};

// Shared pure geometry keeps all five actions above the footer and makes
// hit testing agree with the actual row size.
inline MessageActionRowGeometry message_action_row_geometry(
    std::size_t count, std::size_t index) {
    const float height = count > 4 ? 28.0f : 36.0f;
    const float gap = count > 4 ? 3.0f : 5.0f;
    const float total = count == 0 ? 0.0f : count * height + (count - 1) * gap;
    return {56.0f + std::max(0.0f, (154.0f - total) / 2.0f) +
                index * (height + gap), height};
}

std::size_t message_action_count(const MessageActions& actions);
MessageAction message_action_at(const MessageActions& actions, std::size_t index);
std::size_t message_action_index(const MessageActions& actions, MessageAction action);
std::size_t message_action_touch_choice(int y, const MessageActions& actions, std::size_t selected);
void draw_message_actions_bottom(const Message& message, std::size_t selected,
    bool confirming_delete, const MessageActions& actions);

}  // namespace tg3ds::ui
