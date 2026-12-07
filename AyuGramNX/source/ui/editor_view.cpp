#include "tg3ds/ui/editor_view.hpp"

#include <citro2d.h>

#include <algorithm>
#include <cmath>
#include <string>

#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/text_layout.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

float editor_width(void*, float size, const std::string& text) {
    return r::text_width(size, text);
}

const TextMeasure kEditorMeasure{nullptr, editor_width};

struct RowLayout {
    float key_w;
    float left;
};

RowLayout row_layout(const KeyboardGeometry& geometry, std::size_t count) {
    const float available = 312.0f - geometry.gap * static_cast<float>(count - 1);
    const float key_w = std::min(geometry.max_key_w, available / count);
    const float total = key_w * count + geometry.gap * (count - 1);
    return {key_w, (320.0f - total) / 2.0f};
}

float controls_left(const KeyboardGeometry& geometry) {
    float total = geometry.gap *
                  static_cast<float>(geometry.control_w.size() - 1);
    for (const float w : geometry.control_w) total += w;
    return (320.0f - total) / 2.0f;
}

void draw_key(float x, float y, float w, float h, bool focused, bool light,
              float radius) {
    u32 fill = light ? r::color::keyboard_key : r::color::panel_high;
    if (focused) fill = r::color::blue;
    r::rounded(x, y, w, h, radius, fill);
}

u32 key_ink(bool focused, bool light) {
    if (focused) return r::color::white;
    return light ? r::color::keyboard_ink : r::color::ink;
}

void draw_emoji_category_tabs(const DraftEditor& editor, bool light) {
    constexpr float kTop = 80.0f;
    constexpr float kHeight = 17.0f;
    constexpr float kLeft = 4.0f;
    constexpr float kCellWidth = 312.0f / DraftEditor::kEmojiCategories;
    for (std::size_t category = 0;
         category < DraftEditor::kEmojiCategories; ++category) {
        const bool selected = editor.emoji_category() == category;
        const u32 fill = selected
                             ? r::color::blue
                             : (light ? C2D_Color32(238, 238, 241, 255)
                                      : r::color::panel_high);
        const float x = kLeft + category * kCellWidth;
        r::rounded(x, kTop, kCellWidth - 2.0f, kHeight, 3.0f, fill);
        r::centered(x + (kCellWidth - 2.0f) / 2.0f, kTop + 1.0f,
                    r::type::body, key_ink(selected, light),
                    DraftEditor::emoji_category_icon(category),
                    kCellWidth - 5.0f);
    }
}

void draw_keyboard(const DraftEditor& editor, bool search) {
    const bool emoji_picker = !search && editor.emoji_picker_active();
    const KeyboardGeometry g = keyboard_geometry(search, emoji_picker);
    const bool light = !search;
    const float radius = light ? 3.0f : 6.0f;
    if (emoji_picker) draw_emoji_category_tabs(editor, light);
    for (std::size_t row = 0; row < DraftEditor::kTextRows; ++row) {
        const std::size_t count = editor.row_length(row);
        if (count == 0) continue;
        const RowLayout layout = row_layout(g, count);
        const float y = g.top + row * (g.key_h + g.gap);
        for (std::size_t column = 0; column < count; ++column) {
            const bool focused = editor.focus_row() == row &&
                                 editor.focus_column() == column;
            const float x = layout.left + column * (layout.key_w + g.gap);
            draw_key(x, y, layout.key_w, g.key_h, focused, light, radius);
            if (emoji_picker) {
                const float pixels = std::floor(std::min(g.key_h, layout.key_w) - 2);
                draw_text(std::round(x + layout.key_w / 2.0f),
                          std::round(y + (g.key_h - pixels) / 2.0f),
                          pixels / emoji_em_units(), key_ink(focused, light),
                          editor.key_label(row, column), C2D_AlignCenter);
            } else {
                r::centered(x + layout.key_w / 2.0f, y + (g.key_h - 16) / 2.0f + 1,
                            r::type::body, key_ink(focused, light),
                            editor.key_label(row, column), layout.key_w - 2);
            }
        }
    }

    float x = controls_left(g);
    for (std::size_t index = 0; index < g.control_w.size(); ++index) {
        const bool focused = editor.focus_row() == DraftEditor::kTextRows &&
                             editor.focus_column() == index;
        const float w = g.control_w[index];
        const bool case_disabled = index == 1 && !editor.case_available();
        u32 fill = light ? C2D_Color32(238, 238, 241, 255) : r::color::panel;
        if (index == 2) fill = light ? C2D_Color32(238, 238, 241, 255) : r::color::key;
        if (case_disabled)
            fill = light ? C2D_Color32(230, 230, 233, 255) : r::color::panel_high;
        if (focused) fill = r::color::blue;
        r::rounded(x, g.control_y, w, g.control_h, light ? 3.0f : 7.0f, fill);
        const u32 ink = case_disabled && !focused
                            ? (light ? C2D_Color32(150, 153, 161, 255)
                                     : r::color::dim)
                            : key_ink(focused, light);
        const float cy = g.control_y + g.control_h / 2.0f;
        switch (index) {
            case 0:
                r::centered(x + w / 2.0f, g.control_y + (g.control_h - 14) / 2.0f,
                            r::type::secondary, ink, editor.layout_label(), w - 4);
                break;
            case 1:
                r::centered(x + w / 2.0f,
                            g.control_y + (g.control_h - 14) / 2.0f,
                            r::type::secondary, ink, editor.case_label(), w - 4);
                break;
            case 2:
                r::centered(x + w / 2.0f,
                            g.control_y + (g.control_h - 12) / 2.0f,
                            r::type::tiny, ink, editor.space_label(), w - 8);
                break;
            case 3:
                r::icon(r::Icon::Backspace, x + w / 2.0f, cy, 11, ink,
                        focused ? r::color::blue : fill);
                break;
            default:
                r::icon(r::Icon::Return, x + w / 2.0f, cy, 11, ink);
                break;
        }
        x += w + g.gap;
    }
}

