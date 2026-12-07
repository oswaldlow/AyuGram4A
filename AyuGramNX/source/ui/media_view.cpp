#include "tg3ds/ui/media_view.hpp"

#include <citro2d.h>

#include <cstdio>
#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/media_format.hpp"
#include "tg3ds/ui/media_renderer.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include <algorithm>

namespace tg3ds::ui {
namespace r = render;
namespace {
struct FileCache {
    std::string path;
    MediaTransferState state = MediaTransferState::Remote;
    std::int64_t transferred = -1;
    MediaFileInfo info;
};
FileCache g_file;
const MediaFileInfo& file_info(const Message& message) {
    const auto& m = message.media;
    if (g_file.path != m.local_path || g_file.state != m.transfer_state || g_file.transferred != m.transfer_bytes) {
        g_file.path = m.local_path; g_file.state = m.transfer_state; g_file.transferred = m.transfer_bytes;
        g_file.info = m.transfer_state == MediaTransferState::Ready ? inspect_media_file(m.local_path) : MediaFileInfo{};
    }
    return g_file.info;
}
std::string human_size(std::uint64_t bytes) {
    char text[32];
    if (bytes >= 1024ull * 1024 * 1024) std::snprintf(text, sizeof(text), "%.1f GB", bytes / 1073741824.0);
    else if (bytes >= 1024ull * 1024) std::snprintf(text, sizeof(text), "%.1f MB", bytes / 1048576.0);
    else if (bytes >= 1024) std::snprintf(text, sizeof(text), "%.0f KB", bytes / 1024.0);
    else std::snprintf(text, sizeof(text), "%llu B", static_cast<unsigned long long>(bytes));
    return text;
}
std::string transfer_label(const MessageMedia& m, const MediaFileInfo& file) {
    if (file.available) return "Saved on SD card";
    switch (m.transfer_state) {
        case MediaTransferState::Queued: return "Download queued";
        case MediaTransferState::Downloading:
            return "Downloading " + human_size(m.transfer_bytes) + " of " + human_size(m.transfer_total);
        case MediaTransferState::Failed: return "Download failed. Press A to retry.";
        case MediaTransferState::Ready: return "Saved file is missing. Download again.";
        default: return "Press A to download to SD card";
    }
}
float measure(void*, float size, const std::string& text) { return r::text_width(size, text); }
const std::vector<std::string>& detail_lines(const Message& message) {
    const auto& m = message.media;
    const auto& file = file_info(message);
    std::string text = "Name: " + (m.file_name.empty() ? std::string("Attachment") : m.file_name) +
        "\nFormat: " + (file.available ? std::string(media_format_name(file.format)) : m.mime_type) +
        "\nSize: " + human_size(static_cast<std::uint64_t>(file.available ? file.bytes : m.size)) + "\n" +
        transfer_label(m, file) + (m.transfer_error.empty() ? "" : "\nReason: " + m.transfer_error) +
        (file.available && !m.local_path.empty() ? "\nSaved to: " + m.local_path : std::string{});
    static std::string previous;
    static float font_width = 0;
    static std::vector<std::string> lines;
    const float current_width = r::text_width(r::type::secondary, "M");
    if (text != previous || current_width != font_width || lines.empty()) {
        previous = std::move(text); font_width = current_width;
        lines = wrap_verbatim_lines({nullptr, measure}, previous, r::type::secondary, 272);
    }
    return lines;
}
const char* action_name(MediaViewAction action, const Message& message) {
    switch (action) {
        case MediaViewAction::Download: return "Download";
        case MediaViewAction::PlayAudio: return audio_player_is_playing(message.media.local_path) ? "Stop audio" : "Play audio";
        case MediaViewAction::RestartAnimation: return "Restart animation";
        case MediaViewAction::None: return "Saved file details";
    }
    return "Saved file details";
}
}

MediaViewAction media_view_primary_action(const Message& message) {
    if (message.media.ttl_seconds != 0) return MediaViewAction::None;
    const auto& file = file_info(message);
    if (!file.available) {
        if (message.media.transfer_state == MediaTransferState::Queued ||
            message.media.transfer_state == MediaTransferState::Downloading) return MediaViewAction::None;
        return MediaViewAction::Download;
    }
    if (media_format_is_audio(file.format)) return MediaViewAction::PlayAudio;
    if (file.format == MediaFormat::Gif) return MediaViewAction::RestartAnimation;
    return MediaViewAction::None;
}

void draw_media_view_top(const Message& message, const std::string& status) {
    r::begin_top();
    if (message.media.ttl_seconds != 0) {
        r::centered(r::surface_width() / 2, 108, r::type::body, r::color::dim, "Self-destructing media", 360);
        r::centered(r::surface_width() / 2, 132, r::type::secondary, r::color::dim, "Open on your phone", 360);
        return;
    }
    const auto& file = file_info(message);
    const auto& m = message.media;
    r::line(12, 9, r::type::title, r::color::ink, m.file_name.empty() ? "Attachment" : m.file_name, 376);
    if (file.available && (file.format == MediaFormat::Gif || media_format_is_image(file.format)) &&
        draw_media_document_preview(message, 12, 34, 376, 181)) {
        r::line(12, 220, r::type::meta, r::color::dim, media_format_name(file.format), 376);
        return;
    }
    const bool playing = audio_player_is_playing(m.local_path);
    r::rounded(158, 48, 84, 68, 16, r::color::panel_high);
    r::icon(playing ? r::Icon::Pause : (media_format_is_audio(file.format) ? r::Icon::Play : r::Icon::File),
            200, 82, 30, r::color::blue, r::color::panel_high);
    std::string label = transfer_label(m, file);
    std::string detail = file.available ? status : m.transfer_error;
    if (file.available) {
        if (media_format_is_audio(file.format)) {
            label = playing ? "Playing audio" : "Ready to play";
            if (detail.empty()) detail = audio_player_error_for(m.local_path);
            if (!detail.empty() && !playing) label = "Playback stopped";
            if (detail.empty()) detail = std::string(media_format_name(file.format)) + "  |  A Play / Stop";
            r::rounded(60, 162, 280, 4, 2, r::color::panel_high);
            if (playing) r::rounded(60, 162, std::max(2.0f, 280 * audio_player_progress(m.local_path)), 4, 2, r::color::blue);
        } else if (media_document_preview_loading()) {
            label = "Opening preview";
            detail = "Preparing the image";
        } else {
            label = media_document_preview_error().empty() ? "Preview unavailable" : "Cannot display this file";
            if (detail.empty()) detail = media_document_preview_error().empty()
                ? std::string(media_format_name(file.format)) + ": playback not supported. File is saved on SD card."
                : media_document_preview_error();
        }
    }
    r::centered(r::surface_width() / 2, 126, r::type::title, r::color::ink, label, 372);
    const auto rows = r::wrap(detail.empty() ? "File name, format and size are on the lower screen." : detail,
                             r::type::secondary, 370, 3);
    for (std::size_t i = 0; i < rows.size(); ++i)
        r::centered(r::surface_width() / 2, 179 + i * 17, r::type::secondary, r::color::muted, rows[i], 370);
}

void draw_media_view_bottom(const Message& message, std::size_t first_line) {
    r::begin_bottom();
    r::line(12, 10, r::type::title, r::color::ink, "File details", 292);
    const auto& rows = detail_lines(message);
    const std::size_t maximum = rows.size() > kMediaViewVisibleLines ? rows.size() - kMediaViewVisibleLines : 0;
    const std::size_t first = std::min(first_line, maximum);
    r::rounded(12, 35, 296, 132, 10, r::color::panel_high);
    for (std::size_t i = 0; i < kMediaViewVisibleLines && first + i < rows.size(); ++i)
        r::line(20, 43 + i * 17, r::type::secondary, r::color::ink, rows[first + i], 272);
    if (maximum) {
        const float thumb = std::max(10.0f, 116.0f * kMediaViewVisibleLines / rows.size());
        r::rounded(300, 42, 2, 116, 1, r::color::faint);
        r::rounded(300, 42 + (116 - thumb) * first / maximum, 2, thumb, 1, r::color::blue);
    }
    const MediaViewAction action = media_view_primary_action(message);
    if (action != MediaViewAction::None) {
        // The key used to be typed into the label ("A  Download"); the same
        // badge the boot and photo screens use says it in one style.
        r::action_button(12, 176, 296, 36, 10, r::color::blue, r::color::white,
                         "A", action_name(action, message));
    } else {
        const auto& file = file_info(message);
        r::centered(r::surface_width() / 2, 186, r::type::secondary, r::color::muted,
                    file.available ? "Saved on SD card" : "Downloading", 290);
        // A queued or running download is the one state on this screen with
        // no button and no progress of its own.
        if (!file.available) r::waiting_dots(160, 206, r::color::blue);
    }
    r::footer();
    float x = r::key_hint(8, "B", "Back");
    if (maximum) r::key_hint(x, "U/D", "Details");
}
std::size_t media_view_line_count(const Message& message) { return detail_lines(message).size(); }
void close_media_view() { close_media_document_preview(); close_media_full(); g_file = {}; }
}  // namespace tg3ds::ui
