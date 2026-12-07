#include "tg3ds/ui/attachment_view.hpp"

#include <algorithm>
#include <citro2d.h>

#include "tg3ds/model.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/render.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

constexpr float kListTop = 43.0f;
constexpr float kListRow = 31.0f;
constexpr std::size_t kVisibleRows = 5;

std::string format_size(std::int64_t bytes) {
    if (bytes < 1024) return std::to_string(bytes) + " B";
    const std::int64_t kib = (bytes + 1023) / 1024;
    if (kib < 1024) return std::to_string(kib) + " KB";
    const std::int64_t tenths = (bytes * 10 + 512 * 1024) / (1024 * 1024);
    return std::to_string(tenths / 10) + "." +
           std::to_string(tenths % 10) + " MB";
}

Message preview_message(const app::upload::SourceFile& source) {
    Message message;
    message.id = 0;
    message.media.kind = MediaKind::Photo;
    message.media.local_path = source.path;
    message.media.size = source.size;
    message.media.transfer_state = MediaTransferState::Ready;
    return message;
}

void draw_source_top(const app::upload::SourceFile& source, bool as_photo,
                     const std::string& heading) {
    r::begin_top();
    r::line(12, 7, r::type::title, r::color::ink, heading, 300);
    r::line((r::surface_width() - 12), 9, r::type::meta, r::color::dim,
            format_size(source.size), 80, C2D_AlignRight);
    if (as_photo) {
        r::rounded(12, 30, 376, 164, 8, r::color::panel);
        const Message message = preview_message(source);
        if (!draw_media_full(message, 16, 34, 368, 156)) {
            r::icon(r::Icon::Picture, 200, 95, 34, r::color::dim,
                    r::color::panel);
            r::centered(r::surface_width() / 2, 124, r::type::secondary, r::color::muted,
                        "Preview unavailable", 280);
        }
    } else {
        r::rounded(54, 48, 292, 126, 10, r::color::panel);
        r::rounded(76, 69, 52, 52, 12, r::color::border);
        r::icon(r::Icon::File, 102, 95, 25, r::color::ink,
                r::color::border);
        r::line(145, 73, r::type::body, r::color::ink, source.name, 176);
        r::line(145, 96, r::type::meta, r::color::muted,
                source.mime_type, 176);
        r::line(145, 116, r::type::meta, r::color::dim,
                format_size(source.size), 176);
    }
    r::line(12, 205, r::type::body, r::color::ink, source.name, 376);
}

}  // namespace

void draw_attachment_picker_top(
    const std::vector<app::upload::SourceFile>& sources,
    const std::vector<std::size_t>& visible, std::size_t selected,
    bool photos) {
    if (selected < visible.size() && visible[selected] < sources.size()) {
        draw_source_top(sources[visible[selected]], photos,
                        photos ? "Choose a photo" : "Choose a file");
        return;
    }
    r::begin_top();
    r::centered(r::surface_width() / 2, 83, r::type::hero, r::color::ink,
                photos ? "No photos found" : "No files found", 280);
    r::centered(r::surface_width() / 2, 118, r::type::body, r::color::muted,
                photos ? "Camera photos appear here automatically"
                       : "Copy files to /3ds/telegram-3ds/uploads",
                290);
}