std::string masked_text_with_cursor(const DraftEditor& editor) {
    std::string result;
    const std::size_t count = editor.character_count();
    result.reserve(count + 1);
    for (std::size_t index = 0; index <= count; ++index) {
        if (index == editor.cursor()) result.push_back('|');
        if (index == count) break;
        result.push_back('*');
    }
    return result;
}

}  // namespace

KeyboardGeometry keyboard_geometry(bool search, bool emoji_picker) {
    if (search) {
        return KeyboardGeometry{64.0f, 21.0f, 3.0f, 29.0f, 160.0f, 22.0f,
                                {{36.0f, 36.0f, 132.0f, 34.0f, 34.0f}}};
    }
    if (emoji_picker) {
        // Three 26px rows fit below categories and above the control row.
        // Emoji occupy 24px instead of inheriting the 12px body text size.
        return KeyboardGeometry{100.0f, 26.0f, 2.0f, 30.0f, 184.0f, 23.0f,
                                {{36.0f, 36.0f, 132.0f, 34.0f, 34.0f}}};
    }
    return KeyboardGeometry{80.0f, 23.0f, 3.0f, 31.0f, 184.0f, 23.0f,
                            {{36.0f, 36.0f, 132.0f, 34.0f, 34.0f}}};
}

bool keyboard_hit(const DraftEditor& editor, bool search, int px, int py,
                  std::size_t& row, std::size_t& column) {
    const bool emoji_picker = !search && editor.emoji_picker_active();
    const KeyboardGeometry g = keyboard_geometry(search, emoji_picker);
    const float fx = static_cast<float>(px);
    const float fy = static_cast<float>(py);
    if (emoji_picker && fy >= 80.0f && fy < 97.0f && fx >= 4.0f &&
        fx < 316.0f) {
        const std::size_t category = static_cast<std::size_t>((fx - 4.0f) / (312.0f / DraftEditor::kEmojiCategories));
        if (category < DraftEditor::kEmojiCategories) {
            row = DraftEditor::kEmojiCategoryRow;
            column = category;
            return true;
        }
    }
    for (std::size_t r_index = 0; r_index < DraftEditor::kTextRows; ++r_index) {
        const float y = g.top + r_index * (g.key_h + g.gap);
        if (fy < y || fy >= y + g.key_h) continue;
        const std::size_t count = editor.row_length(r_index);
        if (count == 0) return false;
        const RowLayout layout = row_layout(g, count);
        if (fx < layout.left) return false;
        const std::size_t index = static_cast<std::size_t>(
            (fx - layout.left) / (layout.key_w + g.gap));
        if (index >= count) return false;
        const float key_left = layout.left + index * (layout.key_w + g.gap);
        if (fx >= key_left + layout.key_w) return false;
        row = r_index;
        column = index;
        return true;
    }
    if (fy >= g.control_y && fy < g.control_y + g.control_h) {
        float x = controls_left(g);
        for (std::size_t index = 0; index < g.control_w.size(); ++index) {
            if (fx >= x && fx < x + g.control_w[index]) {
                row = DraftEditor::kTextRows;
                column = index;
                return true;
            }
            x += g.control_w[index] + g.gap;
        }
    }
    return false;
}

