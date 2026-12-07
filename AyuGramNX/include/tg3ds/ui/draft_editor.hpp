#pragma once

#include "tg3ds/text_entity.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace tg3ds::ui {

enum class KeyboardLayout {
    Latin,
    Cyrillic,
    Symbols,
    Emoji,
};

// Telegram custom emoji are text entities, not standalone sticker messages.
// Keep their ranges in Telegram's UTF-16 coordinate system from the moment
// they enter the composer. `alt` is the exact ordinary emoji text covered by
// the range; Telegram ignores a custom-emoji entity when that text does not
// match the document's declared alt.
struct DraftEntity {
    std::int32_t offset = 0;
    std::int32_t length = 0;
    std::int64_t document_id = 0;
    std::string alt; // Custom emoji alt, or TextUrl/Pre payload.
    MessageEntityKind kind = MessageEntityKind::CustomEmoji;
    bool collapsed = false;
};

inline bool operator==(const DraftEntity& left, const DraftEntity& right) {
    return left.offset == right.offset && left.length == right.length &&
           left.document_id == right.document_id && left.alt == right.alt &&
           left.kind == right.kind && left.collapsed == right.collapsed;
}

struct DraftState {
    std::string text;
    std::size_t cursor = 0;
    KeyboardLayout layout = KeyboardLayout::Latin;
    std::vector<DraftEntity> entities;
    std::int32_t reply_to_message_id = 0;
};

using DraftMap = std::unordered_map<std::int64_t, DraftState>;

// Existing dialogs retain their original positive key. Topic drafts use a
// stable negative namespace so switching between two topics cannot surface or
// submit text that was written for the other thread.
inline std::int64_t draft_storage_key(std::int64_t dialog_id,
                                      std::int32_t topic_id) {
    if (topic_id <= 0) return dialog_id;
    std::uint64_t mixed = static_cast<std::uint64_t>(dialog_id) ^
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(topic_id)) *
         0x9e3779b97f4a7c15ULL);
    mixed ^= mixed >> 30U;
    mixed *= 0xbf58476d1ce4e5b9ULL;
    mixed ^= mixed >> 27U;
    mixed *= 0x94d049bb133111ebULL;
    mixed ^= mixed >> 31U;
    const std::uint64_t magnitude =
        (mixed & 0x7ffffffffffffffeULL) + 1ULL;
    return -static_cast<std::int64_t>(magnitude);
}

class DraftEditor {
public:
    static constexpr std::size_t kTextRows = 4;
    static constexpr std::size_t kControlKeys = 5;
    static constexpr std::size_t kEmojiColumns = 10;
    static constexpr std::size_t kEmojiRows = 3;
    // Unicode groups in CLDR keyboard order; generated from emoji-test.txt.
    static constexpr std::size_t kEmojiCategories = 9;
    static constexpr std::size_t kEmojiPageSize =
        kEmojiRows * kEmojiColumns;
    // keyboard_hit uses a separate virtual row for the emoji category strip.
    // It must never be confused with the four text rows or five controls.
    static constexpr std::size_t kEmojiCategoryRow = kTextRows + 1;
    static constexpr std::size_t kMaxCharacters = 4096;
    static constexpr std::size_t kMaxBytes = kMaxCharacters * 4;
    static constexpr std::size_t kMaxCustomEmojiEntities = 32;
    static constexpr std::size_t kMaxCustomEmojiAltBytes = 128;

    void open(const DraftState& draft = {});
    void close();
    bool is_open() const;

    const std::string& text() const;
    bool has_text() const;
    std::size_t character_count() const;
    // UTF-16 units, the unit of Telegram's 4096 limit and of entity offsets.
    std::int32_t utf16_length() const { return utf16_offset(character_count()); }
    std::int32_t utf16_position(std::size_t character_index) const { return utf16_offset(character_index); }
    std::size_t cursor() const;
    KeyboardLayout layout() const;
    const std::vector<DraftEntity>& entities() const;
    DraftState snapshot() const;

    // Strict validation is shared by the editor and the versioned draft
    // store. Ranges must be ordered, non-overlapping UTF-16 boundaries and
    // cover the exact retained alt text.
    static bool valid_state(const DraftState& draft);

    static constexpr std::size_t kMaxEntities = 64;
    static constexpr std::size_t kMaxEntityDataBytes = 4096;
    void select_range(std::size_t start, std::size_t end);
    std::size_t selection_start() const;
    std::size_t selection_end() const;
    bool move_selection(int delta, bool extend);
    bool apply_format(MessageEntityKind kind, const std::string& data = {}, bool collapsed = false);
    bool clear_format();
    bool selection_has_format(MessageEntityKind kind) const;
    std::vector<MessageEntity> message_entities() const;
    void clear();
    void cycle_layout();
    // Login passwords need the two useful alphabet/symbol pages without
    // making the user walk through the message emoji page first.
    void cycle_password_layout();
    // The physical 3DS has no Shift key. Login maps SELECT to this modifier;
    // the message composer has an explicit focusable/touchable case key.
    void toggle_case();
    bool case_available() const;
    const char* case_label() const;
    bool move_cursor(int delta);
    bool insert(const std::string& value);
    // Round-trip a native keyboard result, retaining unchanged custom emoji.
    bool replace_text(const std::string& value);
    bool insert_custom_emoji(const std::string& alt,
                             std::int64_t document_id);
    bool insert_key(std::size_t row, std::size_t column);
    bool insert_space();
    bool insert_newline();
    bool backspace();

    bool emoji_picker_active() const;
    std::size_t emoji_category() const;
    std::size_t emoji_page() const;
    std::size_t emoji_page_count() const;
    bool select_emoji_category(std::size_t category);
    bool cycle_emoji_category(int delta);
    bool cycle_emoji_page(int delta);
    static const char* emoji_category_label(std::size_t category);
    static const char* emoji_category_icon(std::size_t category);

    std::size_t row_length(std::size_t row) const;
    const char* key_label(std::size_t row, std::size_t column) const;
    const char* layout_label() const;
    const char* space_label() const;

    std::size_t focus_row() const;
    std::size_t focus_column() const;
    void move_focus(int row_delta, int column_delta);
    bool activate_focused();
    void set_focus(std::size_t row, std::size_t column);

    std::string text_with_cursor_marker() const;

private:
    bool edit_range(std::size_t begin, std::size_t end, const std::string& value);
    std::size_t byte_offset(std::size_t character_index) const;
    std::size_t character_index_for_utf16(std::int32_t offset) const;
    std::int32_t utf16_offset(std::size_t character_index) const;
    std::size_t focused_row_length(std::size_t row) const;
    void reset_emoji_picker();
    void clamp_focus();

    std::size_t anchor_ = 0;
    bool open_ = false;
    DraftState draft_;
    bool uppercase_ = false;
    std::size_t emoji_category_ = 0;
    std::size_t emoji_page_ = 0;
    std::size_t focus_row_ = 0;
    std::size_t focus_column_ = 0;
};

}  // namespace tg3ds::ui
