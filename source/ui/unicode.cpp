#include "tg3ds/ui/unicode.hpp"

#include <algorithm>

#include "tg3ds/ui/emoji_sequence_support.hpp"
#include "tg3ds/ui/emoji_support.hpp"

namespace tg3ds::ui {
namespace {

constexpr std::uint32_t kReplacementCharacter = 0xfffdU;
constexpr std::uint32_t kEmojiFirst = 0x1f000U;
constexpr std::uint32_t kEmojiLast = 0x1faffU;
constexpr std::uint32_t kEmojiAliasFirst = 0xe000U;
constexpr std::uint32_t kUnsupportedEmojiGlyph = '?';

bool is_continuation(unsigned char value) {
    return (value & 0xc0U) == 0x80U;
}

bool in_range(std::uint32_t value, std::uint32_t first,
              std::uint32_t last) {
    return value >= first && value <= last;
}

bool is_legacy_emoji(std::uint32_t codepoint) {
    const std::uint32_t* const begin = detail::kLegacyEmojiCodepoints;
    const std::uint32_t* const end =
        begin + detail::kLegacyEmojiCodepointCount;
    return std::binary_search(begin, end, codepoint);
}

bool is_modern_emoji(std::uint32_t codepoint) {
    const std::uint32_t* const begin = detail::kModernEmojiCodepoints;
    const std::uint32_t* const end =
        begin + detail::kModernEmojiCodepointCount;
    return std::binary_search(begin, end, codepoint);
}

bool is_render_only_control(std::uint32_t codepoint) {
    // These modify their neighbouring emoji but do not have a standalone
    // glyph in the 3DS BCFNT renderer.
    return codepoint == 0x200dU || codepoint == 0xfe0eU ||
           codepoint == 0xfe0fU;
}

bool matches_color_emoji_sequence(
    const std::string& value, std::size_t offset,
    const detail::ColorEmojiSequence& sequence, std::size_t& byte_width) {
    std::size_t cursor = offset;
    for (std::size_t index = 0; index < sequence.length; ++index) {
        const Utf8Codepoint decoded = utf8_decode(value, cursor);
        if (!decoded.valid || decoded.width == 0 ||
            decoded.value != sequence.codepoints[index]) {
            return false;
        }
        cursor += decoded.width;

        // The source art is normalized without VS16. Telegram text may place
        // U+FE0F after any emoji component, including the keycap base.
        const Utf8Codepoint selector = utf8_decode(value, cursor);
        if (selector.valid && selector.value == 0xfe0fU) {
            cursor += selector.width;
        }
    }
    byte_width = cursor - offset;
    return true;
}

}  // namespace

Utf8Codepoint utf8_decode(const std::string& value, std::size_t offset) {
    if (offset >= value.size()) {
        return {};
    }

    const unsigned char first = static_cast<unsigned char>(value[offset]);
    if (first < 0x80U) {
        return {first, 1, true};
    }

    std::size_t width = 0;
    std::uint32_t codepoint = 0;
    std::uint32_t minimum = 0;
    if (first >= 0xc2U && first <= 0xdfU) {
        width = 2;
        codepoint = first & 0x1fU;
        minimum = 0x80U;
    } else if (first >= 0xe0U && first <= 0xefU) {
        width = 3;
        codepoint = first & 0x0fU;
        minimum = 0x800U;
    } else if (first >= 0xf0U && first <= 0xf4U) {
        width = 4;
        codepoint = first & 0x07U;
        minimum = 0x10000U;
    } else {
        return {kReplacementCharacter, 1, false};
    }

    if (offset + width > value.size()) {
        return {kReplacementCharacter, 1, false};
    }
    for (std::size_t index = 1; index < width; ++index) {
        const unsigned char next =
            static_cast<unsigned char>(value[offset + index]);
        if (!is_continuation(next)) {
            return {kReplacementCharacter, 1, false};
        }
        codepoint = (codepoint << 6U) | (next & 0x3fU);
    }

    if (codepoint < minimum || codepoint > 0x10ffffU ||
        in_range(codepoint, 0xd800U, 0xdfffU)) {
        return {kReplacementCharacter, 1, false};
    }
    return {codepoint, width, true};
}

void append_utf8(std::string& output, std::uint32_t codepoint) {
    if (codepoint > 0x10ffffU || in_range(codepoint, 0xd800U, 0xdfffU)) {
        codepoint = kReplacementCharacter;
    }

    if (codepoint <= 0x7fU) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ffU) {
        output.push_back(static_cast<char>(0xc0U | (codepoint >> 6U)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else if (codepoint <= 0xffffU) {
        output.push_back(static_cast<char>(0xe0U | (codepoint >> 12U)));
        output.push_back(
            static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else {
        output.push_back(static_cast<char>(0xf0U | (codepoint >> 18U)));
        output.push_back(
            static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3fU)));
        output.push_back(
            static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    }
}

bool uses_3ds_system_font(std::uint32_t codepoint) {
    return in_range(codepoint, 0x1100U, 0x11ffU) ||
           in_range(codepoint, 0x3000U, 0x30ffU) ||
           in_range(codepoint, 0x3130U, 0x318fU) ||
           in_range(codepoint, 0x31f0U, 0x31ffU) ||
           in_range(codepoint, 0x3400U, 0x4dbfU) ||
           in_range(codepoint, 0x4e00U, 0x9fffU) ||
           in_range(codepoint, 0xac00U, 0xd7afU) ||
           in_range(codepoint, 0xf900U, 0xfaffU) ||
           in_range(codepoint, 0xff00U, 0xffefU) ||
           in_range(codepoint, 0x20000U, 0x2ebefU);
}

bool is_3ds_emoji_candidate(std::uint32_t codepoint) {
    return in_range(codepoint, kEmojiFirst, kEmojiLast) ||
           is_legacy_emoji(codepoint);
}

bool is_3ds_emoji(std::uint32_t codepoint) {
    return is_modern_emoji(codepoint) || is_legacy_emoji(codepoint);
}

std::optional<std::size_t> color_emoji_atlas_index(
    std::uint32_t codepoint) {
    const std::uint32_t* const modern_begin =
        detail::kModernEmojiCodepoints;
    const std::uint32_t* const modern_end =
        modern_begin + detail::kModernEmojiCodepointCount;
    const std::uint32_t* const modern =
        std::lower_bound(modern_begin, modern_end, codepoint);
    if (modern != modern_end && *modern == codepoint) {
        return static_cast<std::size_t>(modern - modern_begin);
    }

    const std::uint32_t* const legacy_begin =
        detail::kLegacyEmojiCodepoints;
    const std::uint32_t* const legacy_end =
        legacy_begin + detail::kLegacyEmojiCodepointCount;
    const std::uint32_t* const legacy =
        std::lower_bound(legacy_begin, legacy_end, codepoint);
    if (legacy != legacy_end && *legacy == codepoint) {
        return detail::kModernEmojiCodepointCount +
               static_cast<std::size_t>(legacy - legacy_begin);
    }
    return std::nullopt;
}

std::optional<ColorEmojiSequenceMatch> color_emoji_sequence_at(
    const std::string& value, std::size_t offset) {
    const Utf8Codepoint first = utf8_decode(value, offset);
    if (!first.valid || first.width == 0) {
        return std::nullopt;
    }

    for (std::size_t index = 0; index < detail::kColorEmojiSequenceCount;
         ++index) {
        const detail::ColorEmojiSequence& sequence =
            detail::kColorEmojiSequences[index];
        if (sequence.codepoints[0] < first.value) {
            continue;
        }
        if (sequence.codepoints[0] > first.value) {
            break;
        }
        std::size_t byte_width = 0;
        if (matches_color_emoji_sequence(value, offset, sequence,
                                         byte_width)) {
            return ColorEmojiSequenceMatch{sequence.atlas_index,
                                           byte_width};
        }
    }
    return std::nullopt;
}

std::uint32_t emoji_private_use_alias(std::uint32_t codepoint) {
    if (!is_3ds_emoji(codepoint)) {
        return codepoint;
    }
    if (is_modern_emoji(codepoint)) {
        return kEmojiAliasFirst + (codepoint - kEmojiFirst);
    }
    // Legacy emoji already live in the BMP and are emitted directly. Only
    // U+1F emoji require the private-use bridge for BCFNT's u16 CMAP.
    return codepoint;
}

std::optional<std::uint32_t> content_font_codepoint(std::uint32_t codepoint) {
    if (is_render_only_control(codepoint)) {
        return std::nullopt;
    }
    if (!is_3ds_emoji_candidate(codepoint)) {
        return codepoint;
    }
    if (is_3ds_emoji(codepoint)) {
        return emoji_private_use_alias(codepoint);
    }
    return kUnsupportedEmojiGlyph;
}

}  // namespace tg3ds::ui

namespace tg3ds::ui {
std::size_t utf8_grapheme_end(const std::string& text, std::size_t begin) {
    const auto first = utf8_decode(text, begin);
    std::size_t end = begin + std::max<std::size_t>(1, first.width);
    if (first.value == '\n' || first.value == '\t' || first.value == ' ') return end;
    bool joined = false;
    bool regional = first.value >= 0x1f1e6 && first.value <= 0x1f1ff;
    while (end < text.size()) {
        const auto cp = utf8_decode(text, end);
        if (!cp.valid || !cp.width || cp.value == '\n') break;
        const bool extension = (cp.value >= 0x300 && cp.value <= 0x36f) ||
            (cp.value >= 0x1ab0 && cp.value <= 0x1aff) ||
            (cp.value >= 0x1dc0 && cp.value <= 0x1dff) ||
            (cp.value >= 0x20d0 && cp.value <= 0x20ff) ||
            (cp.value >= 0xfe00 && cp.value <= 0xfe0f) ||
            (cp.value >= 0xfe20 && cp.value <= 0xfe2f) ||
            (cp.value >= 0x1f3fb && cp.value <= 0x1f3ff) ||
            (cp.value >= 0xe0020 && cp.value <= 0xe007f);
        const bool pair = regional && cp.value >= 0x1f1e6 && cp.value <= 0x1f1ff;
        if (!extension && !joined && cp.value != 0x200d && !pair) break;
        end += cp.width;
        joined = cp.value == 0x200d;
        if (pair) regional = false;
    }
    return end;
}
}
