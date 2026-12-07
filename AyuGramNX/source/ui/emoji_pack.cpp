#include "tg3ds/ui/emoji_pack.hpp"

#include "tg3ds/ui/unicode.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <utility>

namespace tg3ds::ui {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic{
    {'T', 'G', '3', 'E', 'M', 'J', '1', 0}};
constexpr std::uint32_t kVersion = 1;
constexpr std::size_t kHeaderSize = 32;
constexpr std::size_t kEntrySize = 48;
constexpr std::size_t kMaximumEntries = 8192;
constexpr std::size_t kMaximumPackBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaximumPngBytes = 64U * 1024U;

std::uint32_t read_u32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8U) |
           (static_cast<std::uint32_t>(bytes[2]) << 16U) |
           (static_cast<std::uint32_t>(bytes[3]) << 24U);
}

bool valid_scalar(std::uint32_t codepoint) {
    return codepoint <= 0x10ffffU &&
           !(codepoint >= 0xd800U && codepoint <= 0xdfffU);
}

void fail(std::string* error, const char* message) {
    if (error != nullptr) *error = message;
}

}  // namespace

bool EmojiPack::load(const std::string& path, std::string* error) {
    clear();
    if (error != nullptr) error->clear();
    if (path.empty()) {
        fail(error, "empty emoji pack path");
        return false;
    }

    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        fail(error, "could not open emoji pack");
        return false;
    }
    const std::streamoff end = input.tellg();
    if (end < static_cast<std::streamoff>(kHeaderSize) ||
        static_cast<std::uintmax_t>(end) > kMaximumPackBytes) {
        fail(error, "emoji pack size is invalid");
        return false;
    }
    const std::size_t file_size = static_cast<std::size_t>(end);
    input.seekg(0, std::ios::beg);

    std::array<std::uint8_t, kHeaderSize> header{};
    input.read(reinterpret_cast<char*>(header.data()),
               static_cast<std::streamsize>(header.size()));
    if (!input || !std::equal(kMagic.begin(), kMagic.end(), header.begin())) {
        fail(error, "emoji pack header is invalid");
        return false;
    }
    const std::uint32_t version = read_u32(header.data() + 8);
    const std::uint32_t count = read_u32(header.data() + 12);
    const std::uint32_t max_components = read_u32(header.data() + 16);
    const std::uint32_t entry_size = read_u32(header.data() + 20);
    const std::uint32_t data_offset = read_u32(header.data() + 24);
    const std::uint32_t reserved = read_u32(header.data() + 28);
    if (version != kVersion || count == 0 || count > kMaximumEntries ||
        max_components != kMaxComponents || entry_size != kEntrySize ||
        reserved != 0) {
        fail(error, "emoji pack layout is unsupported");
        return false;
    }
    const std::uint64_t expected_data_offset =
        kHeaderSize + static_cast<std::uint64_t>(count) * kEntrySize;
    if (data_offset != expected_data_offset || data_offset > file_size) {
        fail(error, "emoji pack index is truncated");
        return false;
    }

    std::vector<Entry> parsed;
    parsed.reserve(count);
    std::uint64_t next_png_offset = data_offset;
    std::array<std::uint8_t, kEntrySize> bytes{};
    for (std::uint32_t index = 0; index < count; ++index) {
        input.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        if (!input) {
            fail(error, "emoji pack index is truncated");
            return false;
        }

        Entry entry;
        for (std::size_t component = 0; component < kMaxComponents;
             ++component) {
            entry.codepoints[component] =
                read_u32(bytes.data() + component * 4U);
        }
        entry.length = bytes[36];
        entry.png_offset = read_u32(bytes.data() + 40);
        entry.png_size = read_u32(bytes.data() + 44);
        if (entry.length == 0 || entry.length > kMaxComponents ||
            bytes[37] != 0 || bytes[38] != 0 || bytes[39] != 0 ||
            entry.png_offset != next_png_offset || entry.png_size < 8 ||
            entry.png_size > kMaximumPngBytes ||
            next_png_offset + entry.png_size > file_size) {
            fail(error, "emoji pack entry is invalid");
            return false;
        }
        for (std::size_t component = 0; component < kMaxComponents;
             ++component) {
            const std::uint32_t codepoint = entry.codepoints[component];
            if (component < entry.length) {
                if (!valid_scalar(codepoint) || codepoint == 0xfe0fU) {
                    fail(error, "emoji pack key is invalid");
                    return false;
                }
            } else if (codepoint != 0) {
                fail(error, "emoji pack key padding is invalid");
                return false;
            }
        }
        if (!parsed.empty()) {
            const Entry& previous = parsed.back();
            const bool first_before =
                previous.codepoints[0] < entry.codepoints[0];
            const bool same_first =
                previous.codepoints[0] == entry.codepoints[0];
            const bool longer_before =
                same_first && previous.length > entry.length;
            const bool same_length =
                same_first && previous.length == entry.length;
            const bool lexical_before =
                same_length && std::lexicographical_compare(
                                   previous.codepoints.begin(),
                                   previous.codepoints.begin() + previous.length,
                                   entry.codepoints.begin(),
                                   entry.codepoints.begin() + entry.length);
            if (!(first_before || longer_before || lexical_before)) {
                fail(error, "emoji pack keys are not strictly sorted");
                return false;
            }
        }
        next_png_offset += entry.png_size;
        parsed.push_back(entry);
    }
    if (next_png_offset != file_size) {
        fail(error, "emoji pack payload has trailing or missing bytes");
        return false;
    }

    path_ = path;
    entries_ = std::move(parsed);
    return true;
}

