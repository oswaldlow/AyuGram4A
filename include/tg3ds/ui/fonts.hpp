#pragma once

#include <string>
#include <cstdint>

#include <citro2d.h>

namespace tg3ds::ui {

// The system font remains the Japanese/CJK fallback. The bundled BCFNT covers
// Latin, Cyrillic and Turkish (a dedicated native reply face, the existing general face)
// and is the fail-safe emoji path; a bounded
// colour atlas replaces its supported ordinary-emoji glyphs when it loads.
bool init_content_font();
// Decodes at most one newly encountered packed Twemoji per frame. Keeping
// this outside draw calls bounds frame latency and avoids a large eager GPU
// allocation for the full Unicode catalog.
void pump_content_font();
void exit_content_font();
// Exact Unicode grapheme, including skin tone, flag, keycap and ZWJ sequences.
bool is_single_display_emoji(const std::string& text);
// Four separate full-source (72px) slots; uses the existing async decode worker.
// Emoji are square and as tall as the font's ascender, so an emoji drawn in a
// line of text stands on the same baseline as the letters. Standalone emoji
// (picker cells, chips) size themselves in these units too.
float emoji_em_units();
// Font handles, for diagnostics that report the metrics text is laid out with.
C2D_Font content_font_handle();
C2D_Font system_font_handle();
C2D_Font reading_font_handle();
bool draw_large_emoji(const std::string& text, float x, float y, float pixels,
                      bool breathe = false);

float measure_styled_text(float size, const std::string& text, std::uint16_t style);
void draw_styled_text(float x, float y, float size, u32 color,
                      const std::string& text, std::uint16_t style, int flags = 0);
float measure_text(float size, const std::string& text);
void draw_text(float x, float y, float size, u32 color,
               const std::string& text, int flags = 0);

}  // namespace tg3ds::ui