void draw_editor_bottom(const DraftEditor& editor, bool search_mode,
                        const std::string& recipient, std::size_t result_count,
                        bool can_send, const std::string& status,
                        const std::string& reply_author,
                        bool editing_message, bool server_searching,
                        bool native_input, const RecentEmoji& recent, bool status_is_error) {
    r::begin_bottom();
    if (search_mode) {
        r::rounded(10, 8, 300, 32, 16, r::color::panel_high);
        r::icon(r::Icon::Search, 27, 24, 11, r::color::dim);
        // In-conversation search reuses this chrome: recipient carries its
        // own placeholder and the footer says what Y/A really do there.
        const bool conversation_search = !recipient.empty();
        if (editor.text().empty()) {
            r::line(38, 16, r::type::body, r::color::dim,
                    conversation_search ? recipient : "Search dialogs and contacts", 230);
        } else {
            const TextViewport viewport = editor_text_viewport(
                kEditorMeasure, editor.text(), editor.cursor(),
                r::type::body, 230, 1);
            r::line(38, 16, r::type::body, r::color::ink,
                    viewport.lines.empty() ? "" : viewport.lines.front(), 230);
            r::rounded(280, 15, 18, 18, 9, r::color::key);
            r::icon(r::Icon::Cross, 289, 24, 8, r::color::ink);
            const std::string count =
                std::to_string(result_count) +
                (result_count == 1 ? " result" : " results");
            r::line(16, 44, r::type::meta, r::color::dim, count, 130);
            if (server_searching) {
                r::line(304, 44, r::type::meta, r::color::blue,
                        "Searching Telegram...", 160, C2D_AlignRight);
            }
        }
        draw_keyboard(editor, true);
        r::footer();
        if (conversation_search) {
            float x = r::key_hint(8, "Y", "Search");
            x = r::key_hint(x, "A", native_input ? "Keyboard" : "Type");
            x = r::key_hint(x, "B", "Back");
            r::key_hint(x, "X", "Layout");
            return;
        }
        float x = r::key_hint(8, "A", "Open");
        x = r::key_hint(x, "B", "Back");
        x = r::key_hint(x, "SELECT", "Clear");
        r::key_hint(x, "X", "Layout");
        return;
    }

    r::rect(0, 0, 320, 240, r::color::keyboard);
    const std::string title = editing_message
                                  ? "Edit message"
                                  : (reply_author.empty()
                                         ? (recipient.empty()
                                                ? "Message"
                                                : "Message to " + recipient)
                                         : "Replying to " + reply_author);
    r::line(8, 1, r::type::tiny, C2D_Color32(122, 124, 132, 255), title, 230);
    if (!status.empty()) {
        // "Ready"/"Draft saved" are not failures: keep red for real errors.
        r::line(312, 1, r::type::tiny,
                status_is_error ? r::color::danger : C2D_Color32(122, 124, 132, 255), status, 150,
                C2D_AlignRight);
    } else if (editor.utf16_length() >
               static_cast<std::int32_t>(DraftEditor::kMaxCharacters) - 300) {
        // Telegram's limit is 4096 UTF-16 units, not code points: emoji count
        // double, and keys stop inserting silently once the limit is reached.
        const auto units = editor.utf16_length();
        const bool full = units >= static_cast<std::int32_t>(DraftEditor::kMaxCharacters);
        r::line(312, 1, r::type::tiny, r::color::danger,
                full ? std::string("Message limit reached") : std::to_string(units) + " / 4096",
                150, C2D_AlignRight);
    } else if (editor.emoji_picker_active()) {
        const std::string picker_hint =
            std::string("L/R ") +
            DraftEditor::emoji_category_label(editor.emoji_category()) +
            "  Page " + std::to_string(editor.emoji_page() + 1) + "/" +
            std::to_string(editor.emoji_page_count());
        r::line(312, 1, r::type::tiny, C2D_Color32(122, 124, 132, 255),
                picker_hint, 150, C2D_AlignRight);
    } else {
        // Two tokens, like the key caps below it, instead of the app's only
        // "key: verb" hint.
        r::line(312, 1, r::type::tiny, C2D_Color32(122, 124, 132, 255),
                "L+R  Format", 90, C2D_AlignRight);
    }

    r::rounded(6, 13, 308, 64, 4, r::color::white);
    const TextViewport viewport = editor_text_viewport(
        kEditorMeasure, editor.text(), editor.cursor(), r::type::body, 292, 4);
    const auto lines = editor.text().empty()
                           ? std::vector<std::string>{"Write a message"}
                           : viewport.lines;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        r::line(15, 17 + i * 15, r::type::body,
                editor.text().empty() ? C2D_Color32(150, 153, 161, 255)
                                      : r::color::keyboard_ink,
                lines[i], 292);
    }
    if (viewport.total_lines > 4) {
        constexpr float track = 54.0f;
        const float thumb = std::max(5.0f, track * 4.0f / viewport.total_lines);
        const float offset = (track - thumb) * viewport.first_line /
                             static_cast<float>(viewport.total_lines - 4);
        r::rounded(310, 17, 2, track, 1, C2D_Color32(221, 224, 231, 255));
        r::rounded(310, 17 + offset, 2, thumb, 1, r::color::blue);
    }

    if (native_input && !editor.emoji_picker_active()) {
        r::rounded(6,80,151,38,5,C2D_Color32(251,251,252,255));
        r::rounded(163,80,151,38,5,C2D_Color32(251,251,252,255));
        r::centered(81.5f,91,r::type::body,r::color::keyboard_ink,"A  Edit text",143);
        r::centered(238.5f,91,r::type::body,r::color::keyboard_ink,"R  Format",143);
        for(int i=0;i<2;++i) {
            r::rounded(6+i*157,124,151,30,5,C2D_Color32(251,251,252,255));
            r::centered(81.5f+i*157,131,r::type::body,r::color::keyboard_ink,
                        i==0?"SELECT  Media":"X  Emoji",143);
        }
        r::line(8,157,r::type::tiny,r::color::keyboard_ink,"Recent emoji",150);
        if(recent.empty()) {
            r::centered(r::surface_width() / 2,180,r::type::secondary,r::color::keyboard_ink,
                        "Emoji you pick appear here",300);
        }
        for(std::size_t i=0;i<recent.size()&&i<kRecentEmojiLimit;++i) {
            const float x=6+i*39;
            r::rounded(x,171,35,31,4,C2D_Color32(251,251,252,255));
            draw_text(x+17,173,28.0f/emoji_em_units(),r::color::keyboard_ink,recent[i],C2D_AlignCenter);
        }
    } else {
        draw_keyboard(editor, false);
    }

    r::rounded(6, 207, 151, 28, 4, C2D_Color32(244, 244, 246, 255));
    r::centered(81.5f, 213, r::type::body, r::color::keyboard_ink,
                native_input ? "B  Back" : "B  Cancel",
                138);
    const bool ready = can_send && (!editing_message || editor.has_text());
    const char* action = editing_message ? "Y  Save"
                        : (editor.has_text() ? "Y  Send" : "Y  Record");
    r::rounded(163, 207, 151, 28, 4,
               ready ? r::color::blue : C2D_Color32(244, 244, 246, 255));
    r::centered(238.5f, 213, r::type::body,
                ready ? r::color::white : C2D_Color32(150, 153, 161, 255),
                action, 138);
}