void EmojiPack::clear() {
    path_.clear();
    entries_.clear();
}

bool EmojiPack::loaded() const { return !path_.empty() && !entries_.empty(); }

std::size_t EmojiPack::size() const { return entries_.size(); }

std::optional<EmojiPackMatch> EmojiPack::match(
    const std::string& value, std::size_t offset) const {
    if (!loaded()) return std::nullopt;
    const Utf8Codepoint first = utf8_decode(value, offset);
    if (!first.valid || first.width == 0) return std::nullopt;

    const auto begin = std::lower_bound(
        entries_.begin(), entries_.end(), first.value,
        [](const Entry& entry, std::uint32_t codepoint) {
            return entry.codepoints[0] < codepoint;
        });
    for (auto candidate = begin;
         candidate != entries_.end() &&
         candidate->codepoints[0] == first.value;
         ++candidate) {
        std::size_t cursor = offset;
        bool matched = true;
        for (std::size_t component = 0; component < candidate->length;
             ++component) {
            const Utf8Codepoint decoded = utf8_decode(value, cursor);
            if (!decoded.valid || decoded.width == 0 ||
                decoded.value != candidate->codepoints[component]) {
                matched = false;
                break;
            }
            cursor += decoded.width;
            const Utf8Codepoint selector = utf8_decode(value, cursor);
            if (selector.valid && selector.value == 0xfe0fU) {
                cursor += selector.width;
            }
        }
        if (!matched) continue;
        const Utf8Codepoint selector = utf8_decode(value, cursor);
        if (selector.valid && selector.value == 0xfe0eU) continue;
        return EmojiPackMatch{
            static_cast<std::size_t>(candidate - entries_.begin()),
            cursor - offset, candidate->length};
    }
    return std::nullopt;
}

bool EmojiPack::read_png(std::size_t entry_index,
                         std::vector<std::uint8_t>& output) const {
    output.clear();
    if (!loaded() || entry_index >= entries_.size()) return false;
    const Entry& entry = entries_[entry_index];
    std::ifstream input(path_, std::ios::binary);
    if (!input) return false;
    input.seekg(static_cast<std::streamoff>(entry.png_offset),
                std::ios::beg);
    if (!input) return false;
    output.resize(entry.png_size);
    input.read(reinterpret_cast<char*>(output.data()),
               static_cast<std::streamsize>(output.size()));
    if (!input) {
        output.clear();
        return false;
    }
    return true;
}

bool EmojiPack::png_location(std::size_t index, std::string& path,
                              std::int64_t& offset, std::size_t& length) const {
    if (!loaded() || index >= entries_.size()) return false;
    path = path_; offset = entries_[index].png_offset; length = entries_[index].png_size;
    return true;
}

}  // namespace tg3ds::ui
