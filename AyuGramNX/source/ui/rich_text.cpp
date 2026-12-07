#include "tg3ds/ui/rich_text.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>
#include <limits>

#include "tg3ds/ui/animated_sticker.hpp"
#include "tg3ds/ui/unicode.hpp"

namespace tg3ds::ui {
namespace {

std::uint64_t document_signature(const Message& message) {
    std::uint64_t hash = 1469598103934665603ULL;
    const auto bytes = [&hash](const std::string& value) {
        for (unsigned char byte : value) { hash ^= byte; hash *= 1099511628211ULL; }
    };
    const auto number = [&hash](std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            hash ^= static_cast<unsigned char>(value >> (i * 8));
            hash *= 1099511628211ULL;
        }
    };
    number(message.text.size());
    bytes(message.text);
    number(message.entities.size());
    for (const auto& entity : message.entities) {
        number(static_cast<std::uint64_t>(entity.kind));
        number(entity.offset); number(entity.length); number(entity.related_id);
        number(entity.data.size()); bytes(entity.data); number(entity.collapsed);
    }
    return hash;
}

std::size_t row_bytes(const std::vector<RichTextLine>& rows) {
    std::size_t bytes = rows.capacity() * sizeof(RichTextLine);
    for (const auto& line : rows) {
        bytes += line.runs.capacity() * sizeof(RichTextRun);
        for (const auto& run : line.runs) bytes += run.text.capacity() + 1;
    }
    return bytes;
}

struct ByteSpan {
    std::size_t begin = 0, end = 0;
    const MessageEntity* entity = nullptr;
};

struct Atom {
    std::string text;
    std::int64_t custom_emoji_id = 0;
    bool drawable_custom_emoji = false;
    bool inline_space = false;
    bool line_break = false;
    std::uint16_t style = TextRegular;
    std::size_t block = 0;
    bool collapsed_quote = false;
    float width = 0;
};

float styled_width(const TextMeasure& measure, float size,
                   const std::string& text, std::uint16_t style) {
    return measure.styled_width ? measure.styled_width(measure.context, size, text, style)
                                : measure(size, text);
}

std::uint16_t entity_style(MessageEntityKind kind) {
    switch (kind) {
        case MessageEntityKind::Bold: return TextBold;
        case MessageEntityKind::Italic: return TextItalic;
        case MessageEntityKind::Underline: return TextUnderline;
        case MessageEntityKind::Strike: return TextStrike;
        case MessageEntityKind::Code: return TextMono;
        case MessageEntityKind::Pre: return TextMono | TextPre;
        case MessageEntityKind::Spoiler: return TextSpoiler;
        case MessageEntityKind::Blockquote: return TextQuote;
        case MessageEntityKind::Url: case MessageEntityKind::TextUrl:
        case MessageEntityKind::Email: case MessageEntityKind::Phone:
            return TextLink;
        default: return TextRegular;
    }
}

// Keep combining marks and emoji sequences in one drawable unit. This is
// essential: measuring ZWJ components separately disagrees with the atlas.


bool byte_range_for_utf16(const std::string& text, std::int32_t offset,
                          std::int32_t length, std::size_t& begin,
                          std::size_t& end) {
    begin = 0;
    end = 0;
    if (offset < 0 || length <= 0) return false;
    const std::int64_t target_end =
        static_cast<std::int64_t>(offset) + length;
    if (target_end <= offset) return false;

    std::int64_t units = 0;
    bool have_begin = offset == 0;
    if (have_begin) begin = 0;
    bool have_end = false;
    for (std::size_t byte = 0; byte < text.size();) {
        if (units == offset) {
            begin = byte;
            have_begin = true;
        }
        if (units == target_end) {
            end = byte;
            have_end = true;
            break;
        }
        const Utf8Codepoint decoded = utf8_decode(text, byte);
        if (!decoded.valid || decoded.width == 0) return false;
        units += decoded.value > 0xffffU ? 2 : 1;
        byte += decoded.width;
    }
    // The loop breaks at an interior codepoint boundary. Only use the end of
    // the string when that boundary was reached exactly after decoding its
    // final codepoint; otherwise an entity around one emoji would accidentally
    // consume the rest of the message.
    if (!have_end && units == target_end) {
        end = text.size();
        have_end = true;
    }
    return have_begin && have_end && begin < end;
}

RichTextLine make_line(const std::vector<Atom>& atoms, std::size_t begin,
                       std::size_t end) {
    RichTextLine line;
    if (begin < atoms.size()) {
        line.block_style = atoms[begin].style & (TextQuote | TextPre);
        line.block = atoms[begin].block;
        line.collapsed_quote = atoms[begin].collapsed_quote;
        line.indent = line.block_style ? 8.0f : 0.0f;
    }
    line.width = line.indent;
    for (std::size_t i = begin; i < end; ++i) {
        const auto& atom = atoms[i];
        if (atom.line_break) continue;
        if (!atom.drawable_custom_emoji && !line.runs.empty() &&
            !line.runs.back().drawable_custom_emoji && line.runs.back().style == atom.style) {
            line.runs.back().text += atom.text;
            line.runs.back().width += atom.width;
        } else {
            line.runs.push_back({atom.text, atom.custom_emoji_id,
                                atom.drawable_custom_emoji, atom.style, atom.width});
        }
        line.width += atom.width;
    }
    return line;
}

}  // namespace

