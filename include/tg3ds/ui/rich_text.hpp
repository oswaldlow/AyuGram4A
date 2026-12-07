#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tg3ds/model.hpp"
#include "tg3ds/ui/text_layout.hpp"

namespace tg3ds::ui {

// A drawable custom emoji gets a fixed inline box rather than borrowing the
// width of its alt glyph. This keeps text wrapping stable when a WebP preview
// or downloaded TGS arrives after the message body first painted from cache.
constexpr float kInlineCustomEmojiWidth = 14.0f;

enum TextStyle : std::uint16_t {
    TextRegular = 0, TextBold = 1, TextItalic = 2, TextUnderline = 4,
    TextStrike = 8, TextMono = 16, TextSpoiler = 32, TextQuote = 64,
    TextPre = 128, TextLink = 256,
};

struct RichTextRun {
    std::string text;
    // Signed Telegram document ids are opaque. Zero means ordinary text.
    std::int64_t custom_emoji_id = 0;
    bool drawable_custom_emoji = false;
    std::uint16_t style = TextRegular;
    float width = 0;
};

struct RichTextLine {
    std::vector<RichTextRun> runs;
    float width = 0.0f;
    float indent = 0;
    std::uint16_t block_style = TextRegular;
    std::size_t block = 0;
    bool collapsed_quote = false;
};

// Presentation only: never modify the cached/network text or its entities.
bool message_has_spoiler(const Message& message);
bool message_has_collapsed_quote(const Message& message);
std::string spoiler_safe_text(const std::string& text,
                              const std::vector<MessageEntity>& entities);
inline std::string spoiler_safe_text(const Message& message) {
    return spoiler_safe_text(message.text, message.entities);
}

class MessageRevealState {
public:
    bool revealed(const Message& message) const;
    void toggle(const Message& message);
    void clear() { if (!entries_.empty()) { entries_.clear(); ++revision_; } }
    std::uint64_t revision() const { return revision_; }
private:
    std::uint64_t revision_ = 0;
    std::vector<std::pair<std::int64_t, std::uint64_t>> entries_;
};

// Retains full metrics for the history, but rich rows only for a small working
// set. Long messages remain complete instead of imposing a line-count limit.
class RichTextDocumentCache {
public:
    static constexpr std::size_t kRowCacheBytes = 256U * 1024U;
    static constexpr std::size_t kRowCacheMessages = 8;
    const std::vector<RichTextLine>& lines(
        std::size_t index, const Message& message,
        const std::vector<CustomEmojiAsset>& assets,
        std::uint64_t revision, const TextMeasure& measure,
        float text_size, float max_width, bool expand_quotes = false,
        std::uint64_t document_epoch = 0);
    std::size_t line_count(std::size_t index, const Message& message,
                           const std::vector<CustomEmojiAsset>& assets,
                           std::uint64_t revision, const TextMeasure& measure,
                           float text_size, float max_width, bool expand_quotes = false,
                           std::uint64_t document_epoch = 0);
    std::size_t cached_row_bytes() const;
    std::size_t cached_messages() const;
    float max_line_width(std::size_t index) const;
    void clear();

private:
    struct Entry {
        std::uint64_t signature = 0;
        std::uint64_t revision = 0;
        std::uint64_t used = 0;
        std::uint64_t checked_epoch = 0;
        std::uint64_t input_signature = 0;
        std::int64_t message_id = 0;
        std::size_t row_bytes = 0;
        bool has_custom_emoji = false;
        float text_size = 0;
        float width = 0;
        float max_line_width = 0;
        std::size_t count = 0;
        bool expanded_quotes = false;
        bool valid = false;
        bool rows_cached = false;
        std::vector<RichTextLine> rows;
    };
    std::vector<Entry> entries_;
    std::vector<std::size_t> row_indices_;
    std::size_t row_bytes_ = 0;
    std::uint64_t clock_ = 0;
    Entry& inspect(std::size_t index, const Message& message, std::uint64_t epoch);
    bool valid(std::size_t index, std::uint64_t signature,
                std::uint64_t revision, float text_size, float width, bool expand_quotes) const;
    void trim(std::size_t protected_index);
};

// Looks up one already-resolved document. The controller fills this only for
// custom emoji referenced by the visible conversation, never from a global
// sticker scan.
const CustomEmojiAsset* find_custom_emoji_asset(
    const std::vector<CustomEmojiAsset>& assets, std::int64_t document_id);

// Returns true when a safe static image can be drawn. Static WebP may use its
// complete cached file; animated TGS/WebM enters an image run only when
// Telegram supplied a separately decodable thumbnail. Animation is never
// misrepresented as a decodable full image.
bool is_static_custom_emoji(const CustomEmojiAsset& asset);

// A complete, atomically cached TGS can use the same bounded renderer as an
// animated sticker. WebM deliberately remains on its static thumbnail/alt
// preview path.
bool is_animated_custom_emoji(const CustomEmojiAsset& asset);
bool is_drawable_custom_emoji(const CustomEmojiAsset& asset);

// Builds bounded rich lines from Telegram UTF-16 entity ranges. Invalid or
// overlapping metadata falls back to the original UTF-8 text; it cannot split
// an astral codepoint or blank a message.
std::vector<RichTextLine> layout_message_rich_text(
    const TextMeasure& measure, const Message& message,
    const std::vector<CustomEmojiAsset>& assets, float text_size,
    float max_width, std::size_t max_lines, bool expand_quotes = false);

}  // namespace tg3ds::ui
