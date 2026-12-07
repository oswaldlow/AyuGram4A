// Sporegram — shell probe: the two-pane layout, empty.
//
// Deliberately self-contained. It answers the questions that must be settled
// before twenty view files are moved onto a new backend, and each of them is
// a question about the console rather than about Telegram:
//
//   - does SDL2 come up, and at what size in each mode
//   - does the Switch's shared system font render Cyrillic through freetype
//   - do the two-pane proportions read well on a 6.2" handheld screen
//   - does the adaptive switch to one pane happen at the right moment
//   - does ZL/ZR focus movement feel right
//
// Nothing here talks to Telegram. The rows and bubbles are fixtures.
//
// The drawing helpers below are written the way the real backend will be:
// rounded rectangles built from a rect and four circles, exactly as
// upstream's render.cpp builds them on citro2d. If the shapes look right
// here, that approach transfers.

#include <switch.h>

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace {

// ── Catppuccin Mocha, the palette SSBot already ships ─────────────────────────
// Named for their role, matching SSBot's own constants so the two applications
// stay in step.
struct Rgb {
    Uint8 r, g, b;
};

constexpr Rgb kBg{0x1E, 0x1E, 0x2E};          // Base
constexpr Rgb kCard{0x18, 0x18, 0x25};        // Mantle
constexpr Rgb kCardSel{0x31, 0x32, 0x44};     // Surface0
constexpr Rgb kBorderSel{0xCB, 0xA6, 0xF7};   // Mauve
constexpr Rgb kBorderDim{0x45, 0x47, 0x5A};   // Surface1
constexpr Rgb kBar{0x11, 0x11, 0x1B};         // Crust
constexpr Rgb kText{0xCD, 0xD6, 0xF4};        // Text
constexpr Rgb kTextDim{0xA6, 0xAD, 0xC8};     // Subtext0
constexpr Rgb kAccent{0xCB, 0xA6, 0xF7};      // Mauve
constexpr Rgb kGreen{0xA6, 0xE3, 0xA1};       // Green
constexpr Rgb kBlue{0x89, 0xB4, 0xFA};        // Blue

SDL_Renderer* g_renderer = nullptr;

void set_color(Rgb c, Uint8 alpha = 255) {
    SDL_SetRenderDrawColor(g_renderer, c.r, c.g, c.b, alpha);
}

void fill_rect(float x, float y, float w, float h, Rgb c, Uint8 alpha = 255) {
    set_color(c, alpha);
    const SDL_FRect rect{x, y, w, h};
    SDL_RenderFillRectF(g_renderer, &rect);
}

// Filled circle by horizontal spans. A triangle fan through SDL_RenderGeometry
// would match upstream's citro2d circle more literally, but spans need no
// vertex buffer and cost nothing at the radii a rounded corner uses.
void fill_circle(float cx, float cy, float radius, Rgb c, Uint8 alpha = 255) {
    set_color(c, alpha);
    const int r = static_cast<int>(std::ceil(radius));
    for (int dy = -r; dy <= r; ++dy) {
        const float dx = std::sqrt(std::max(0.0f, radius * radius -
                                            static_cast<float>(dy) * dy));
        const SDL_FRect span{cx - dx, cy + static_cast<float>(dy), dx * 2.0f, 1.0f};
        SDL_RenderFillRectF(g_renderer, &span);
    }
}

// The same decomposition upstream uses: a cross of two rectangles plus four
// corner circles. Kept identical so the real backend can inherit it verbatim.
void fill_rounded(float x, float y, float w, float h, float radius, Rgb c,
                  Uint8 alpha = 255) {
    radius = std::max(0.0f, std::min(radius, std::min(w, h) / 2.0f));
    if (radius < 0.75f) {
        fill_rect(x, y, w, h, c, alpha);
        return;
    }
    fill_rect(x + radius, y, w - radius * 2.0f, h, c, alpha);
    fill_rect(x, y + radius, radius, h - radius * 2.0f, c, alpha);
    fill_rect(x + w - radius, y + radius, radius, h - radius * 2.0f, c, alpha);
    fill_circle(x + radius, y + radius, radius, c, alpha);
    fill_circle(x + w - radius, y + radius, radius, c, alpha);
    fill_circle(x + radius, y + h - radius, radius, c, alpha);
    fill_circle(x + w - radius, y + h - radius, radius, c, alpha);
}

// ── Text ─────────────────────────────────────────────────────────────────────
// The Switch carries its own UI fonts, so nothing needs bundling. The Standard
// face covers Latin, Cyrillic and kana — the console's own interface is
// localised into Russian out of it.

enum class Face { Body, Title, Small };

struct TextCacheKey {
    std::string text;
    int face;
    Uint32 rgb;
    bool operator<(const TextCacheKey& other) const {
        return std::tie(text, face, rgb) <
               std::tie(other.text, other.face, other.rgb);
    }
};

struct Texture {
    SDL_Texture* texture = nullptr;
    int w = 0;
    int h = 0;
};

TTF_Font* g_body = nullptr;
TTF_Font* g_title = nullptr;
TTF_Font* g_small = nullptr;
std::map<TextCacheKey, Texture> g_text_cache;

TTF_Font* face_font(Face face) {
    switch (face) {
        case Face::Title: return g_title;
        case Face::Small: return g_small;
        default: return g_body;
    }
}

// Rendering a string to a texture costs a rasterisation pass, so a frame that
// redraws twenty labels every vsync must not do it twenty times a frame. The
// real backend will want a glyph atlas; a string cache is enough to prove the
// layout without pretending the performance question is answered.
const Texture& text_texture(const std::string& text, Face face, Rgb color) {
    const Uint32 packed = (static_cast<Uint32>(color.r) << 16) |
                          (static_cast<Uint32>(color.g) << 8) | color.b;
    const TextCacheKey key{text, static_cast<int>(face), packed};
    auto it = g_text_cache.find(key);
    if (it != g_text_cache.end()) {
        return it->second;
    }

    Texture entry;
    const SDL_Color sdl_color{color.r, color.g, color.b, 255};
    if (SDL_Surface* surface =
            TTF_RenderUTF8_Blended(face_font(face), text.c_str(), sdl_color)) {
        entry.texture = SDL_CreateTextureFromSurface(g_renderer, surface);
        entry.w = surface->w;
        entry.h = surface->h;
        SDL_FreeSurface(surface);
    }
    return g_text_cache.emplace(key, entry).first->second;
}

void draw_text(float x, float y, const std::string& text, Face face, Rgb color) {
    const Texture& entry = text_texture(text, face, color);
    if (entry.texture == nullptr) return;
    const SDL_FRect dst{x, y, static_cast<float>(entry.w),
                        static_cast<float>(entry.h)};
    SDL_RenderCopyF(g_renderer, entry.texture, nullptr, &dst);
}

float text_width(const std::string& text, Face face) {
    int w = 0, h = 0;
    TTF_SizeUTF8(face_font(face), text.c_str(), &w, &h);
    return static_cast<float>(w);
}

// Clip a label to a width by trimming whole UTF-8 characters and appending an
// ellipsis. Trimming by byte would cut a Cyrillic character in half and render
// a replacement glyph.
std::string elide(const std::string& text, Face face, float max_width) {
    if (text_width(text, face) <= max_width) return text;
    std::string out = text;
    while (!out.empty()) {
        do {
            out.pop_back();
        } while (!out.empty() &&
                 (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80);
        if (text_width(out + "…", face) <= max_width) break;
    }
    return out + "…";
}

bool init_fonts() {
    if (TTF_Init() != 0) return false;

    if (R_FAILED(plInitialize(PlServiceType_User))) return false;

    PlFontData font{};
    if (R_FAILED(plGetSharedFontByType(&font, PlSharedFontType_Standard))) {
        return false;
    }

    // One RWops per face: SDL_ttf takes ownership of the stream it opens, so
    // three faces need three streams over the same shared buffer.
    auto open = [&](int points) -> TTF_Font* {
        SDL_RWops* stream = SDL_RWFromMem(font.address, font.size);
        if (stream == nullptr) return nullptr;
        return TTF_OpenFontRW(stream, 1 /* SDL_ttf closes the stream */, points);
    };

    g_title = open(30);
    g_body = open(24);
    g_small = open(20);
    return g_title != nullptr && g_body != nullptr && g_small != nullptr;
}

// ── Fixtures ─────────────────────────────────────────────────────────────────
// Russian on purpose: proving Cyrillic renders is half the point of the probe.

struct Row {
    std::string title;
    std::string preview;
    int unread;
};

const std::vector<Row>& fixture_rows() {
    static const std::vector<Row> rows{
        {"PEREAi | Нейросеть для фото", "Реактивация пользователя", 1},
        {"Покебол с предсказанием", "Кушать подано: анонсировали новый сериал", 0},
        {"Банановое АИ (Nanobanana)", "Жалоба 1/3 Пользователь: @crrrypton", 3},
        {"канал украденных шуток", "Фотография", 2},
        {"Tech Talk", "Россияне массово жалуются на сбои Steam", 0},
        {"Sporegram", "Порт дошёл до Telegram и завершил обмен", 0},
    };
    return rows;
}

struct Bubble {
    std::string text;
    bool outgoing;
};

const std::vector<Bubble>& fixture_bubbles() {
    static const std::vector<Bubble> bubbles{
        {"Кушать подано: анонсировали новый", false},
        {"сериал по «Едоку» (EAT-MAN)!", false},
        {"Аниме получит название", false},
        {"«Едок: Избыточный заказ».", false},
        {"Отлично, посмотрю", true},
        {"Тизер уже вышел?", true},
    };
    return bubbles;
}

// ── Layout ───────────────────────────────────────────────────────────────────

struct Layout {
    bool two_pane = false;
    float width = 1280.0f;
    float height = 720.0f;
    float left_x = 0.0f, left_w = 0.0f;
    float right_x = 0.0f, right_w = 0.0f;
    float bar_h = 56.0f;
    float pad = 16.0f;
};

// Docked shows both panes, handheld shows one. The decision is taken from the
// actual renderer size rather than from appletGetOperationMode, so an
// unexpected resolution still lands somewhere sensible instead of laying out
// two panes across 1280 px because the console reported "docked".
Layout compute_layout(int width, int height) {
    Layout layout;
    layout.width = static_cast<float>(width);
    layout.height = static_cast<float>(height);
    layout.two_pane = width >= 1600;

    if (layout.two_pane) {
        layout.left_w = layout.width * 0.29f;  // ~557 px at 1920
        layout.left_x = 0.0f;
        layout.right_x = layout.left_w;
        layout.right_w = layout.width - layout.left_w;
    } else {
        layout.left_x = 0.0f;
        layout.left_w = layout.width;
        layout.right_x = 0.0f;
        layout.right_w = layout.width;
    }
    return layout;
}

// ── Panes ────────────────────────────────────────────────────────────────────

void draw_chat_list(const Layout& layout, bool focused, std::size_t selected) {
    const float x = layout.left_x;
    const float w = layout.left_w;

    fill_rect(x, 0, w, layout.height, kCard);
    fill_rect(x, 0, w, layout.bar_h, kBar);
    draw_text(x + layout.pad, 14, "Поиск", Face::Body, kTextDim);

    if (!layout.two_pane) {
        const std::string hint = "ZR →";
        draw_text(x + w - text_width(hint, Face::Small) - layout.pad, 18, hint,
                  Face::Small, kAccent);
    }

    const float row_h = 76.0f;
    float y = layout.bar_h + 8.0f;
    for (std::size_t index = 0; index < fixture_rows().size(); ++index) {
        if (y + row_h > layout.height) break;
        const Row& row = fixture_rows()[index];
        const bool is_selected = index == selected;

        if (is_selected) {
            fill_rounded(x + 8, y, w - 16, row_h - 6, 10,
                         focused ? kCardSel : kBg);
            if (focused) {
                fill_rounded(x + 8, y, 4, row_h - 6, 2, kBorderSel);
            }
        }

        // Avatar placeholder — a coloured disc with the first character, the
        // same shape upstream's render::avatar draws.
        const float avatar_r = 24.0f;
        fill_circle(x + layout.pad + avatar_r, y + row_h / 2 - 3, avatar_r,
                    index % 2 == 0 ? kBlue : kGreen);

        const float text_x = x + layout.pad + avatar_r * 2 + 12;
        const float text_w = w - (text_x - x) - layout.pad - 40;
        draw_text(text_x, y + 8, elide(row.title, Face::Body, text_w),
                  Face::Body, kText);
        draw_text(text_x, y + 38, elide(row.preview, Face::Small, text_w),
                  Face::Small, kTextDim);

        if (row.unread > 0) {
            const std::string badge = std::to_string(row.unread);
            const float bw = text_width(badge, Face::Small) + 16;
            fill_rounded(x + w - bw - layout.pad, y + 24, bw, 26, 13, kAccent);
            draw_text(x + w - bw - layout.pad + 8, y + 26, badge, Face::Small,
                      kBar);
        }
        y += row_h;
    }
}

void draw_conversation(const Layout& layout, bool focused) {
    const float x = layout.right_x;
    const float w = layout.right_w;

    fill_rect(x, 0, w, layout.height, kBg);
    fill_rect(x, 0, w, layout.bar_h, kBar);
    draw_text(x + layout.pad, 12, "Покебол с предсказанием", Face::Title, kText);

    if (!layout.two_pane) {
        const std::string hint = "← ZL";
        draw_text(x + layout.pad, 18, hint, Face::Small, kAccent);
        draw_text(x + layout.pad + text_width(hint, Face::Small) + 16, 12,
                  "Покебол с предсказанием", Face::Title, kText);
    }

    if (focused && layout.two_pane) {
        fill_rect(x, 0, 3, layout.height, kBorderSel);
    }

    const float compose_h = 64.0f;
    float y = layout.bar_h + 16.0f;
    for (const Bubble& bubble : fixture_bubbles()) {
        const float tw = text_width(bubble.text, Face::Body);
        const float bw = tw + 28;
        const float bh = 44.0f;
        if (y + bh > layout.height - compose_h - 8) break;

        const float bx = bubble.outgoing ? x + w - bw - layout.pad
                                         : x + layout.pad;
        fill_rounded(bx, y, bw, bh, 14,
                     bubble.outgoing ? Rgb{0x31, 0x32, 0x44} : kCard);
        draw_text(bx + 14, y + 8, bubble.text, Face::Body, kText);
        y += bh + 8;
    }

    // Compose bar
    fill_rect(x, layout.height - compose_h, w, compose_h, kBar);
    fill_rounded(x + layout.pad, layout.height - compose_h + 10,
                 w - layout.pad * 2 - 64, compose_h - 20, 16, kCardSel);
    draw_text(x + layout.pad + 16, layout.height - compose_h + 18,
              "Y — написать сообщение…", Face::Small, kTextDim);
    fill_circle(x + w - layout.pad - 22, layout.height - compose_h / 2, 22,
                kAccent);
}

}  // namespace

int main(int, char**) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        return EXIT_FAILURE;
    }

    SDL_Window* window = SDL_CreateWindow("Sporegram", SDL_WINDOWPOS_CENTERED,
                                          SDL_WINDOWPOS_CENTERED, 1920, 1080,
                                          SDL_WINDOW_SHOWN);
    if (window == nullptr) {
        SDL_Quit();
        return EXIT_FAILURE;
    }

    g_renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (g_renderer == nullptr) {
        SDL_DestroyWindow(window);
        SDL_Quit();
        return EXIT_FAILURE;
    }
    SDL_SetRenderDrawBlendMode(g_renderer, SDL_BLENDMODE_BLEND);

    if (!init_fonts()) {
        // Without a font there is nothing to look at, and a blank screen would
        // be indistinguishable from a hang. Paint the failure instead.
        for (int frame = 0; frame < 600 && appletMainLoop(); ++frame) {
            fill_rect(0, 0, 1920, 1080, Rgb{0x58, 0x1a, 0x2a});
            SDL_RenderPresent(g_renderer);
        }
        SDL_Quit();
        return EXIT_FAILURE;
    }

    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    bool left_focused = true;
    std::size_t selected = 0;

    while (appletMainLoop()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) goto done;
        }

        padUpdate(&pad);
        const u64 down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_Plus) break;
        if (down & (HidNpadButton_ZL | HidNpadButton_L)) left_focused = true;
        if (down & (HidNpadButton_ZR | HidNpadButton_R)) left_focused = false;
        if (left_focused) {
            if ((down & (HidNpadButton_Down | HidNpadButton_StickLDown)) &&
                selected + 1 < fixture_rows().size()) {
                ++selected;
            }
            if ((down & (HidNpadButton_Up | HidNpadButton_StickLUp)) &&
                selected > 0) {
                --selected;
            }
        }

        int width = 0, height = 0;
        SDL_GetRendererOutputSize(g_renderer, &width, &height);
        const Layout layout = compute_layout(width, height);

        fill_rect(0, 0, layout.width, layout.height, kBg);

        if (layout.two_pane) {
            draw_chat_list(layout, left_focused, selected);
            draw_conversation(layout, !left_focused);
        } else if (left_focused) {
            draw_chat_list(layout, true, selected);
        } else {
            draw_conversation(layout, true);
        }

        // A corner readout, so a wrong resolution or a missed dock transition
        // is visible rather than inferred from the layout looking odd.
        char status[96];
        std::snprintf(status, sizeof(status), "%dx%d · %s · %s", width, height,
                      layout.two_pane ? "2 панели" : "1 панель",
                      left_focused ? "список" : "чат");
        draw_text(layout.width - text_width(status, Face::Small) - 12,
                  layout.height - 26, status, Face::Small, kBorderDim);

        SDL_RenderPresent(g_renderer);
    }

done:
    for (auto& entry : g_text_cache) {
        if (entry.second.texture != nullptr) SDL_DestroyTexture(entry.second.texture);
    }
    TTF_CloseFont(g_small);
    TTF_CloseFont(g_body);
    TTF_CloseFont(g_title);
    TTF_Quit();
    plExit();
    SDL_DestroyRenderer(g_renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return EXIT_SUCCESS;
}