const CustomEmojiAsset* find_custom_emoji_asset(
    const std::vector<CustomEmojiAsset>& assets, std::int64_t document_id) {
    if (document_id == 0) return nullptr;
    const auto found = std::find_if(
        assets.begin(), assets.end(), [document_id](const CustomEmojiAsset& asset) {
            return asset.document_id == document_id;
        });
    return found == assets.end() ? nullptr : &*found;
}

bool is_static_custom_emoji(const CustomEmojiAsset& asset) {
    return asset.document_id != 0 && asset.media.kind == MediaKind::Sticker &&
           (!asset.media.thumbnail.empty() ||
            (asset.media.mime_type == "image/webp" &&
             !asset.media.local_path.empty()));
}

bool is_animated_custom_emoji(const CustomEmojiAsset& asset) {
    return asset.document_id != 0 && asset.media.kind == MediaKind::Sticker &&
           is_tgs_mime_type(asset.media.mime_type) &&
           asset.media.transfer_state == MediaTransferState::Ready &&
           !asset.media.local_path.empty();
}

bool is_drawable_custom_emoji(const CustomEmojiAsset& asset) {
    return is_static_custom_emoji(asset) || is_animated_custom_emoji(asset);
}

std::vector<RichTextLine> layout_message_rich_text(
    const TextMeasure& measure, const Message& message,
    const std::vector<CustomEmojiAsset>& assets, float text_size,
    float max_width, std::size_t max_lines, bool expand_quotes) {
    std::vector<RichTextLine> lines;
    if (message.text.empty() || max_width <= 0.0f || max_lines == 0) {
        return lines;
    }

    std::vector<ByteSpan> spans;
    bool invalid_spoiler = false;
    for (const auto& entity : message.entities) {
        ByteSpan span;
        if (!byte_range_for_utf16(message.text, entity.offset, entity.length,
                                  span.begin, span.end)) {
            if (entity.kind == MessageEntityKind::Spoiler) invalid_spoiler = true;
            continue;
        }
        span.entity = &entity;
        spans.push_back(span);
    }
    std::stable_sort(spans.begin(), spans.end(), [](const auto& a, const auto& b) {
        return a.begin != b.begin ? a.begin < b.begin : a.end < b.end;
    });
    std::vector<Atom> atoms;
    atoms.reserve(utf8_codepoint_count(message.text));
    for (std::size_t byte = 0; byte < message.text.size();) {
        std::size_t end = utf8_grapheme_end(message.text, byte);
        const ByteSpan* custom = nullptr;
        for (const auto& span : spans) {
            if (span.begin == byte && span.end <= end && span.entity->kind == MessageEntityKind::CustomEmoji &&
                span.entity->related_id != 0) { custom = &span; end = span.end; break; }
        }
        Atom atom;
        atom.text = message.text.substr(byte, end - byte);
        for (std::size_t i = 0; i < spans.size(); ++i) {
            const auto& span = spans[i];
            if (span.begin >= end || span.end <= byte) continue;
            atom.style |= entity_style(span.entity->kind);
            if (span.entity->kind == MessageEntityKind::Pre ||
                span.entity->kind == MessageEntityKind::Blockquote) atom.block = i + 1;
            if (span.entity->kind == MessageEntityKind::Blockquote && span.entity->collapsed)
                atom.collapsed_quote = true;
        }
        if (invalid_spoiler) atom.style |= TextSpoiler;
        atom.line_break = atom.text == "\n";
        atom.inline_space = atom.text == " " || atom.text == "\t";
        if (atom.text == "\t") atom.text = "    ";
        if (custom) {
            const auto* asset = find_custom_emoji_asset(assets, custom->entity->related_id);
            if (asset) {
                atom.custom_emoji_id = asset->document_id;
                atom.drawable_custom_emoji = is_drawable_custom_emoji(*asset);
                if (!asset->media.alt.empty()) atom.text = asset->media.alt;
            }
        }
        atom.width = atom.line_break ? 0 : atom.drawable_custom_emoji ? kInlineCustomEmojiWidth
            : styled_width(measure, text_size, atom.text, atom.style);
        atoms.push_back(std::move(atom));
        byte = end;
    }

    std::size_t current = 0;
    while (current < atoms.size() && lines.size() < max_lines) {
        const auto start = current;
        const auto block = atoms[start].block;
        const bool pre = atoms[start].style & TextPre;
        const float indent = block ? 8.0f : 0.0f;
        float width = indent;
        std::size_t last_space = start;
        while (current < atoms.size() && !atoms[current].line_break &&
               atoms[current].block == block) {
            if (width + atoms[current].width > max_width && current > start) break;
            width += atoms[current].width;
            if (atoms[current].inline_space) last_space = current;
            ++current;
        }
        std::size_t end = current, next = current;
        if (current < atoms.size() && atoms[current].line_break) next = current + 1;
        else if (current < atoms.size() && atoms[current].block == block &&
                 !pre && last_space > start) {
            end = last_space; next = last_space + 1;
            while (next < atoms.size() && atoms[next].inline_space && atoms[next].block == block) ++next;
        }
        // Every iteration consumes input, including an isolated explicit newline.
        if (end == start && next == start) next = ++end;
        if (!pre) while (end > start && atoms[end - 1].inline_space) --end;
        bool truncated = lines.size() + 1 == max_lines && next < atoms.size();
        if (truncated) {
            const float suffix = measure(text_size, "...");
            float used = indent;
            for (auto i = start; i < end; ++i) used += atoms[i].width;
            while (end > start && used + suffix > max_width) used -= atoms[--end].width;
        }
        auto line = make_line(atoms, start, end);
        if (truncated) {
            const float suffix = measure(text_size, "...");
            if (line.width + suffix <= max_width) {
                line.runs.push_back({"...", 0, false, TextRegular, suffix});
                line.width += suffix;
            }
        }
        lines.push_back(std::move(line));
        current = next;
    }
    if (!expand_quotes) {
        std::vector<RichTextLine> folded;
        for (std::size_t i = 0; i < lines.size();) {
            const auto start = i, block = lines[i].block;
            if (!lines[i].collapsed_quote) { folded.push_back(std::move(lines[i++])); continue; }
            while (i < lines.size() && lines[i].collapsed_quote && lines[i].block == block) ++i;
            const auto count = i - start;
            for (std::size_t j = start; j < std::min(start + 3, i); ++j) folded.push_back(std::move(lines[j]));
            if (count > 3) {
                RichTextLine more;
                more.indent = 8; more.block_style = TextQuote; more.block = block;
                more.collapsed_quote = true;
                auto label = ellipsize(measure, "More in quote - X Actions", text_size, std::max(0.0f, max_width - 8));
                const float width = measure(text_size, label);
                more.runs.push_back({std::move(label), 0, false, TextLink, width});
                more.width = width + 8; folded.push_back(std::move(more));
            }
        }
        return folded;
    }
    return lines;
}

