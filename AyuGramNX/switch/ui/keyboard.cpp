// AyuGram NX — text entry for single fields, on this client's own keyboard.
//
// Sporegram opened the console's keyboard applet (swkbd) here, for the cloud
// password and the proxy fields. AyuGram NX does not use the system keyboard
// anywhere: this is the same on-screen keyboard the message composer uses —
// QWERTY / ЙЦУКЕН / symbols plus the Chinese (Google Pinyin) and Japanese
// (rōmaji + SKK) input methods — run as a modal loop of its own.
//
// The loop keeps the MTProto connection serviced through `keep_alive` on this
// thread, every frame, exactly as the shell's loop would have: a cloud
// password that takes two minutes to type must not cost the session.

#include "keyboard.hpp"

#include <switch.h>

#include <SDL2/SDL.h>

#include <algorithm>
#include <string>
#include <vector>

#include "composer.hpp"
#include "draw.hpp"
#include "strings.hpp"
#include "theme.hpp"

namespace sporegram::ui::keyboard {
namespace {

namespace d = sporegram::draw;
namespace t = sporegram::theme;

struct HitBox {
    float x, y, w, h;
    std::size_t index;
};

void draw_frame(const Prompt& prompt, const Composer& composer,
                std::uint32_t length, std::uint32_t max_length) {
    SDL_Renderer* renderer = d::renderer();
    SDL_SetRenderDrawColor(renderer, t::kCrust.r, t::kCrust.g, t::kCrust.b, 0xFF);
    SDL_RenderClear(renderer);

    const float w = d::width();
    const float h = d::height();
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    // What is being asked for, where the eye starts.
    const float left = t::metric::kPadding * 2.0f;
    float y = 48.0f;
    d::text(left, y, t::type::kTitle, t::kText, prompt.header, d::Face::Bold);
    y += d::line_height(t::type::kTitle, d::Face::Bold) + 10.0f;
    if (prompt.guide && prompt.guide[0] != '\0') {
        d::text(left, y, t::type::kPreview, t::kSubtext0, prompt.guide);
        y += d::line_height(t::type::kPreview) + 6.0f;
    }
    const std::string counter =
        std::to_string(length) + " / " + std::to_string(max_length);
    d::text(left, y, t::type::kMeta, t::kOverlay0, counter);

    composer.draw();

    // The hint bar, in the place the shell draws its own.
    const float bar_y = h - t::metric::kFooterHeight;
    d::rect(0, bar_y, w, t::metric::kFooterHeight, t::kCrust);
    d::rect(0, bar_y, w, 1.0f, t::kSurface1);
    const std::string hints =
        composer.composing()
            ? std::string{tr("Y/R — вариант   ZL/ZR — выбрать   X — стереть   B — отменить ввод",
                             "Y/R take candidate   ZL/ZR choose   X erase   B drop reading")}
            : std::string{tr("A — клавиша   Y — пробел   X — стереть   L3 — язык   R — готово   B — отмена",
                             "A key   Y space   X erase   L3 language   R done   B cancel")};
    d::text(t::metric::kPadding, bar_y + (t::metric::kFooterHeight - t::type::kMeta) / 2.0f,
            t::type::kMeta, t::kSubtext0, hints);

    SDL_RenderPresent(renderer);
}

}  // namespace

bool show(const Prompt& prompt, std::string& text,
          const std::function<void()>& keep_alive) {
    Composer composer;
    composer.set_masked(prompt.password);
    composer.set_placeholder(prompt.guide ? prompt.guide : "");
    composer.begin_edit(prompt.initial, {});

    std::vector<HitBox> hits;
    composer.set_hit_sink(
        [&hits](float x, float y, float w, float h, std::size_t index) {
            hits.push_back({x, y, w, h, index});
        },
        {});

    PadState pad;
    padInitializeDefault(&pad);
    padUpdate(&pad);  // swallow the press that opened us
    bool was_touching = false;
    float last_x = 0.0f, last_y = 0.0f;

    bool accepted = false;
    bool running = true;
    while (running && appletMainLoop()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) running = false;
        }
        if (keep_alive) keep_alive();

        padUpdate(&pad);
        std::uint64_t down = padGetButtonsDown(&pad);

        // The emoji sheet is part of the composer, but stickers and premium
        // emoji are model data the shell owns; a plain field has no use for
        // them, so the panel tabs past the emoji grid are simply not offered.
        Composer::Result result = composer.handle_input(down);

        HidTouchScreenState touch{};
        const bool touching = hidGetTouchScreenStates(&touch, 1) != 0 && touch.count > 0;
        if (touching) {
            last_x = static_cast<float>(touch.touches[0].x) / d::scale();
            last_y = static_cast<float>(touch.touches[0].y) / d::scale();
        }
        if (!touching && was_touching) {
            for (const HitBox& box : hits) {
                if (last_x >= box.x && last_x < box.x + box.w && last_y >= box.y &&
                    last_y < box.y + box.h) {
                    result = composer.touch_key(box.index / 16, box.index % 16);
                    break;
                }
            }
        }
        was_touching = touching;

        switch (result) {
            case Composer::Result::Send: accepted = true; running = false; break;
            case Composer::Result::Close: running = false; break;
            case Composer::Result::Stickers:
            case Composer::Result::PremiumEmoji:
                composer.show_sheet(false, 0);
                break;
            default: break;
        }
        // The plus button is "done" as well — it is where a console's
        // keyboard puts OK, and R is already taken by candidates in 中/あ.
        if ((down & HidNpadButton_Plus) && !composer.composing() &&
            !composer.has_selection()) {
            accepted = true;
            running = false;
        }

        const std::string& current = composer.text();
        std::uint32_t length = 0;
        for (const char c : current) {
            if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++length;
        }
        hits.clear();
        draw_frame(prompt, composer, length, prompt.max_length);
    }

    if (!accepted) return false;
    std::string result = composer.text();
    // The cap the caller asked for, on whole characters.
    std::uint32_t count = 0;
    std::size_t cut = result.size();
    for (std::size_t i = 0; i < result.size(); ++i) {
        if ((static_cast<unsigned char>(result[i]) & 0xC0) == 0x80) continue;
        if (count == prompt.max_length) { cut = i; break; }
        ++count;
    }
    result.resize(cut);
    text = std::move(result);
    return true;
}

}  // namespace sporegram::ui::keyboard
