#include "tg3ds/ui/draft_store.hpp"
#include "tg3ds/ui/local_store.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <utility>

namespace tg3ds::ui {
namespace {

constexpr std::array<std::uint8_t, 8> kMagicV1 = {
    'T', 'G', '3', 'D', 'S', 'D', 'R', '1'};
constexpr std::array<std::uint8_t, 8> kMagicV2 = {
    'T', 'G', '3', 'D', 'S', 'D', 'R', '2'};
constexpr std::array<std::uint8_t, 8> kMagicV3 = {
    'T', 'G', '3', 'D', 'S', 'D', 'R', '3'};
constexpr std::array<std::uint8_t, 8> kMagicV4 = {
    'T', 'G', '3', 'D', 'S', 'D', 'R', '4'};
constexpr std::array<std::uint8_t, 8> kMagicV5 = {'T','G','3','D','S','D','R','5'};
constexpr std::uint32_t kVersionV5 = 5;
constexpr std::uint32_t kVersionV4 = 4;
constexpr std::uint32_t kVersionV3 = 3;
constexpr std::uint32_t kVersionV1 = 1;
constexpr std::uint32_t kVersionV2 = 2;
constexpr std::size_t kMaxEntries = 512;
constexpr std::size_t kHeaderSize = kMagicV2.size() + 4 + 4;
constexpr std::size_t kChecksumSize = 4;
constexpr std::size_t kDraftEntityFixedSize = 4 + 4 + 8 + 4;
constexpr std::size_t kMaxFileSize =
    kHeaderSize + 8 +
    kMaxEntries *
        (8 + 4 + 4 + 4 + DraftEditor::kMaxBytes + 4 + 4 +
         DraftEditor::kMaxEntities * (kDraftEntityFixedSize + 8) +
         DraftEditor::kMaxEntityDataBytes) +
    kChecksumSize;

template <typename T>
void append_le(std::vector<std::uint8_t>& output, T value) {
    using Unsigned = std::make_unsigned_t<T>;
    const Unsigned bits = static_cast<Unsigned>(value);
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        output.push_back(
            static_cast<std::uint8_t>((bits >> (index * 8U)) & 0xffU));
    }
}

template <typename T>
bool read_le(const std::vector<std::uint8_t>& data, std::size_t& offset,
             T& value) {
    if (offset > data.size() || data.size() - offset < sizeof(T)) {
        return false;
    }
    using Unsigned = std::make_unsigned_t<T>;
    Unsigned bits = 0;
    for (std::size_t index = 0; index < sizeof(T); ++index) {
        bits |= static_cast<Unsigned>(data[offset + index]) << (index * 8U);
    }
    value = static_cast<T>(bits);
    offset += sizeof(T);
    return true;
}

void append_string(std::vector<std::uint8_t>& output,
                   const std::string& value) {
    append_le(output, static_cast<std::uint32_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

bool read_string(const std::vector<std::uint8_t>& data, std::size_t& offset,
                 std::size_t payload_size, std::size_t maximum,
                 std::string& value) {
    std::uint32_t length = 0;
    if (!read_le(data, offset, length) || length > maximum ||
        offset > payload_size || length > payload_size - offset) {
        return false;
    }
    value.assign(reinterpret_cast<const char*>(data.data() + offset), length);
    offset += length;
    return true;
}

// FNV-1a keeps the record self-checking without pulling the MTProto crypto
// layer into the UI. This guards against truncation and SD-card corruption,
// not against a deliberate attacker who already has the card.
std::uint32_t checksum(const std::uint8_t* data, std::size_t size) {
    std::uint32_t hash = 0x811c9dc5U;
    for (std::size_t index = 0; index < size; ++index) {
        hash ^= data[index];
        hash *= 0x01000193U;
    }
    return hash;
}

std::uint32_t layout_code(KeyboardLayout layout) {
    switch (layout) {
        case KeyboardLayout::Latin: return 0;
        case KeyboardLayout::Cyrillic: return 1;
        case KeyboardLayout::Symbols: return 2;
        case KeyboardLayout::Emoji: return 3;
    }
    return 0;
}

bool layout_from_code(std::uint32_t code, KeyboardLayout& layout) {
    switch (code) {
        case 0: layout = KeyboardLayout::Latin; return true;
        case 1: layout = KeyboardLayout::Cyrillic; return true;
        case 2: layout = KeyboardLayout::Symbols; return true;
        case 3: layout = KeyboardLayout::Emoji; return true;
        default: return false;
    }
}

}  // namespace

std::vector<std::uint8_t> serialize_drafts(const DraftMap& drafts, std::int64_t account_id) {
    std::vector<std::pair<std::int64_t, const DraftState*>> ordered;
    for (const auto& entry : drafts) {
        if (!entry.second.text.empty() || entry.second.reply_to_message_id > 0) {
            if (!DraftEditor::valid_state(entry.second)) return {};
            ordered.emplace_back(entry.first, &entry.second);
        }
    }
    // Deterministic output makes the file diffable and keeps the checksum
    // stable for identical content regardless of hash-map iteration order.
    std::sort(ordered.begin(), ordered.end(),
              [](const auto& left, const auto& right) {
                  return left.first < right.first;
              });
    if (ordered.size() > kMaxEntries) {
        ordered.resize(kMaxEntries);
    }

    std::vector<std::uint8_t> data;
    data.insert(data.end(), kMagicV5.begin(), kMagicV5.end());
    append_le(data, kVersionV5);
    append_le(data, static_cast<std::uint32_t>(ordered.size()));
    append_le(data, account_id);
    for (const auto& [dialog_id, draft] : ordered) {
        append_le(data, dialog_id);
        append_le(data, static_cast<std::uint32_t>(draft->cursor));
        append_le(data, layout_code(draft->layout));
        append_le(data, static_cast<std::uint32_t>(draft->text.size()));
        data.insert(data.end(), draft->text.begin(), draft->text.end());
        append_le(data, static_cast<std::uint32_t>(draft->entities.size()));
        for (const DraftEntity& entity : draft->entities) {
            append_le(data, entity.offset);
            append_le(data, entity.length);
            append_le(data, entity.document_id);
            append_string(data, entity.alt);
            append_le(data, static_cast<std::uint32_t>(entity.kind));
            append_le(data, static_cast<std::uint32_t>(entity.collapsed));
        }
        append_le(data, draft->reply_to_message_id);
    }
    append_le(data, checksum(data.data(), data.size()));
    return data;
}

bool parse_drafts(const std::vector<std::uint8_t>& data, DraftMap& drafts,
                  std::int64_t account_id, bool allow_legacy) {
    drafts.clear();
    if (data.size() < kHeaderSize + kChecksumSize || data.size() > kMaxFileSize) {
        return false;
    }
    const bool version1 =
        std::equal(kMagicV1.begin(), kMagicV1.end(), data.begin());
    const bool version2 =
        std::equal(kMagicV2.begin(), kMagicV2.end(), data.begin());
    const bool version3 =
        std::equal(kMagicV3.begin(), kMagicV3.end(), data.begin());
    const bool version4 =
        std::equal(kMagicV4.begin(), kMagicV4.end(), data.begin());
    const bool version5=std::equal(kMagicV5.begin(),kMagicV5.end(),data.begin());
    if ((!version4 && !version5 && !allow_legacy) || (!version1 && !version2 && !version3 && !version4 && !version5)) {
        return false;
    }
    const std::size_t payload_size = data.size() - kChecksumSize;
    std::size_t offset = payload_size;
    std::uint32_t stored_checksum = 0;
    if (!read_le(data, offset, stored_checksum) ||
        stored_checksum != checksum(data.data(), payload_size)) {
        return false;
    }

    offset = kMagicV2.size();
    std::uint32_t version = 0;
    std::uint32_t count = 0;
    const std::uint32_t expected_version =
        version1 ? kVersionV1 : (version2 ? kVersionV2 : (version3 ? kVersionV3 : (version4 ? kVersionV4 : kVersionV5)));
    if (!read_le(data, offset, version) || version != expected_version ||
        !read_le(data, offset, count) || count > kMaxEntries) {
        return false;
    }

    if (version4 || version5) {
        std::int64_t owner = 0;
        if (!read_le(data, offset, owner) || (account_id != 0 && owner != account_id)) return false;
    }
    DraftMap parsed;
    for (std::uint32_t index = 0; index < count; ++index) {
        std::int64_t dialog_id = 0;
        std::uint32_t cursor = 0;
        std::uint32_t layout = 0;
        std::uint32_t length = 0;
        if (!read_le(data, offset, dialog_id) ||
            !read_le(data, offset, cursor) ||
            !read_le(data, offset, layout) ||
            !read_le(data, offset, length) ||
            length == 0 || length > DraftEditor::kMaxBytes ||
            offset > payload_size || payload_size - offset < length) {
            return false;
        }
        DraftState draft;
        draft.text.assign(reinterpret_cast<const char*>(data.data() + offset),
                          length);
        offset += length;
        draft.cursor = cursor;
        if (!layout_from_code(layout, draft.layout)) {
            return false;
        }
        if (version2 || version3 || version4 || version5) {
            std::uint32_t entity_count = 0;
            if (!read_le(data, offset, entity_count) ||
                entity_count > DraftEditor::kMaxEntities) {
                return false;
            }
            draft.entities.reserve(entity_count);
            for (std::uint32_t entity_index = 0;
                 entity_index < entity_count; ++entity_index) {
                DraftEntity entity;
                if (!read_le(data, offset, entity.offset) ||
                    !read_le(data, offset, entity.length) ||
                    !read_le(data, offset, entity.document_id) ||
                    !read_string(data, offset, payload_size,
                                 version5 ? DraftEditor::kMaxEntityDataBytes : DraftEditor::kMaxCustomEmojiAltBytes,
                                 entity.alt)) {
                    return false;
                }
                if(version5) {
                    std::uint32_t kind=0,collapsed=0;
                    if(!read_le(data,offset,kind)||kind>static_cast<unsigned>(MessageEntityKind::CustomEmoji)||
                       !read_le(data,offset,collapsed)||collapsed>1)return false;
                    entity.kind=static_cast<MessageEntityKind>(kind);entity.collapsed=collapsed;
                }
                draft.entities.push_back(std::move(entity));
            }
        }
        if ((version3 || version4 || version5) && (!read_le(data, offset, draft.reply_to_message_id) ||
                         draft.reply_to_message_id < 0)) return false;
        if (!DraftEditor::valid_state(draft)) return false;
        parsed[dialog_id] = std::move(draft);
    }
    if (offset != payload_size) {
        return false;
    }
    drafts = std::move(parsed);
    return true;
}

bool load_drafts(const std::string& path, DraftMap& drafts, std::int64_t account_id) {
    drafts.clear();
    // Only the primary may migrate an unbound historical record. Recovery
    // generations must carry the account, so a damaged newer account's file
    // cannot resurrect another account's old v1/v2 draft.
    if (!path.empty()) {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        const auto size = input ? input.tellg() : std::streampos(-1);
        if (size > 0 && static_cast<std::uint64_t>(size) <= kMaxFileSize) {
            std::vector<std::uint8_t> primary(static_cast<std::size_t>(size));
            input.seekg(0); input.read(reinterpret_cast<char*>(primary.data()), size);
            if (input && parse_drafts(primary, drafts, account_id)) return true;
        }
    }
    const auto validate = [account_id](const std::vector<std::uint8_t>& bytes) {
        DraftMap parsed; return parse_drafts(bytes, parsed, account_id, false);
    };
    std::vector<std::uint8_t> bytes;
    if (!load_local_store(path, kMaxFileSize, validate, bytes)) return false;
    return bytes.empty() || parse_drafts(bytes, drafts, account_id, false);
}
bool save_drafts(const std::string& path, const DraftMap& drafts, std::int64_t account_id) {
    const auto validate = [account_id](const std::vector<std::uint8_t>& bytes) {
        DraftMap parsed; return parse_drafts(bytes, parsed, account_id);
    };
    // An empty generation prevents an ordinary clear from removing the
    // account binding and exposing an earlier account's recovery generation.
    return save_local_store(path, kMaxFileSize, validate, serialize_drafts(drafts, account_id));
}
} // namespace tg3ds::ui
