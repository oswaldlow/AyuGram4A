#include <cassert>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "tg3ds/ui/conversation_view.hpp"
#include "tg3ds/ui/message_actions_view.hpp"
#include "tg3ds/ui/qr_code.hpp"
#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/ui/text_layout.hpp"

namespace {

float fixed_width(void* context, float size, const std::string& text) {
    if (context != nullptr) ++*static_cast<std::size_t*>(context);
    return static_cast<float>(tg3ds::ui::utf8_codepoint_count(text)) * size * 8;
}

void test_cursor_viewport() {
    const tg3ds::ui::TextMeasure measure{nullptr, fixed_width};
    const std::string text = "Line one\nLine two\nLine three\nLine four\nLine five\nLine six\nCURSOR AT END";
    const auto bottom = tg3ds::ui::editor_text_viewport(
        measure, text, tg3ds::ui::utf8_codepoint_count(text), 1, 160, 4);
    assert(bottom.total_lines == 7 && bottom.first_line == 3);
    assert(bottom.lines.size() == 4 && bottom.lines.back() == "CURSOR AT END|");
    for (const auto& line : bottom.lines) assert(line.find('\n') == std::string::npos);
    const auto top = tg3ds::ui::editor_text_viewport(measure, text, 2, 1, 160, 4);
    assert(top.first_line == 0 && top.lines.front() == "Li|ne one");
    const auto unicode = tg3ds::ui::editor_text_viewport(measure, "Привет🔥\n", 8, 1, 160, 4);
    assert(unicode.lines.back() == "|");
    const auto long_line = tg3ds::ui::editor_text_viewport(
        measure, std::string(512, 'a') + "END", 515, 1, 160, 4);
    assert(long_line.lines.back().find("END|") != std::string::npos);
    assert(long_line.first_line > 0);
    const auto preview = tg3ds::ui::wrap_lines(measure, text, 1, 160, 4);
    assert(preview.size() == 4);
    for (const auto& line : preview) assert(line.find('\n') == std::string::npos);
}

void test_full_history_and_cache_budget() {
    std::size_t measurements = 0;
    const tg3ds::ui::TextMeasure measure{&measurements, fixed_width};
    tg3ds::ui::RichTextDocumentCache cache;
    tg3ds::Message message;
    for (int i = 0; i < 70; ++i) {
        if (i) message.text += '\n';
        message.text += "Line " + std::to_string(i);
    }
    const auto& all = cache.lines(0, message, {}, 0, measure, 1, 272);
    assert(all.size() == 70 && all.back().runs.back().text == "Line 69");
    assert(cache.line_count(0, message, {}, 0, measure, 1, 272) == 70);
    const auto previous_measurements = measurements;
    assert(cache.line_count(0, message, {}, 0, measure, 1, 272) == 70);
    assert(measurements == previous_measurements);
    for (std::size_t i = 1; i < 40; ++i) {
        tg3ds::Message other;
        // A valid 4096-character Telegram message with the highest newline
        // density exercises row allocation rather than only normal prose.
        other.text.assign(4096, '\n');
        const std::size_t count = cache.line_count(i, other, {}, 0, measure, 1, 272);
        assert(count == 4096);
        assert(cache.cached_messages() <= tg3ds::ui::RichTextDocumentCache::kRowCacheMessages);
        assert(cache.cached_row_bytes() <= tg3ds::ui::RichTextDocumentCache::kRowCacheBytes);
    }
    const auto before_metrics = measurements;
    assert(cache.line_count(0, message, {}, 0, measure, 1, 272) == 70);
    assert(measurements == before_metrics); // Evicted rows keep complete metrics.
    assert(cache.lines(0, message, {}, 0, measure, 1, 272).back().runs.back().text == "Line 69");
    message.text += "\nChanged tail";
    assert(cache.line_count(0, message, {}, 0, measure, 1, 272) == 71);
}

void test_action_rows_fit() {
    for (std::size_t count = 1; count <= 5; ++count) {
        float previous_bottom = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto row = tg3ds::ui::message_action_row_geometry(count, i);
            assert(row.y >= 56 && row.height >= 28);
            assert(row.y >= previous_bottom && row.y + row.height <= 218);
            previous_bottom = row.y + row.height;
        }
    }
}

void test_author_and_dates() {
    tg3ds::AppModel model;
    model.dialogs.resize(1);
    model.selected_dialog = 0;
    model.dialogs.front().kind = tg3ds::DialogKind::Group;
    tg3ds::Message message;
    assert(tg3ds::ui::conversation_shows_author(model, message));
    message.outgoing = true;
    assert(!tg3ds::ui::conversation_shows_author(model, message));
    message.outgoing = false;
    message.service = true;
    assert(!tg3ds::ui::conversation_shows_author(model, message));
    message.service = false;
    model.dialogs.front().kind = tg3ds::DialogKind::Direct;
    assert(!tg3ds::ui::conversation_shows_author(model, message));
    model.active_topic_id = 42;
    assert(tg3ds::ui::conversation_shows_author(model, message));
    assert(tg3ds::ui::conversation_date_label(0).empty());
    assert(tg3ds::ui::conversation_date_label(1725494400) == "05 Sep 2024");
    assert(tg3ds::ui::conversation_date_label(1725580800) == "06 Sep 2024");
}

void test_full_long_url() {
    const tg3ds::ui::TextMeasure measure{nullptr, fixed_width};
    const std::string url = "https://example.com/" + std::string(900, 'x') + "?tail=Привет🔥";
    const auto lines = tg3ds::ui::wrap_verbatim_lines(measure, url, 1, 272);
    assert(lines.size() > 8);
    std::string restored;
    for (const auto& line : lines) {
        assert(line.find('\n') == std::string::npos);
        assert(fixed_width(nullptr, 1, line) <= 272);
        restored += line;
    }
    assert(restored == url && restored.find("tail=Привет🔥") != std::string::npos);
    tg3ds::ui::QrCode qr;
    std::string error;
    assert(!tg3ds::ui::encode_qr_payload(url, qr, error));
    assert(tg3ds::ui::encode_qr_payload("https://example.com/", qr, error));
}

} // namespace

int main() {
    setenv("TZ", "UTC", 1);
    tzset();
    test_cursor_viewport();
    test_full_history_and_cache_budget();
    test_action_rows_fit();
    test_author_and_dates();
    test_full_long_url();
    std::cout << "UX render regressions passed\n";
}
