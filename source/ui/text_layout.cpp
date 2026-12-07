#include "tg3ds/ui/text_layout.hpp"

#include <algorithm>
#include <limits>
#include <utility>

#include "tg3ds/ui/unicode.hpp"

namespace tg3ds::ui {
namespace {

bool is_inline_space(const std::string& value, std::size_t offset) {
    return offset < value.size() &&
           (value[offset] == ' ' || value[offset] == '\t');
}

std::size_t skip_inline_space(const std::string& value, std::size_t offset) {
    while (is_inline_space(value, offset)) {
        ++offset;
    }
    return offset;
}

std::string trim_right_inline_space(std::string value) {
    while (!value.empty() &&
           (value.back() == ' ' || value.back() == '\t')) {
        value.pop_back();
    }
    return value;
}

}  // namespace

float TextMeasure::operator()(float size, const std::string& text) const {
    return width(context, size, text);
}

std::size_t utf8_next(const std::string& value, std::size_t offset) {
    if (offset >= value.size()) {
        return value.size();
    }
    const Utf8Codepoint decoded = utf8_decode(value, offset);
    const std::size_t width = decoded.width == 0 ? 1 : decoded.width;
    return std::min(value.size(), offset + width);
}

std::size_t utf8_codepoint_count(const std::string& value) {
    std::size_t count = 0;
    for (std::size_t offset = 0; offset < value.size();
         offset = utf8_next(value, offset)) {
        ++count;
    }
    return count;
}

std::string ellipsize(const TextMeasure& measure, const std::string& value,
                      float size, float max_width) {
    if (value.empty() || max_width <= 0.0f ||
        measure(size, value) <= max_width) {
        return value;
    }

    constexpr const char* kSuffix = "...";
    const std::string suffix(kSuffix);
    if (measure(size, suffix) > max_width) {
        return {};
    }

    // Track the prefix width incrementally. Trailing inline spaces are
    // trimmed before the suffix, so their width is kept separately and
    // subtracted from the candidate instead of re-measuring the prefix.
    const float suffix_width = measure(size, suffix);
    float prefix_width = 0.0f;
    float trailing_space_width = 0.0f;
    std::size_t accepted = 0;
    std::size_t candidate_end = 0;
    while (candidate_end < value.size()) {
        const std::size_t next = utf8_next(value, candidate_end);
        const float glyph_width =
            measure(size, value.substr(candidate_end, next - candidate_end));
        prefix_width += glyph_width;
        if (is_inline_space(value, candidate_end)) {
            trailing_space_width += glyph_width;
        } else {
            trailing_space_width = 0.0f;
        }
        candidate_end = next;
        if (prefix_width - trailing_space_width + suffix_width > max_width) {
            break;
        }
        accepted = candidate_end;
    }

    return trim_right_inline_space(value.substr(0, accepted)) + suffix;
}

std::vector<std::string> wrap_lines(const TextMeasure& measure,
                                    const std::string& value, float size,
                                    float max_width,
                                    std::size_t max_lines) {
    std::vector<std::string> lines;
    if (value.empty() || max_width <= 0.0f || max_lines == 0) {
        return lines;
    }

    std::size_t start = 0;
    while (start < value.size() && lines.size() < max_lines) {
        start = skip_inline_space(value, start);
        if (start >= value.size()) {
            break;
        }

        if (lines.size() + 1 == max_lines) {
            const std::size_t newline = value.find('\n', start);
            std::string last = value.substr(start, newline == std::string::npos
                                                      ? std::string::npos
                                                      : newline - start);
            if (newline != std::string::npos && newline + 1 < value.size()) {
                last = trim_right_inline_space(std::move(last)) + "...";
            }
            lines.push_back(ellipsize(measure, last, size, max_width));
            break;
        }

        std::size_t cursor = start;
        std::size_t fitting_end = start;
        std::size_t last_break = start;
        float line_width = 0.0f;
        bool forced_break = false;

        while (cursor < value.size()) {
            if (value[cursor] == '\n') {
                fitting_end = cursor;
                cursor += 1;
                forced_break = true;
                break;
            }

            const std::size_t next = utf8_next(value, cursor);
            line_width += measure(size, value.substr(cursor, next - cursor));
            if (line_width > max_width) {
                break;
            }

            fitting_end = next;
            if (is_inline_space(value, cursor)) {
                last_break = cursor;
            }
            cursor = next;
        }

        if (fitting_end == start) {
            fitting_end = utf8_next(value, start);
        }

        std::size_t line_end = fitting_end;
        std::size_t next_start = fitting_end;
        if (!forced_break && last_break > start && cursor < value.size()) {
            line_end = last_break;
            next_start = skip_inline_space(value, last_break);
        } else if (forced_break) {
            next_start = cursor;
        }

        std::string line = trim_right_inline_space(
            value.substr(start, line_end - start));
        if (line.empty()) {
            line = value.substr(start, fitting_end - start);
            next_start = fitting_end;
        }
        lines.push_back(std::move(line));
        start = next_start;
    }

    return lines;
}

namespace {

std::vector<std::string> verbatim_rows(const TextMeasure& measure,
                                      const std::string& value, float size,
                                      float max_width,
                                      std::size_t cursor_byte,
                                      std::size_t* cursor_line) {
    std::vector<std::string> lines;
    if (max_width <= 0.0f) return lines;
    std::string current;
    float width = 0.0f;
    for (std::size_t offset = 0; offset < value.size();) {
        if (value[offset] == '\n') {
            lines.push_back(std::move(current));
            current.clear();
            width = 0.0f;
            ++offset;
            continue;
        }
        const std::size_t next = utf8_next(value, offset);
        const std::string glyph = value.substr(offset, next - offset);
        const float glyph_width = measure(size, glyph);
        if (!current.empty() && width + glyph_width > max_width) {
            lines.push_back(std::move(current));
            current.clear();
            width = 0.0f;
        }
        if (cursor_line != nullptr && offset == cursor_byte)
            *cursor_line = lines.size();
        current += glyph;
        width += glyph_width;
        offset = next;
    }
    lines.push_back(std::move(current));
    return lines;
}

}  // namespace

std::vector<std::string> wrap_verbatim_lines(const TextMeasure& measure,
                                            const std::string& value,
                                            float size, float max_width) {
    return verbatim_rows(measure, value, size, max_width,
                         std::numeric_limits<std::size_t>::max(), nullptr);
}

TextViewport editor_text_viewport(const TextMeasure& measure,
                                  const std::string& value,
                                  std::size_t cursor, float size,
                                  float max_width, std::size_t visible_lines) {
    TextViewport viewport;
    if (visible_lines == 0 || max_width <= 0.0f) return viewport;
    std::size_t cursor_byte = 0;
    for (std::size_t index = 0; index < cursor && cursor_byte < value.size();
         ++index) cursor_byte = utf8_next(value, cursor_byte);
    std::string display = value;
    display.insert(cursor_byte, "|");
    auto all = verbatim_rows(measure, display, size, max_width, cursor_byte,
                             &viewport.cursor_line);
    viewport.total_lines = all.size();
    viewport.first_line = viewport.cursor_line >= visible_lines
                              ? viewport.cursor_line - visible_lines + 1
                              : 0;
    const std::size_t end = std::min(all.size(), viewport.first_line + visible_lines);
    for (std::size_t index = viewport.first_line; index < end; ++index)
        viewport.lines.push_back(std::move(all[index]));
    return viewport;
}

}  // namespace tg3ds::ui
