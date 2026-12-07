#include "tg3ds/ui/forward_picker_view.hpp"

#include <citro2d.h>

#include <algorithm>
#include <string>

#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/rich_text.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr std::size_t kRows = 3;

std::string source_preview(const Message& source) {
    if (!source.text.empty()) return spoiler_safe_text(source);
    if (!source.attachment.empty()) return source.attachment;
    return "Message";
}

const char* dialog_kind(const Dialog& dialog) {
    switch (dialog.kind) {
        case DialogKind::Saved: return "Saved Messages";
        case DialogKind::Folder: return "Folder";
        case DialogKind::Direct: return "Direct chat";
        case DialogKind::Group: return "Group chat";
        case DialogKind::Channel: return "Channel";
    }
    return "Chat";
}

}  // namespace

void draw_forward_picker_bottom(const AppModel& model, const Message& source,
                                const std::vector<std::size_t>& targets,
                                std::size_t selected) {
    r::begin_bottom();
    r::line(14, 10, r::type::title, r::color::ink, "Forward to...", 292);
    if (targets.size() > kRows)
        r::line(306, 12, r::type::meta, r::color::dim,
                std::to_string(std::min(selected, targets.size() - 1) + 1) + " / " +
                    std::to_string(targets.size()),
                60, C2D_AlignRight);
    r::line(14, 33, r::type::meta, r::color::dim,
            "Forwarding: " + source_preview(source), 288);
    r::stroke(14, 55, 306, 55, 1, r::color::border);

    if (targets.empty()) {
        r::centered(r::surface_width() / 2, 103, r::type::body, r::color::muted,
                    "No chat can receive this", 280);
        r::centered(r::surface_width() / 2, 125, r::type::secondary, r::color::dim,
                    "Read-only channels and this chat itself are not offered.",
                    288);
        r::footer();
        r::key_hint(8, "B", "Back");
        return;
    }

    const std::size_t safe_selected = std::min(selected, targets.size() - 1);
    const std::size_t first = r::page_first(safe_selected, targets.size(),
                                            kRows);
    for (std::size_t row = 0; row < kRows && first + row < targets.size();
         ++row) {
        const std::size_t target_pos = first + row;
        const std::size_t dialog_index = targets[target_pos];
        if (dialog_index >= model.dialogs.size()) continue;
        const Dialog& dialog = model.dialogs[dialog_index];
        const float y = 64.0f + row * 43.0f;
        const bool focused = target_pos == safe_selected;
        const u32 fill = focused ? r::color::blue : r::color::panel_high;
        const u32 ink = focused ? r::color::white : r::color::ink;
        r::rounded(12, y, 296, 38, 10, fill);
        if (dialog.kind == DialogKind::Saved) {
            r::avatar_saved(33, y + 19, 13);
        } else {
            r::dialog_avatar(model, dialog, 33, y + 19, 13);
        }
        r::line(54, y + 7, r::type::body, ink, dialog.title, 208);
        r::line(54, y + 22, r::type::meta,
                focused ? r::color::outgoing_meta : r::color::dim,
                dialog_kind(dialog), 208);
        if (focused) r::icon(r::Icon::Send, 286, y + 19, 11, r::color::white,
                             r::color::blue);
    }

    r::footer();
    float x = r::key_hint(8, "A", "Forward");
    x = r::key_hint(x, "B", "Back");
    r::key_hint(x, "U/D", "Move");
}

}  // namespace tg3ds::ui
