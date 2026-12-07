// AyuGram NX — the edit-history viewer.

#include "ayu_views.hpp"

#include <switch.h>

#include <SDL2/SDL.h>

#include <algorithm>
#include <string>
#include <vector>

#include "draw.hpp"
#include "strings.hpp"
#include "theme.hpp"

namespace sporegram::ui::ayu_views {
namespace {

namespace d = sporegram::draw;
namespace t = sporegram::theme;

// Greedy wrapping on code points, breaking at spaces when there is one —
// CJK text has none and breaks anywhere, which is also right for it.
std::vector<std::string> wrap(const std::string& text, float size, float width) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t newline = text.find('\n', start);
        const std::string paragraph = text.substr(
            start, newline == std::string::npos ? std::string::npos : newline - start);
        std::string line;
        std::size_t last_space = std::string::npos;
        for (std::size_t i = 0; i < paragraph.size();) {
            std::size_t n = 1;
            const unsigned char c = static_cast<unsigned char>(paragraph[i]);
            if (c >= 0xF0) n = 4; else if (c >= 0xE0) n = 3; else if (c >= 0xC0) n = 2;
            const std::string next = line + paragraph.substr(i, n);
            if (!line.empty() && d::measure(size, next) > width) {
                if (last_space != std::string::npos && last_space > 0) {
                    lines.push_back(line.substr(0, last_space));
                    line = line.substr(last_space + 1);
                } else {
                    lines.push_back(line);
                    line.clear();
                }
                last_space = std::string::npos;
                continue;
            }
            if (paragraph[i] == ' ') last_space = line.size();
            line = next;
            i += n;
        }
        lines.push_back(line);
        if (newline == std::string::npos) break;
        start = newline + 1;
    }
    return lines;
}

}  // namespace

void show_versions(const tg3ds::Message& message,
                   const std::function<void()>& keep_alive) {
    // Every version as one block: the saved ones, then the text as it is now.
    struct Block { std::string heading; std::string body; bool current; };
    std::vector<Block> blocks;
    for (std::size_t i = 0; i < message.previous_versions.size(); ++i) {
        const std::string& line = message.previous_versions[i];
        const std::size_t gap = line.find("  ");
        blocks.push_back({std::string{tr("Версия ", "Version ")} + std::to_string(i + 1) +
                              (gap == std::string::npos ? "" : "  ·  " + line.substr(0, gap)),
                          gap == std::string::npos ? line : line.substr(gap + 2), false});
    }
    blocks.push_back({message.deleted ? tr("Последняя версия (удалено)", "Last version (deleted)")
                                      : tr("Сейчас", "Now"),
                      message.text.empty() ? message.attachment : message.text, true});

    PadState pad;
    padInitializeDefault(&pad);
    padUpdate(&pad);
    float scroll = 0.0f;
    while (appletMainLoop()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) return;
        }
        if (keep_alive) keep_alive();
        padUpdate(&pad);
        const std::uint64_t down = padGetButtonsDown(&pad);
        const std::uint64_t held = padGetButtons(&pad);
        if (down & (HidNpadButton_B | HidNpadButton_A | HidNpadButton_Plus)) return;
        if (held & (HidNpadButton_Down | HidNpadButton_StickLDown)) scroll += 12.0f;
        if (held & (HidNpadButton_Up | HidNpadButton_StickLUp)) scroll -= 12.0f;
        scroll = std::max(0.0f, scroll);

        SDL_Renderer* renderer = d::renderer();
        SDL_SetRenderDrawColor(renderer, t::kCrust.r, t::kCrust.g, t::kCrust.b, 0xFF);
        SDL_RenderClear(renderer);
        const float w = d::width();
        const float h = d::height();
        d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

        const float left = t::metric::kPadding * 2.0f;
        const float text_w = w - left * 2.0f;
        d::text(left, 28.0f, t::type::kTitle, t::kText,
                tr("История изменений", "Edit history"), d::Face::Bold);
        d::text(left, 60.0f, t::type::kMeta, t::kSubtext0,
                message.author + "  ·  " + message.time);

        const float top = 92.0f;
        const float bottom = h - t::metric::kFooterHeight;
        d::push_clip(0, top, w, bottom - top);
        float y = top - scroll;
        for (const Block& block : blocks) {
            const auto lines = wrap(block.body, t::type::kBody, text_w - 24.0f);
            const float line_h = d::line_height(t::type::kBody);
            const float card_h = 34.0f + line_h * static_cast<float>(lines.size()) + 12.0f;
            d::rounded(left, y, text_w, card_h, 8.0f,
                       block.current ? t::kOutgoing : t::kSurface0);
            d::text(left + 12.0f, y + 8.0f, t::type::kMeta,
                    block.current ? t::kMauve : t::kOverlay0, block.heading);
            float ly = y + 34.0f;
            for (const std::string& line : lines) {
                d::text(left + 12.0f, ly, t::type::kBody, t::kText, line);
                ly += line_h;
            }
            y += card_h + 10.0f;
        }
        d::pop_clip();
        // Stop scrolling once the last card is on screen.
        const float content = y + scroll - top;
        scroll = std::min(scroll, std::max(0.0f, content - (bottom - top)));

        d::rect(0, bottom, w, t::metric::kFooterHeight, t::kCrust);
        d::rect(0, bottom, w, 1.0f, t::kSurface1);
        d::text(t::metric::kPadding,
                bottom + (t::metric::kFooterHeight - t::type::kMeta) / 2.0f,
                t::type::kMeta, t::kSubtext0,
                tr("Вверх/вниз — прокрутка   B — закрыть", "Up/Down scroll   B close"));
        SDL_RenderPresent(renderer);
    }
}

}  // namespace sporegram::ui::ayu_views