void draw_auth_editor_bottom(const DraftEditor& editor,
                            const std::string& title,
                            const std::string& hint,
                            const std::string& status,
                            const std::string& detail,
                            bool masked, bool link_input) {
    r::begin_bottom();
    r::rect(0, 0, 320, 240, r::color::keyboard);
    r::line(8, 1, r::type::tiny, C2D_Color32(122, 124, 132, 255),
            link_input ? "Message link" : "Telegram login", 200);
    r::line(312, 1, r::type::tiny, r::color::dim, status, 130,
            C2D_AlignRight);
    r::rounded(6, 13, 308, 64, 4, r::color::white);
    r::line(15, 17, r::type::meta, C2D_Color32(110, 113, 122, 255), title,
            290);
    const std::string value = masked ? masked_text_with_cursor(editor)
                                     : editor.text_with_cursor_marker();
    r::line(15, 38, r::type::body,
            editor.text().empty() ? C2D_Color32(150, 153, 161, 255)
                                  : r::color::keyboard_ink,
            editor.text().empty() ? hint : value, 290);
    if (!detail.empty()) {
        const bool warning = status.find("Invalid") != std::string::npos ||
                             status.find("Password") != std::string::npos ||
                             status.find("failed") != std::string::npos ||
                             status.find("unavailable") != std::string::npos ||
                             status.find("Could not") != std::string::npos ||
                             status.find("wait") != std::string::npos;
        r::line(15, 58, r::type::meta,
                warning ? r::color::danger : C2D_Color32(110, 113, 122, 255),
                detail, 290);
    }
    draw_keyboard(editor, false);

    r::rounded(6, 207, 151, 28, 4, C2D_Color32(244, 244, 246, 255));
    r::centered(81.5f, 213, r::type::body, r::color::keyboard_ink,
                "B  Back", 138);
    const bool ready = editor.has_text();
    r::rounded(163, 207, 151, 28, 4,
               ready ? r::color::blue : C2D_Color32(244, 244, 246, 255));
    r::centered(238.5f, 213, r::type::body,
                ready ? r::color::white : C2D_Color32(150, 153, 161, 255),
                link_input ? "Y  Apply link" : "Y  Continue", 138);
}

}  // namespace tg3ds::ui
