#include "tg3ds/ui/reaction_picker_view.hpp"

#include <algorithm>
#include <array>
#include <string>

#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/rich_text.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr std::array<StandardReaction, 6> kStandardReactions = {{
    {"\xf0\x9f\x91\x8d", "Like"},     // 👍
    {"\xe2\x9d\xa4\xef\xb8\x8f", "Heart"},  // ❤️
    {"\xf0\x9f\x98\x82", "Laugh"},    // 😂
    {"\xf0\x9f\x98\xae", "Wow"},      // 😮
    {"\xf0\x9f\x98\xa2", "Sad"},      // 😢
    {"\xf0\x9f\x94\xa5", "Fire"},     // 🔥
}};

constexpr float kGridX = 12.0f;
constexpr float kGridY = 71.0f;
constexpr float kCellWidth = 94.0f;
constexpr float kCellHeight = 38.0f;
constexpr float kCellGap = 7.0f;

void draw_choice(float x, float y, float width, const std::string& label,
                 bool selected, bool danger = false) {
    const u32 fill = selected ? (danger ? r::color::failed : r::color::blue)
                              : r::color::panel_high;
    const u32 ink = selected ? r::color::white
                             : (danger ? r::color::danger : r::color::ink);
    r::rounded(x, y, width, kCellHeight, 12, fill);
    r::centered(x + width * 0.5f, y + 10, r::type::secondary, ink, label, width - 8);
}

std::string source_preview(const Message& message) {
    if (!message.text.empty()) return spoiler_safe_text(message);
    if (!message.attachment.empty()) return message.attachment;
    return "Message";
}

}  // namespace

std::size_t standard_reaction_count() { return kStandardReactions.size(); }

const StandardReaction& standard_reaction_at(std::size_t index) {
    return kStandardReactions[std::min(index, kStandardReactions.size() - 1)];
}

void draw_reaction_picker_bottom(const Message& message, std::size_t selected,
                                 bool can_remove) {
    r::begin_bottom();
    r::line(14, 11, r::type::title, r::color::ink, "React to message", 292);
    const auto preview = r::wrap(source_preview(message), r::type::secondary,
                                 288, 1);
    if (!preview.empty()) {
        r::line(14, 37, r::type::secondary, r::color::muted, preview[0], 288);
    }

    const std::size_t standard_count = standard_reaction_count();
    const std::size_t choice_count = standard_count + (can_remove ? 1U : 0U);
    const std::size_t safe_selected =
        choice_count == 0 ? 0 : std::min(selected, choice_count - 1);
    for (std::size_t index = 0; index < standard_count; ++index) {
        const std::size_t column = index % 3;
        const std::size_t row = index / 3;
        const float x = kGridX + column * (kCellWidth + kCellGap);
        const float y = kGridY + row * (kCellHeight + kCellGap);
        const StandardReaction& reaction = standard_reaction_at(index);
        draw_choice(x, y, kCellWidth,
                    std::string(reaction.emoji) + " " + reaction.label,
                    index == safe_selected);
    }
    if (can_remove) {
        draw_choice(12, 168, 296, "Remove my reaction",
                    safe_selected == standard_count, true);
    }

    r::footer();
    float x = r::key_hint(8, "A", "Choose");
    x = r::key_hint(x, "B", "Back");
    r::key_hint(x, "Pad", "Move");
}

}  // namespace tg3ds::ui
