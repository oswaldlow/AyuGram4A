#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::ui {

// The renderer owns font metrics. Keeping this small adapter platform-neutral
// lets the same wrapping rules run in host tests without Citro2D.
struct TextMeasure {
    using WidthFunction = float (*)(void* context, float size,
                                    const std::string& text);

    void* context = nullptr;
    WidthFunction width = nullptr;
    // Optional rich face metrics. Plain callers retain their original font.
    float (*styled_width)(void*, float, const std::string&, std::uint16_t) = nullptr;

    float operator()(float size, const std::string& text) const;
};

std::size_t utf8_next(const std::string& value, std::size_t offset);

std::size_t utf8_codepoint_count(const std::string& value);

std::string ellipsize(const TextMeasure& measure, const std::string& value,
                      float size, float max_width);

std::vector<std::string> wrap_lines(const TextMeasure& measure,
                                    const std::string& value, float size,
                                    float max_width,
                                    std::size_t max_lines);

// Full text, with explicit newlines removed from individual drawable rows.
// Unlike preview wrapping, no spaces or final text are discarded.
std::vector<std::string> wrap_verbatim_lines(const TextMeasure& measure,
                                            const std::string& value,
                                            float size, float max_width);

struct TextViewport {
    std::vector<std::string> lines;
    std::size_t first_line = 0;
    std::size_t total_lines = 0;
    std::size_t cursor_line = 0;
};

// Cursor is a Unicode codepoint offset. The returned visible rows include a
// cursor marker and always contain that cursor, including after a newline.
TextViewport editor_text_viewport(const TextMeasure& measure,
                                  const std::string& value,
                                  std::size_t cursor, float size,
                                  float max_width, std::size_t visible_lines);

}  // namespace tg3ds::ui