void draw_attachment_picker_bottom(
    const std::vector<app::upload::SourceFile>& sources,
    const std::vector<std::size_t>& visible, std::size_t selected,
    bool photos, const std::string& error) {
    r::begin_bottom();
    r::rounded(10, 8, 145, 27, 7,
               photos ? r::color::blue : r::color::panel_high);
    r::centered(82.5f, 14, r::type::secondary,
                photos ? r::color::white : r::color::muted, "Photos", 137);
    r::rounded(165, 8, 145, 27, 7,
               photos ? r::color::panel_high : r::color::blue);
    r::centered(237.5f, 14, r::type::secondary,
                photos ? r::color::muted : r::color::white, "Files", 137);

    if (visible.empty()) {
        // The lower screen is where the thumb is: it must not be a blank
        // panel while only the upper screen explains why the list is empty.
        r::rounded(10, 55, 300, 128, 10, r::color::panel);
        r::icon(photos ? r::Icon::Picture : r::Icon::File, 160, 96, 22,
                r::color::blue, r::color::panel);
        r::centered(r::surface_width() / 2, 122, r::type::body, r::color::muted,
                    photos ? "No photos found" : "No files found", 260);
        r::centered(r::surface_width() / 2, 144, r::type::secondary, r::color::dim,
                    photos ? "Camera photos appear here automatically"
                           : "Copy files to /3ds/telegram-3ds/uploads",
                    280);
        if (!error.empty())
            r::line(10, 199, r::type::meta, r::color::danger, error, 300);
        r::footer();
        // A previews and Up/Down moves through a list that is not there.
        float empty_x = r::key_hint(8, "B", "Back");
        r::key_hint(empty_x, "X", photos ? "Files" : "Stickers");
        return;
    }
    const std::size_t first = selected < kVisibleRows
                                  ? 0
                                  : selected - kVisibleRows + 1;
    for (std::size_t row = 0; row < kVisibleRows && first + row < visible.size();
         ++row) {
        const std::size_t item = first + row;
        if (visible[item] >= sources.size()) continue;
        const app::upload::SourceFile& source = sources[visible[item]];
        const float y = kListTop + row * kListRow;
        if (item == selected) {
            r::rounded(8, y, 304, 28, 7, r::color::panel_high);
        }
        r::rounded(14, y + 3, 22, 22, 6, r::color::border);
        r::icon(photos ? r::Icon::Picture : r::Icon::File, 25, y + 14, 11,
                r::color::ink, r::color::border);
        r::line(44, y + 4, r::type::secondary,
                item == selected ? r::color::ink : r::color::muted,
                source.name, 202);
        r::line(302, y + 5, r::type::meta, r::color::dim,
                format_size(source.size), 52, C2D_AlignRight);
    }
    if (!error.empty()) {
        r::line(10, 199, r::type::meta, r::color::danger, error, 300);
    }
    r::footer();
    float x = r::key_hint(8, "A", "Preview");
    x = r::key_hint(x, "B", "Back");
    x = r::key_hint(x, "X", photos ? "Files" : "Stickers");
    r::key_hint(x, "U/D", "Move");
}

void draw_attachment_preview_top(const app::upload::SourceFile& source,
                                 bool as_photo) {
    draw_source_top(source, as_photo,
                    as_photo ? "Photo preview" : "File preview");
}

void draw_attachment_preview_bottom(const app::upload::SourceFile& source,
                                    bool as_photo,
                                    const std::string& caption) {
    r::begin_bottom();
    r::line(12, 10, r::type::title, r::color::ink,
            as_photo ? "Send photo" : "Send file", 220);
    r::line(306, 13, r::type::meta, r::color::dim,
            format_size(source.size), 74, C2D_AlignRight);
    r::rounded(10, 39, 300, 54, 8, r::color::panel);
    r::icon(as_photo ? r::Icon::Picture : r::Icon::File, 31, 66, 16,
            r::color::blue, r::color::panel);
    r::line(52, 49, r::type::body, r::color::ink, source.name, 244);
    r::line(52, 71, r::type::meta, r::color::muted, source.mime_type, 244);

    r::line(12, 106, r::type::meta, r::color::dim, "Caption", 100);
    r::rounded(10, 123, 300, 52, 8, r::color::panel_high);
    if (caption.empty()) {
        r::line(20, 142, r::type::body, r::color::dim, "No caption", 280);
    } else {
        const std::vector<std::string> lines =
            r::wrap(caption, r::type::body, 280, 3);
        for (std::size_t index = 0; index < lines.size(); ++index) {
            r::line(20, 130 + index * 16, r::type::body, r::color::ink,
                    lines[index], 280);
        }
    }
    // The strip above the footer was an invisible pair of buttons: tapping
    // it went back or sent, with nothing drawn to say so.
    // Plain buttons over a footer that names their keys, as on the call and
    // profile screens: the button says what it does, the chip says which key.
    // Badges belong to the screens whose keys the footer cannot carry.
    r::rounded(10, 182, 146, 30, 9, r::color::panel_high);
    r::centered(83, 190, r::type::body, r::color::ink, "Back", 138);
    r::rounded(164, 182, 146, 30, 9, r::color::blue);
    r::centered(237, 190, r::type::body, r::color::white,
                as_photo ? "Send photo" : "Send file", 138);
    r::footer();
    float x = r::key_hint(8, "B", "Back");
    r::key_hint(x, "Y", "Send");
}

}  // namespace tg3ds::ui