bool message_has_collapsed_quote(const Message& message) {
    return std::any_of(message.entities.begin(), message.entities.end(), [](const auto& e) {
        return e.kind == MessageEntityKind::Blockquote && e.collapsed && e.length > 0;
    });
}

bool message_has_spoiler(const Message& message) {
    return std::any_of(message.entities.begin(), message.entities.end(), [](const auto& e) {
        return e.kind == MessageEntityKind::Spoiler;
    });
}

std::string spoiler_safe_text(const std::string& text,
                              const std::vector<MessageEntity>& entities) {
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    for (const auto& e : entities) {
        if (e.kind != MessageEntityKind::Spoiler) continue;
        std::size_t begin, end;
        // Malformed spoiler metadata must not accidentally reveal its payload.
        if (!byte_range_for_utf16(text, e.offset, e.length, begin, end)) return "[Spoiler]";
        spans.emplace_back(begin, end);
    }
    std::sort(spans.begin(), spans.end());
    std::string result;
    std::size_t cursor = 0;
    for (const auto& span : spans) {
        if (span.second <= cursor) continue;
        if (span.first >= cursor) {
            result.append(text, cursor, span.first - cursor);
            result += "[Spoiler]";
        }
        cursor = span.second;
    }
    result.append(text, cursor, text.size() - cursor);
    return result;
}

bool MessageRevealState::revealed(const Message& message) const {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const auto& entry) {
        return entry.first == message.id;
    });
    return found != entries_.end() && found->second == document_signature(message);
}
void MessageRevealState::toggle(const Message& message) {
    ++revision_;
    const auto entry = std::make_pair(message.id, document_signature(message));
    const auto found = std::find(entries_.begin(), entries_.end(), entry);
    if (found != entries_.end()) entries_.erase(found);
    else {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const auto& e) {
            return e.first == message.id;
        }), entries_.end());
        if (entries_.size() >= 256) entries_.erase(entries_.begin());
        entries_.push_back(entry);
    }
}

