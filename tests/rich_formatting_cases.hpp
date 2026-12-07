#pragma once
#include "tg3ds/ui/rich_text.hpp"
#include "tg3ds/ui/message_links.hpp"
#include "tg3ds/ui/unicode.hpp"
#include <cassert>
#include <cmath>
#include <limits>

inline void test_rich_formatting() {
    using namespace tg3ds;
    using namespace tg3ds::ui;
    const TextMeasure measure{nullptr,
        [](void*, float, const std::string& text) { return float(utf8_codepoint_count(text) * 10); },
        [](void*, float, const std::string& text, std::uint16_t style) {
            // These deliberately unequal face advances catch using plain metrics.
            if (text == "👩🏽‍💻") return 14.0f;
            return float(utf8_codepoint_count(text) * ((style & TextBold) ? 12 : 10));
        }};
    const auto layout = [&](const Message& message, float width = 272, std::size_t limit = 10000) {
        return layout_message_rich_text(measure, message, {}, 1, width, limit);
    };
    const auto text_of = [](const RichTextLine& line) {
        std::string text; for (const auto& run : line.runs) text += run.text; return text;
    };
    Message m; m.id = 1; m.text = "A🔥BCDE";
    m.entities = {{MessageEntityKind::Bold, 3, 3, {}, 0},
                  {MessageEntityKind::Italic, 4, 1, {}, 0},
                  {MessageEntityKind::Underline, 4, 2, {}, 0}};
    auto lines = layout(m);
    assert(lines.size() == 1 && lines[0].width == 66);
    assert(lines[0].runs.size() == 5);
    assert(lines[0].runs[1].text == "B" && lines[0].runs[1].style == TextBold);
    assert(lines[0].runs[2].text == "C" && lines[0].runs[2].style == (TextBold|TextItalic|TextUnderline));
    lines = layout(m, 44);
    assert(lines.size() == 2 && text_of(lines[0]) == "A🔥BC" && text_of(lines[1]) == "DE");
    for (const auto& line : lines) assert(line.width <= 44);
    m.text = "👩🏽‍💻ok"; m.entities.clear();
    lines = layout(m, 24);
    assert(lines.size() == 2 && text_of(lines[0]) == "👩🏽‍💻o" && lines[0].width == 24);
    m.text = "Intro\n  x = 1;\n\treturn x;\nEnd";
    m.entities = {{MessageEntityKind::Pre, 6, 20, "cpp", 0}};
    // Pre spans exactly the two code lines including their intervening newline.
    m.entities[0].length = 20; // final newline included by malformed-but-readable input
    lines = layout(m, 100);
    assert(text_of(lines[0]) == "Intro");
    assert(text_of(lines[1]) == "  x = 1;" && lines[1].indent == 8);
    assert(lines[1].block_style == TextPre && (lines[1].runs[0].style & TextMono));
    assert(text_of(lines[2]).rfind("    ", 0) == 0);
    for (const auto& line : lines) assert(line.width <= 100);
    m.text = "beforeQuotedafter";
    m.entities = {{MessageEntityKind::Blockquote, 6, 6, {}, 0},
                  {MessageEntityKind::Bold, 6, 6, {}, 0}};
    lines = layout(m);
    assert(lines.size() == 3 && text_of(lines[1]) == "Quoted" && lines[1].width == 80);
    assert(lines[1].block_style == TextQuote && lines[1].runs[0].style & TextBold);
    m.text = "A🔥 secret tail";
    m.entities = {{MessageEntityKind::Spoiler, 4, 6, {}, 0}};
    assert(spoiler_safe_text(m) == "A🔥 [Spoiler] tail");
    auto revealed = MessageRevealState{};
    assert(!revealed.revealed(m)); revealed.toggle(m); assert(revealed.revealed(m));
    auto edited = m; edited.text += "!"; assert(!revealed.revealed(edited));
    edited = m; edited.entities[0].length = 7; assert(!revealed.revealed(edited));
    revealed.clear(); assert(!revealed.revealed(m));
    m.entities.push_back({MessageEntityKind::Spoiler, 7, 6, {}, 0});
    assert(spoiler_safe_text(m) == "A🔥 [Spoiler]il");
    m.entities = {{MessageEntityKind::Spoiler, 2, 1, {}, 0}};
    assert(spoiler_safe_text(m) == "[Spoiler]");
    lines = layout(m);
    for (const auto& line : lines) for (const auto& run : line.runs) assert(run.style & TextSpoiler);
    m.text = "https://example.com";
    m.entities = {{MessageEntityKind::Url, 0, 19, {}, 0}, {MessageEntityKind::Spoiler, 0, 19, {}, 0}};
    assert(message_links(m).empty() && message_links(m, true).size() == 1);
    m.text = "one two three"; m.entities.clear();
    lines = layout(m, 100, 1);
    assert(lines.size() == 1 && lines[0].width <= 100 && text_of(lines[0]) == "one two...");
    m.text.clear(); for (int i=0;i<100;++i) m.text += "  code\n";
    m.entities = {{MessageEntityKind::Pre, 0, 699, {}, 0}};
    lines = layout(m);
    assert(lines.size() == 100 && text_of(lines.back()) == "  code");
    m.text = "one\ntwo\nthree\nfour\nfive\nAFTER";
    m.entities = {{MessageEntityKind::Blockquote, 0, 23, {}, 0, true}};
    RichTextDocumentCache cache;
    const auto folded_count=cache.line_count(0,m,{},0,measure,1,272);
    assert(folded_count==5);
    const auto& folded=cache.lines(0,m,{},0,measure,1,272);
    assert(text_of(folded[3]).find("More in quote")!=std::string::npos && text_of(folded[4])=="AFTER");
    assert(cache.line_count(0,m,{},0,measure,1,272,true)==6);
    assert(text_of(cache.lines(0,m,{},0,measure,1,272,true)[4])=="five");
    assert(cache.line_count(0,m,{},0,measure,1,272,false)==5);
    m.text = "A❤️B";m.entities={{MessageEntityKind::CustomEmoji,1,1,{},77}};
    CustomEmojiAsset heart;heart.document_id=77;heart.media.kind=MediaKind::Sticker;
    heart.media.mime_type="image/webp";heart.media.thumbnail={0x52};heart.media.alt="❤️";
    lines=layout_message_rich_text(measure,m,{heart},1,272,20);
    assert(lines.size()==1 && lines[0].runs.size()==3 && lines[0].runs[1].drawable_custom_emoji);
    assert(lines[0].runs[1].custom_emoji_id==77 && text_of(lines[0]).find('B')!=std::string::npos);
    m.text = "surrogate🔥"; m.entities = {{MessageEntityKind::Bold, INT32_MAX, INT32_MAX, {}, 0}};
    lines = layout(m); assert(text_of(lines[0]) == m.text && !lines[0].runs[0].style);
}
