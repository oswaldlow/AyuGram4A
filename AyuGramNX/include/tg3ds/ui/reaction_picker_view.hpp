#pragma once

#include <cstddef>

#include "tg3ds/model.hpp"

namespace tg3ds::ui {

// A compact, deterministic starter set. Telegram receives the literal emoji
// string; the label is only a readable fallback for the small screen.
struct StandardReaction {
    const char* emoji;
    const char* label;
};

std::size_t standard_reaction_count();
const StandardReaction& standard_reaction_at(std::size_t index);

// `selected` indexes the six standard reactions and then, when available,
// the one Remove option. It never changes the message locally.
void draw_reaction_picker_bottom(const Message& message, std::size_t selected,
                                 bool can_remove);

}  // namespace tg3ds::ui