bool RichTextDocumentCache::valid(std::size_t index, std::uint64_t signature,
                                  std::uint64_t revision, float size,
                                  float width, bool expand_quotes) const {
    return index < entries_.size() && entries_[index].valid &&
           entries_[index].signature == signature &&
           entries_[index].revision == revision &&
           entries_[index].text_size == size && entries_[index].width == width &&
           entries_[index].expanded_quotes == expand_quotes;
}

RichTextDocumentCache::Entry& RichTextDocumentCache::inspect(
    std::size_t index, const Message& message, std::uint64_t epoch) {
    if (index >= entries_.size()) entries_.resize(index + 1);
    Entry& entry = entries_[index];
    // A nonzero epoch is the owner's immutable message snapshot contract.
    // Standalone callers (epoch zero) retain content-based invalidation.
    if (epoch == 0 || entry.checked_epoch != epoch || entry.message_id != message.id) {
        entry.input_signature = document_signature(message);
        entry.has_custom_emoji = std::any_of(message.entities.begin(), message.entities.end(),
            [](const MessageEntity& entity) { return entity.kind == MessageEntityKind::CustomEmoji; });
        entry.checked_epoch = epoch;
        entry.message_id = message.id;
    }
    return entry;
}

const std::vector<RichTextLine>& RichTextDocumentCache::lines(
    std::size_t index, const Message& message,
    const std::vector<CustomEmojiAsset>& assets, std::uint64_t revision,
    const TextMeasure& measure, float text_size, float max_width, bool expand_quotes,
    std::uint64_t document_epoch) {
    Entry& entry = inspect(index, message, document_epoch);
    // Asset readiness can affect custom-emoji fallback widths. Ordinary text
    // is completely independent of the account's emoji download revision.
    const auto relevant_revision = entry.has_custom_emoji ? revision : 0;
    if (!valid(index, entry.input_signature, relevant_revision, text_size, max_width, expand_quotes) ||
        !entry.rows_cached) {
        if (entry.rows_cached) row_bytes_ -= entry.row_bytes;
        else row_indices_.push_back(index);
        entry.rows = layout_message_rich_text(measure, message, assets,
                                               text_size, max_width,
                                               std::numeric_limits<std::size_t>::max(), expand_quotes);
        entry.row_bytes = row_bytes(entry.rows);
        entry.max_line_width = 0;
        for (const auto& line : entry.rows) entry.max_line_width = std::max(entry.max_line_width, line.width);
        row_bytes_ += entry.row_bytes;
        entry.expanded_quotes = expand_quotes;
        entry.signature = entry.input_signature;
        entry.revision = relevant_revision;
        entry.text_size = text_size;
        entry.width = max_width;
        entry.count = entry.rows.size();
        entry.valid = true;
        entry.rows_cached = true;
    }
    entry.used = ++clock_;
    trim(index);
    return entry.rows;
}

std::size_t RichTextDocumentCache::line_count(
    std::size_t index, const Message& message,
    const std::vector<CustomEmojiAsset>& assets, std::uint64_t revision,
    const TextMeasure& measure, float text_size, float max_width, bool expand_quotes,
    std::uint64_t document_epoch) {
    Entry& entry = inspect(index, message, document_epoch);
    const auto relevant_revision = entry.has_custom_emoji ? revision : 0;
    if (!valid(index, entry.input_signature, relevant_revision, text_size, max_width, expand_quotes))
        (void)lines(index, message, assets, revision, measure, text_size, max_width, expand_quotes, document_epoch);
    return entries_[index].count;
}

std::size_t RichTextDocumentCache::cached_row_bytes() const { return row_bytes_; }
std::size_t RichTextDocumentCache::cached_messages() const { return row_indices_.size(); }
float RichTextDocumentCache::max_line_width(std::size_t index) const {
    return index < entries_.size() ? entries_[index].max_line_width : 0;
}

void RichTextDocumentCache::trim(std::size_t protected_index) {
    while (row_indices_.size() > kRowCacheMessages || row_bytes_ > kRowCacheBytes) {
        auto oldest = row_indices_.end();
        for (auto it = row_indices_.begin(); it != row_indices_.end(); ++it) {
            if (*it == protected_index) continue;
            if (oldest == row_indices_.end() || entries_[*it].used < entries_[*oldest].used)
                oldest = it;
        }
        // A single oversized document remains complete while it is in use.
        if (oldest == row_indices_.end()) break;
        Entry& entry = entries_[*oldest];
        row_bytes_ -= entry.row_bytes;
        entry.row_bytes = 0;
        std::vector<RichTextLine>().swap(entry.rows);
        entry.rows_cached = false;
        row_indices_.erase(oldest);
    }
}

void RichTextDocumentCache::clear() {
    entries_.clear();
    row_indices_.clear();
    row_bytes_ = 0;
    clock_ = 0;
}

}  // namespace tg3ds::ui
