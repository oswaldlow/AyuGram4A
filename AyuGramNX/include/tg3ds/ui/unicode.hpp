#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace tg3ds::ui {

struct Utf8Codepoint {
    std::uint32_t value = 0xfffdU;
    std::size_t width = 0;
    bool valid = false;
};

// Decode one scalar without trusting the Telegram payload to be perfectly
// formed. Invalid input advances one byte, so layout can never loop forever.
Utf8Codepoint utf8_decode(const std::string& value, std::size_t offset);

std::size_t utf8_grapheme_end(const std::string& text, std::size_t begin);

void append_utf8(std::string& output, std::uint32_t codepoint);

// The 3DS system font is the reliable path for Japanese, Chinese and Korean.
// Everything else uses the bundled content font when it is available.
bool uses_3ds_system_font(std::uint32_t codepoint);

// BCFNT CMAP entries are 16-bit. The bundled emoji font has a finite,
// source-derived support table: modern U+1F glyphs are mirrored into
// private-use aliases, while legacy BMP emoji such as U+2764 render directly.
// This mapping exists only in the renderer; model and network text stay
// standard Unicode.
bool is_3ds_emoji_candidate(std::uint32_t codepoint);
bool is_3ds_emoji(std::uint32_t codepoint);
std::uint32_t emoji_private_use_alias(std::uint32_t codepoint);

// Index into the fixed colour atlas: all supported modern emoji first, then
// supported legacy BMP emoji. The generated atlas uses this same order.
std::optional<std::size_t> color_emoji_atlas_index(
    std::uint32_t codepoint);

struct ColorEmojiSequenceMatch {
    std::size_t atlas_index = 0;
    std::size_t byte_width = 0;
};

// Match a complete colour-atlas grapheme at a UTF-8 byte offset. Sequence
// entries are checked before individual glyphs, with optional emoji-style
// VS16 accepted but text-style VS15 rejected. A successful match consumes the
// entire keycap, flag, or supported ZWJ sequence as one visual cell.
std::optional<ColorEmojiSequenceMatch> color_emoji_sequence_at(
    const std::string& value, std::size_t offset);

// Maps a decoded Unicode codepoint to the glyph the bundled content font can
// draw. Presentation controls have no glyph and return std::nullopt. Modern
// unsupported emoji intentionally become a single visible '?' marker instead
// of disappearing from a message.
std::optional<std::uint32_t> content_font_codepoint(std::uint32_t codepoint);

}  // namespace tg3ds::ui
