#pragma once

#include <string>
#include <vector>

#include "tg3ds/model.hpp"

namespace tg3ds::ui {

// A link ready for a local 3DS affordance. `label` is the visible entity text;
// `target` is the actual address (for messageEntityTextUrl those differ).
struct MessageLink {
    std::string label;
    std::string target;
};

// Builds a small, deterministic list from Telegram's UTF-16 entity ranges.
// Invalid ranges are ignored rather than guessing byte offsets through emoji.
std::vector<MessageLink> message_links(const Message& message, bool spoilers_revealed = false);

}  // namespace tg3ds::ui
