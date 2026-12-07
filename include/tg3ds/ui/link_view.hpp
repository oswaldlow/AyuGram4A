#pragma once

#include <cstddef>

#include "tg3ds/ui/message_links.hpp"

namespace tg3ds::ui {

// A 3DS cannot safely hand a Telegram URL to every system browser variant.
// The viewer therefore makes the actual target visible and gives the phone a
// deterministic QR handoff instead of claiming that an external browser was
// opened. Long URLs remain readable but are never silently shortened for QR.
void draw_link_top(const MessageLink& link, std::size_t index,
                   std::size_t count);
void draw_link_bottom(const MessageLink& link, std::size_t index,
                      std::size_t count, std::size_t first_line = 0);
std::size_t link_target_line_count(const MessageLink& link);

}  // namespace tg3ds::ui
