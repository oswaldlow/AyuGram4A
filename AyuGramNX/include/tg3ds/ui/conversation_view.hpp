#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>
#include <utility>

#include "tg3ds/model.hpp"
#include "tg3ds/ui/draft_editor.hpp"
#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/ui/photo_viewport.hpp"

namespace tg3ds::ui {

inline bool conversation_shows_author(const AppModel& model,
                                      const Message& message) {
    return !message.outgoing && !message.service &&
           (model.active_topic_id > 0 ||
            (model.selected_dialog < model.dialogs.size() &&
             model.dialogs[model.selected_dialog].kind == DialogKind::Group));
}

// Date separators the way Telegram labels them: Today, Yesterday, then the
// day and month, with the year only for other years.
inline std::string conversation_date_label(std::int32_t timestamp, std::time_t now) {
    if (timestamp <= 0) return {};
    const std::time_t value = timestamp;
    const std::tm* local_ptr = std::localtime(&value);
    if (local_ptr == nullptr) return {};
    const std::tm local = *local_ptr;
    const std::tm* today_ptr = std::localtime(&now);
    if (today_ptr == nullptr) return {};
    const std::tm today = *today_ptr;
    if (local.tm_year == today.tm_year && local.tm_yday == today.tm_yday) return "Today";
    const std::time_t yesterday = now - 86400;
    const std::tm* yesterday_ptr = std::localtime(&yesterday);
    if (yesterday_ptr != nullptr && local.tm_year == yesterday_ptr->tm_year &&
        local.tm_yday == yesterday_ptr->tm_yday)
        return "Yesterday";
    char label[32] = {};
    const char* format = local.tm_year == today.tm_year ? "%d %B" : "%d %B %Y";
    if (std::strftime(label, sizeof(label), format, &local) == 0) return {};
    std::string text(label);
    if (text.size() > 1 && text[0] == '0') text.erase(0, 1);
    return text;
}
inline std::string conversation_date_label(std::int32_t timestamp) {
    return conversation_date_label(timestamp, std::time(nullptr));
}

// Geometry is shared by input and rendering so a scroll offset is measured in
// the same retained, variable-height document that is drawn on the top screen.
// `offsets` are content coordinates below the edge row, not screen y values.
struct ConversationMetrics {
    float content_top = 0.0f;
    float viewport = 0.0f;
    float total = 0.0f;
    std::vector<float> offsets;
    std::vector<float> heights;
    std::vector<std::string> dates;
    // Index of the first unread message when a divider row precedes it.
    std::size_t unread_index = static_cast<std::size_t>(-1);
};

// Shared by card rendering and impression reporting. Only the complete body
// text must fit in the viewport; media and the CTA are deliberately excluded.
struct SponsoredCardGeometry {
    float text_top = 44.0f;
    float text_bottom = 44.0f;
    float media_top = 0.0f;
    float media_height = 0.0f;
    float button_top = 0.0f;
    float height = 0.0f;
};
inline SponsoredCardGeometry sponsored_card_geometry(std::size_t rows, bool media) {
    SponsoredCardGeometry g;
    g.text_bottom += static_cast<float>(rows ? rows : 1) * 16.0f;
    g.media_top = g.text_bottom + 6.0f;
    g.media_height = media ? 88.0f : 0.0f;
    g.button_top = g.media_top + g.media_height;
    g.height = g.button_top + 38.0f;
    return g;
}
inline bool sponsored_text_visible(float offset, const SponsoredCardGeometry& g,
                                    float scroll, float viewport) {
    return viewport > 0 && offset + g.text_top >= scroll &&
           offset + g.text_bottom <= scroll + viewport;
}
inline std::size_t latest_regular_message(const std::vector<Message>& messages) {
    for (std::size_t i = messages.size(); i > 0; --i)
        if (!messages[i-1].sponsored) return i-1;
    return 0;
}
inline float latest_regular_scroll(const std::vector<Message>& messages,
                                    const ConversationMetrics& metrics) {
    if (messages.empty() || metrics.offsets.empty()) return 0;
    const auto i = latest_regular_message(messages);
    if (messages[i].sponsored || i >= metrics.heights.size()) return 0;
    const float end = metrics.offsets[i] + metrics.heights[i] + 4.0f;
    return end > metrics.viewport ? end - metrics.viewport : 0;
}


// Wrapped rich lines are computed when a message's text/entities or resolved
// custom-emoji document revision changes, not every frame. Measuring is cheap
// once the glyph cache is warm, but re-wrapping a whole conversation sixty
// times a second still burns the ARM11 for nothing.
class MessageLayoutCache {
public:
    static constexpr float kWrapWidth = 272.0f;

    const std::vector<RichTextLine>& lines(
        std::size_t index, const Message& message,
        const std::vector<CustomEmojiAsset>& custom_emoji_assets,
        std::uint64_t custom_emoji_revision, std::uint64_t document_epoch = 0);
    std::size_t line_count(
        std::size_t index, const Message& message,
        const std::vector<CustomEmojiAsset>& custom_emoji_assets,
        std::uint64_t custom_emoji_revision, std::uint64_t document_epoch = 0);
    void clear();
    const ConversationMetrics& metrics(const AppModel& model);
    // "Unread messages" divider above this message id (0 = none). Set when a
    // chat with unread messages opens; the row stays until the chat closes.
    void set_unread_divider(std::int32_t message_id) { unread_divider_id_ = message_id; }
    std::int32_t unread_divider() const { return unread_divider_id_; }
    std::uint64_t geometry_rebuilds() const { return geometry_rebuilds_; }
    float max_line_width(std::size_t index) const { return cache_.max_line_width(index); }
    MessageRevealState spoilers;
    MessageRevealState quotes;

private:
    RichTextDocumentCache cache_;
    ConversationMetrics metrics_;
    const AppModel* metrics_owner_ = nullptr;
    std::uint64_t metrics_revision_ = 0, metrics_emoji_revision_ = 0, metrics_quote_revision_ = 0;
    std::int32_t unread_divider_id_ = 0, metrics_unread_id_ = 0;
    std::int64_t metrics_account_ = 0, metrics_dialog_ = 0;
    std::int32_t metrics_topic_ = 0;
    bool metrics_group_ = false;
    bool metrics_uses_custom_emoji_ = false;
    std::uint64_t geometry_rebuilds_ = 0;

};

const ConversationMetrics& measure_conversation(const AppModel& model,
                                          MessageLayoutCache& layout);
// Half-open range including partial bubbles. A small margin can include date
// separators/prefetch without scanning messages outside the visible window.
std::pair<std::size_t, std::size_t> conversation_visible_range(
    const ConversationMetrics& metrics, float scroll, float margin = 0);
float conversation_scroll_max(const AppModel& model,
                              MessageLayoutCache& layout);

// `unseen_below` is the number of messages that arrived below the reader
// while it was looking further up; it drives the "new messages" pill instead
// of yanking the viewport down.
void draw_conversation_top(const AppModel& model, MessageLayoutCache& layout,
                           std::size_t focused_message,
                           float scroll,
                           std::size_t unseen_below, bool show_sponsored = true);
void draw_conversation_bottom(const AppModel& model,
                              std::size_t focused_message,
                              const DraftMap& drafts,
                              const std::string& playback_status = {},
                              bool status_is_error = true);
void draw_photo_viewer_top(const AppModel& model, const Message& message, PhotoViewport& viewport);
void draw_photo_viewer_bottom(const Message& message, const PhotoViewport& viewport);
void draw_recovery_bottom(const Message& message, std::size_t choice);

}  // namespace tg3ds::ui
