#include <citro2d.h>
#include "tg3ds/ui/message_actions_view.hpp"

#include <algorithm>
#include <array>

#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/rich_text.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

struct ActionPresentation {
    MessageAction action;
    const char* label;
    r::Icon icon;
    bool danger;
};

constexpr ActionPresentation kPresentations[] = {
    {MessageAction::ToggleQuote, "Expand quotes", r::Icon::Send, false},
    {MessageAction::ToggleSpoiler, "Show spoiler", r::Icon::Send, false},
    {MessageAction::JumpToReply, "Go to original reply", r::Icon::Send, false},
    {MessageAction::Details, "Details / bot buttons", r::Icon::Send, false},
    {MessageAction::OpenLink, "Open link on phone", r::Icon::Send, false},
    {MessageAction::React, "React", r::Icon::Sticker, false},
    {MessageAction::Forward, "Forward message", r::Icon::Send, false},
    {MessageAction::Edit, "Edit message", r::Icon::Pencil, false},
    {MessageAction::Delete, "Delete message", r::Icon::Cross, true},
};

bool action_enabled(MessageAction action, const MessageActions& actions) {
    switch(action) {
        case MessageAction::ToggleQuote: return actions.quote;
        case MessageAction::ToggleSpoiler: return actions.spoiler;
        case MessageAction::OpenLink: return actions.link;
        case MessageAction::React: return actions.react;
        case MessageAction::Forward: return actions.forward;
        case MessageAction::Edit: return actions.edit;
        case MessageAction::Delete: return actions.remove;
        case MessageAction::JumpToReply: return actions.reply;
        case MessageAction::Details: return actions.details;
    }
    return false;
}
std::size_t first_row(std::size_t selected) { return selected<5?0:selected-4; }

const ActionPresentation& presentation_for(MessageAction action) {
    for (const ActionPresentation& presentation : kPresentations) {
        if (presentation.action == action) return presentation;
    }
    return kPresentations[0];
}

void draw_option(float y, const ActionPresentation& presentation,
                 bool selected, float height = 36.0f) {
    const u32 fill = selected
                         ? (presentation.danger ? r::color::failed
                                                : r::color::blue)
                         : r::color::panel_high;
    const u32 ink = selected
                        ? r::color::white
                        : (presentation.danger ? r::color::danger
                                               : r::color::ink);
    r::rounded(12, y, 296, height, height / 2, fill);
    r::icon(presentation.icon, 32, y + height / 2, 12, ink, fill);
    r::line(48, y + (height - 14) / 2, r::type::secondary, ink,
            presentation.label, 238);
}

}  // namespace

std::size_t message_action_count(const MessageActions& actions) {
    std::size_t count=0;
    for(const auto& item:kPresentations) if(action_enabled(item.action,actions)) ++count;
    return count;
}
MessageAction message_action_at(const MessageActions& actions,std::size_t index) {
    for(const auto& item:kPresentations) if(action_enabled(item.action,actions)) {
        if(index==0) return item.action;
        --index;
    }
    return MessageAction::OpenLink;
}
std::size_t message_action_index(const MessageActions& actions,MessageAction action) {
    const auto count=message_action_count(actions);
    for(std::size_t i=0;i<count;++i) if(message_action_at(actions,i)==action) return i;
    return count;
}
std::size_t message_action_touch_choice(int y,const MessageActions& actions,std::size_t selected) {
    const auto count=message_action_count(actions),first=first_row(selected);
    for(std::size_t i=first;i<count && i<first+5;++i) {
        const auto row=message_action_row_geometry(std::min<std::size_t>(count,5),i-first);
        if(y>=row.y && y<row.y+row.height) return i;
    }
    return count;
}
void draw_message_actions_bottom(const Message& message,std::size_t selected,
    bool confirming_delete,const MessageActions& actions) {
    r::begin_bottom();
    if (confirming_delete) {
        r::line(14, 12, r::type::title, r::color::ink,
                "Delete this message?", 292);
        const auto preview = r::wrap(spoiler_safe_text(message), r::type::secondary,
                                     288, 2);
        for (std::size_t index = 0; index < preview.size(); ++index) {
            r::line(14, 40 + index * 15, r::type::secondary, r::color::muted,
                    preview[index], 288);
        }
        r::line(14, 84, r::type::meta, r::color::dim,
                "Telegram will remove it where this is allowed.", 292);
        const ActionPresentation cancel{MessageAction::React, "Cancel",
                                        r::Icon::Backspace, false};
        const ActionPresentation remove{MessageAction::Delete,
                                        "Delete message", r::Icon::Cross,
                                        true};
        draw_option(128, cancel, selected == 0);
        draw_option(174, remove, selected == 1);
        r::footer();
        float x = r::key_hint(8, "A", "Choose");
        x = r::key_hint(x, "B", "Back");
        r::key_hint(x, "U/D", "Move");
        return;
    }

    const std::size_t count =
        message_action_count(actions);
    const std::size_t safe_selected =
        count == 0 ? 0 : std::min(selected, count - 1);
    r::line(14, 12, r::type::title, r::color::ink, "Message actions", 292);
    if (count > 5)
        r::line(306, 14, r::type::meta, r::color::dim,
                std::to_string(safe_selected + 1) + " / " + std::to_string(count), 60,
                C2D_AlignRight);
    const std::string source = message.text.empty()
                                   ? (message.attachment.empty()
                                          ? "Message"
                                          : message.attachment)
                                   : spoiler_safe_text(message);
    const auto preview = r::wrap(source, r::type::secondary, 288, 1);
    if (!preview.empty()) {
        r::line(14, 39, r::type::secondary, r::color::muted, preview[0], 288);
    }
    const auto first=first_row(safe_selected);
    for (std::size_t index = first; index < count && index < first+5; ++index) {
        const auto row = message_action_row_geometry(std::min<std::size_t>(count,5), index-first);
        auto presentation = presentation_for(message_action_at(actions,index));
        if (presentation.action == MessageAction::ToggleSpoiler && actions.spoiler_revealed)
            presentation.label = "Hide spoiler";
        if (presentation.action == MessageAction::ToggleQuote && actions.quote_expanded)
            presentation.label = "Collapse quotes";
        draw_option(row.y, presentation, index == safe_selected, row.height);
    }
    r::footer();
    float x = r::key_hint(8, "A", "Choose");
    x = r::key_hint(x, "B", "Back");
    r::key_hint(x, "U/D", "Move");
}

}  // namespace tg3ds::ui
