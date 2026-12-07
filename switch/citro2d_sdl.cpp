// Sporegram — the citro2d surface, implemented on SDL2 and freetype.
//
// See switch/compat/citro2d.h for why this exists and what deliberately
// differs. In short: the UI layer uses about twenty citro2d calls, all plain
// 2D, so reimplementing them ports all twenty-four citro-coupled files at once
// with no edit to any of them.
//
// Text is drawn glyph by glyph from a cache keyed on (face, pixel size,
// codepoint). That is how citro2d works too — it packs glyphs into an atlas and
// draws quads — and it is what keeps measurement and drawing in agreement: both
// walk the same advances. Rendering whole strings to textures instead would be
// simpler, but then a measured width and a drawn width could drift apart, and
// every layout decision in the UI layer is made from a measured width.

#include <citro2d.h>

#include <SDL2/SDL.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/unicode.hpp"

// Universal-Core's headers, for the render-target type and the Gui signatures
// these definitions have to match.
#include "gui.hpp"
#include "screenCommon.hpp"

namespace {

// ── Global drawing state ─────────────────────────────────────────────────────

SDL_Renderer* g_renderer = nullptr;
FT_Library g_freetype = nullptr;

struct Rgba {
    Uint8 r, g, b, a;
};

// citro2d packs 0xAABBGGRR; render.cpp unpacks an ink colour by hand to derive
// a translucent badge, so this order is load-bearing rather than cosmetic.
Rgba unpack(u32 color) {
    return Rgba{static_cast<Uint8>(color & 0xFF),
                static_cast<Uint8>((color >> 8) & 0xFF),
                static_cast<Uint8>((color >> 16) & 0xFF),
                static_cast<Uint8>((color >> 24) & 0xFF)};
}

void apply_color(u32 color) {
    const Rgba c = unpack(color);
    SDL_SetRenderDrawColor(g_renderer, c.r, c.g, c.b, c.a);
}

}  // namespace

// ── Shapes ───────────────────────────────────────────────────────────────────

void C2D_DrawRectSolid(float x, float y, float /*z*/, float w, float h, u32 color) {
    if (g_renderer == nullptr) return;
    apply_color(color);
    const SDL_FRect rect{x, y, w, h};
    SDL_RenderFillRectF(g_renderer, &rect);
}

void C2D_DrawTriangle(float x0, float y0, u32 c0, float x1, float y1, u32 c1,
                      float x2, float y2, u32 c2, float /*z*/) {
    if (g_renderer == nullptr) return;
    const Rgba a = unpack(c0);
    const Rgba b = unpack(c1);
    const Rgba c = unpack(c2);
    const SDL_Vertex vertices[3] = {
        {{x0, y0}, {a.r, a.g, a.b, a.a}, {0.0f, 0.0f}},
        {{x1, y1}, {b.r, b.g, b.b, b.a}, {0.0f, 0.0f}},
        {{x2, y2}, {c.r, c.g, c.b, c.a}, {0.0f, 0.0f}},
    };
    SDL_RenderGeometry(g_renderer, nullptr, vertices, 3, nullptr, 0);
}

// ── Textures ─────────────────────────────────────────────────────────────────

bool C3D_TexInit(C3D_Tex* tex, u16 width, u16 height, GPU_TEXCOLOR) {
    if (tex == nullptr || g_renderer == nullptr) return false;
    SDL_Texture* texture =
        SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888,
                          SDL_TEXTUREACCESS_STATIC, width, height);
    if (texture == nullptr) return false;
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    tex->handle = texture;
    tex->width = width;
    tex->height = height;
    tex->live = true;
    return true;
}

void C3D_TexDelete(C3D_Tex* tex) {
    if (tex == nullptr || !tex->live) return;
    SDL_DestroyTexture(static_cast<SDL_Texture*>(tex->handle));
    tex->handle = nullptr;
    tex->live = false;
}

void C3D_TexSetFilter(C3D_Tex*, GPU_TEXTURE_FILTER_PARAM, GPU_TEXTURE_FILTER_PARAM) {}
void C3D_TexSetWrap(C3D_Tex*, GPU_TEXTURE_WRAP_PARAM, GPU_TEXTURE_WRAP_PARAM) {}
void C3D_TexFlush(C3D_Tex*) {}

void C3D_TexUpload(C3D_Tex* tex, const void* data) {
    if (tex == nullptr || !tex->live || data == nullptr) return;
    SDL_UpdateTexture(static_cast<SDL_Texture*>(tex->handle), nullptr, data,
                      static_cast<int>(tex->width) * 4);
}

bool C2D_DrawImageAt(C2D_Image image, float x, float y, float /*z*/,
                     const void* /*tint*/, float scale_x, float scale_y) {
    if (g_renderer == nullptr || image.tex == nullptr || !image.tex->live) {
        return false;
    }
    auto* texture = static_cast<SDL_Texture*>(image.tex->handle);

    // A subtexture addresses a region by normalised edges, with `top` above
    // `bottom` — the 3DS's texture space is y-up. Converting here keeps every
    // call site's existing arithmetic valid.
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    float w = static_cast<float>(image.tex->width);
    float h = static_cast<float>(image.tex->height);
    if (image.subtex != nullptr) {
        u0 = image.subtex->left;
        u1 = image.subtex->right;
        v0 = 1.0f - image.subtex->top;
        v1 = 1.0f - image.subtex->bottom;
        w = static_cast<float>(image.subtex->width);
        h = static_cast<float>(image.subtex->height);
    }

    const SDL_Rect src{
        static_cast<int>(std::lround(u0 * image.tex->width)),
        static_cast<int>(std::lround(v0 * image.tex->height)),
        static_cast<int>(std::lround((u1 - u0) * image.tex->width)),
        static_cast<int>(std::lround((v1 - v0) * image.tex->height))};
    const SDL_FRect dst{x, y, w * scale_x, h * scale_y};
    return SDL_RenderCopyF(g_renderer, texture, &src, &dst) == 0;
}

// ── Fonts ────────────────────────────────────────────────────────────────────

struct Glyph {
    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
    int bearing_x = 0;
    int bearing_y = 0;
    float advance = 0.0f;
};

struct C2D_Font_s {
    FT_Face face = nullptr;
    std::vector<unsigned char> data;  // freetype does not copy the buffer
    C2D_FontInfo info;
    int base_pixels = 0;
    // Cache key includes the pixel size, because the same face is drawn at
    // several sizes and a glyph rasterised for one is wrong for another.
    std::map<std::pair<int, unsigned>, Glyph> glyphs;
};

struct C2D_TextBuf_s {
    std::size_t capacity = 0;
};

namespace {

// The 3DS's bundled faces have a cell height of 18, and every layout constant
// in the UI is written against that: a 34-pixel dialog row fits a title at
// render::type::title (0.72 → 13 px) above a preview at ::meta (0.56 → 10 px).
// Get this wrong and nothing is subtly off — text simply overflows every box it
// is measured into. Upstream's own host stub records the same number.
constexpr int kBaseFontPixels = 18;

// The pane transform magnifies everything drawn inside it. Rasterising a glyph
// at 18 px and letting SDL enlarge it 1.5× would be correct but soft, so glyphs
// are rasterised at their *physical* size and their metrics divided back into
// logical units. Layout therefore sees 3DS-sized text while the panel shows
// full-resolution glyphs.
float g_pane_scale = 1.0f;

int pixel_size_for(const C2D_Font_s* font, float scale) {
    if (font == nullptr) return 0;
    return std::max(
        1, static_cast<int>(std::lround(font->base_pixels * scale * g_pane_scale)));
}

// Physical glyph measurements back into the logical space the UI lays out in.
float to_logical(float physical) { return physical / g_pane_scale; }

const Glyph* glyph_for(C2D_Font_s* font, int pixels, unsigned codepoint) {
    const auto key = std::make_pair(pixels, codepoint);
    auto it = font->glyphs.find(key);
    if (it != font->glyphs.end()) return &it->second;

    if (FT_Set_Pixel_Sizes(font->face, 0, static_cast<FT_UInt>(pixels)) != 0) {
        return nullptr;
    }
    if (FT_Load_Char(font->face, codepoint, FT_LOAD_RENDER) != 0) {
        return nullptr;
    }

    const FT_GlyphSlot slot = font->face->glyph;
    Glyph glyph;
    glyph.width = static_cast<int>(slot->bitmap.width);
    glyph.height = static_cast<int>(slot->bitmap.rows);
    glyph.bearing_x = slot->bitmap_left;
    glyph.bearing_y = slot->bitmap_top;
    glyph.advance = static_cast<float>(slot->advance.x) / 64.0f;

    if (glyph.width > 0 && glyph.height > 0) {
        // freetype hands back 8-bit coverage; expand to white pixels carrying
        // it as alpha, so the colour can be applied per draw with a modulate.
        std::vector<Uint32> pixels_rgba(
            static_cast<std::size_t>(glyph.width) * glyph.height);
        for (int row = 0; row < glyph.height; ++row) {
            const unsigned char* src =
                slot->bitmap.buffer + static_cast<std::size_t>(row) * slot->bitmap.pitch;
            for (int col = 0; col < glyph.width; ++col) {
                pixels_rgba[static_cast<std::size_t>(row) * glyph.width + col] =
                    (static_cast<Uint32>(src[col]) << 24) | 0x00FFFFFFU;
            }
        }
        SDL_Texture* texture = SDL_CreateTexture(
            g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
            glyph.width, glyph.height);
        if (texture != nullptr) {
            SDL_UpdateTexture(texture, nullptr, pixels_rgba.data(), glyph.width * 4);
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
            glyph.texture = texture;
        }
    }
    return &font->glyphs.emplace(key, glyph).first->second;
}

}  // namespace

const C2D_FontInfo* C2D_FontGetInfo(C2D_Font font) {
    return font != nullptr ? &font->info : nullptr;
}

void C2D_FontSetFilter(C2D_Font, GPU_TEXTURE_FILTER_PARAM, GPU_TEXTURE_FILTER_PARAM) {}

C2D_TextBuf C2D_TextBufNew(std::size_t glyph_capacity) {
    return new C2D_TextBuf_s{glyph_capacity};
}

void C2D_TextBufDelete(C2D_TextBuf buf) { delete buf; }
void C2D_TextBufClear(C2D_TextBuf) {}

void C2D_TextFontParse(C2D_Text* text, C2D_Font font, C2D_TextBuf buf,
                       const char* utf8) {
    if (text == nullptr) return;
    text->text = utf8 != nullptr ? utf8 : "";
    text->font = font;
    text->buf = buf;
}

void C2D_TextOptimize(C2D_Text*) {}

void C2D_TextGetDimensions(const C2D_Text* text, float scale_x, float scale_y,
                           float* out_width, float* out_height) {
    if (out_width != nullptr) *out_width = 0.0f;
    if (out_height != nullptr) *out_height = 0.0f;
    if (text == nullptr || text->font == nullptr) return;

    C2D_Font_s* font = text->font;
    const int pixels = pixel_size_for(font, scale_x);
    float width = 0.0f;
    for (std::size_t offset = 0; offset < text->text.size();) {
        const tg3ds::ui::Utf8Codepoint decoded =
            tg3ds::ui::utf8_decode(text->text, offset);
        offset += std::max<std::size_t>(1, decoded.width);
        if (const Glyph* glyph = glyph_for(font, pixels, decoded.value)) {
            width += to_logical(glyph->advance);
        }
    }
    if (out_width != nullptr) *out_width = width;
    if (out_height != nullptr) {
        *out_height = font->info.storage.cellHeight * scale_y;
    }
}

void C2D_DrawText(const C2D_Text* text, int flags, float x, float y, float /*z*/,
                  float scale_x, float scale_y, u32 color) {
    if (g_renderer == nullptr || text == nullptr || text->font == nullptr) return;

    C2D_Font_s* font = text->font;
    const int pixels = pixel_size_for(font, scale_x);

    if ((flags & C2D_AlignMask) != C2D_AlignLeft) {
        float width = 0.0f;
        C2D_TextGetDimensions(text, scale_x, scale_y, &width, nullptr);
        if ((flags & C2D_AlignMask) == C2D_AlignRight) x -= width;
        if ((flags & C2D_AlignMask) == C2D_AlignCenter) x -= width / 2.0f;
    }

    const Rgba ink = unpack(color);
    // citro2d places text from the top of the cell, not from the baseline, so
    // the ascent has to be added back before freetype's bearing is applied.
    const float baseline = y + font->info.ascent * scale_y;

    for (std::size_t offset = 0; offset < text->text.size();) {
        const tg3ds::ui::Utf8Codepoint decoded =
            tg3ds::ui::utf8_decode(text->text, offset);
        offset += std::max<std::size_t>(1, decoded.width);
        const Glyph* glyph = glyph_for(font, pixels, decoded.value);
        if (glyph == nullptr) continue;
        if (glyph->texture != nullptr) {
            SDL_SetTextureColorMod(glyph->texture, ink.r, ink.g, ink.b);
            SDL_SetTextureAlphaMod(glyph->texture, ink.a);
            const SDL_FRect dst{x + to_logical(glyph->bearing_x),
                                baseline - to_logical(glyph->bearing_y),
                                to_logical(static_cast<float>(glyph->width)),
                                to_logical(static_cast<float>(glyph->height))};
            SDL_RenderCopyF(g_renderer, glyph->texture, nullptr, &dst);
        }
        x += to_logical(glyph->advance);
    }
}

// ── Frame and target state ───────────────────────────────────────────────────

// ── Screens as panes ─────────────────────────────────────────────────────────
//
// The 3DS has two physical panels and the UI layer addresses them through two
// distinct render-target pointers. Those pointers are the seam: mapping each to
// a rectangle of the single Switch surface places both "screens" without
// touching render.cpp, which simply asks for a target and draws.
//
// This first arrangement is a faithful transposition — the same two panels,
// stacked, scaled to fit — rather than the eventual two-pane layout. The reason
// is that a 3DS view owns *both* screens at once (its content above, its own
// controls below), so one view is never two panes. Rearranging that is a
// redesign of twenty view files; getting the application running first, and
// looking at it, is the cheaper order.
//
// SDL's viewport gives the translation and its scale gives the magnification,
// so the view code keeps drawing in 400x240 and 320x240 exactly as before.

namespace {

constexpr float k3dsTopWidth = 400.0f;
constexpr float k3dsBottomWidth = 320.0f;
constexpr float k3dsScreenHeight = 240.0f;

// A surface the UI can draw into: where it sits on screen, how much it is
// magnified, and how tall it is in the layout units the views reason in.
struct Region {
    SDL_Rect viewport{};
    float scale = 1.0f;
    float logical_width = k3dsTopWidth;
    float logical_height = k3dsScreenHeight;
};

// Two panes, each a self-contained virtual console with its own upper and lower
// surface. The chat list occupies the left pane with its search below; the
// conversation occupies the right with its compose bar below. That keeps every
// view's "I own both screens" assumption true — the screens are simply inside a
// pane now — while producing the side-by-side layout the console's 16:9 panel
// actually wants.
struct Pane {
    Region top;
    Region bottom;
};

Pane g_left;
Pane g_right;
Pane g_full;
Pane* g_active = &g_full;

// The list deserves most of its pane: its lower surface holds a search field,
// not a second screenful. The conversation keeps a little more for the compose
// bar and its controls.
constexpr float kLeftTopShare = 0.85f;
constexpr float kRightTopShare = 0.80f;

// One magnification for the whole screen, never per pane. Deriving it from each
// pane's width instead is what made the boot screen enormous: the full-width
// pane came out at 1920/400 = 4.8x while the list pane sat at 1.4x, so the same
// text was a different size depending on where it was drawn.
//
// height/480 keeps the 3DS's "two screens tall" as the reference, which is the
// proportion every type size in the UI was chosen against: 2.25x docked,
// 1.5x handheld.
float magnification(int height) {
    return static_cast<float>(height) / (k3dsScreenHeight * 2.0f);
}

void layout_pane(Pane& pane, int x, int width, int height, float top_share,
                 float scale) {
    const int top_h = static_cast<int>(static_cast<float>(height) * top_share);
    const int bottom_h = height - top_h;

    pane.top.scale = scale;
    pane.top.viewport = SDL_Rect{x, 0, width, top_h};
    pane.top.logical_width = static_cast<float>(width) / scale;
    pane.top.logical_height = static_cast<float>(top_h) / scale;

    pane.bottom.scale = scale;
    pane.bottom.viewport = SDL_Rect{x, top_h, width, bottom_h};
    pane.bottom.logical_width = static_cast<float>(width) / scale;
    pane.bottom.logical_height = static_cast<float>(bottom_h) / scale;
}

void layout_panes(int width, int height) {
    // Telegram Desktop's proportion, which is also what reads well here: the
    // list takes under a third and the conversation the rest.
    const float scale = magnification(height);
    const int left_w = static_cast<int>(static_cast<float>(width) * 0.29f);
    layout_pane(g_left, 0, left_w, height, kLeftTopShare, scale);
    layout_pane(g_right, left_w, width - left_w, height, kRightTopShare, scale);
    layout_pane(g_full, 0, width, height, kRightTopShare, scale);
}

void select_region(const Region& region) {
    if (g_renderer == nullptr) return;
    g_pane_scale = region.scale;

    // SDL stores the viewport in *scaled* units and recomputes the real one
    // whenever the scale changes — SDL_RenderSetViewport's rectangle is
    // multiplied by the current scale. Setting the rectangle in physical
    // pixels and then raising the scale therefore moves and enlarges the pane
    // by that factor. The comment that used to sit here asserted the opposite,
    // which is why the panes never appeared where they were supposed to.
    //
    // So: scale first, then the rectangle expressed in scaled units.
    SDL_RenderSetScale(g_renderer, region.scale, region.scale);
    const SDL_Rect scaled{
        static_cast<int>(std::lround(region.viewport.x / region.scale)),
        static_cast<int>(std::lround(region.viewport.y / region.scale)),
        static_cast<int>(std::lround(region.viewport.w / region.scale)),
        static_cast<int>(std::lround(region.viewport.h / region.scale))};
    SDL_RenderSetViewport(g_renderer, &scaled);
    // Views that can fill a larger surface ask for these; the rest ignore them.
    tg3ds::ui::render::set_surface_width(region.logical_width);
    tg3ds::ui::render::set_surface_height(region.logical_height);
}

}  // namespace

extern "C" void sporegram_gfx_layout(int width, int height) {
    layout_panes(width, height);
}

extern "C" void sporegram_pane_rect(int pane, int* x, int* y, int* w, int* h) {
    const Pane& p = pane == SPOREGRAM_PANE_LEFT    ? g_left
                    : pane == SPOREGRAM_PANE_RIGHT ? g_right
                                                   : g_full;
    // The pane spans both of its surfaces: top plus bottom.
    if (x != nullptr) *x = p.top.viewport.x;
    if (y != nullptr) *y = p.top.viewport.y;
    if (w != nullptr) *w = p.top.viewport.w;
    if (h != nullptr) *h = p.top.viewport.h + p.bottom.viewport.h;
}

extern "C" float sporegram_scale() { return g_left.top.scale; }

extern "C" void sporegram_pane(int pane) {
    switch (pane) {
        case SPOREGRAM_PANE_LEFT: g_active = &g_left; break;
        case SPOREGRAM_PANE_RIGHT: g_active = &g_right; break;
        default: g_active = &g_full; break;
    }
}

void C2D_Prepare() {}
void C2D_Flush() {}

void C2D_TargetClear(void* target, u32 color) {
    if (g_renderer == nullptr) return;
    // Clears the pane, not the surface. Clearing everything here would erase
    // whichever screen was drawn first — the UI draws top then bottom in one
    // frame, and each begins by clearing its own target.
    select_region(target == Bottom ? g_active->bottom : g_active->top);
    apply_color(color);
    const Region& region = target == Bottom ? g_active->bottom : g_active->top;
    const SDL_FRect rect{0.0f, 0.0f, region.logical_width,
                         region.logical_height};
    SDL_RenderFillRectF(g_renderer, &rect);
}

void C3D_DepthTest(bool, GPU_TESTFUNC, GPU_WRITEMASK) {}

void C3D_SetScissor(GPU_SCISSORMODE mode, u32 left, u32 top, u32 right,
                    u32 bottom) {
    if (g_renderer == nullptr) return;
    if (mode == GPU_SCISSOR_DISABLE) {
        SDL_RenderSetClipRect(g_renderer, nullptr);
        return;
    }
    const SDL_Rect clip{static_cast<int>(left), static_cast<int>(top),
                        static_cast<int>(right - left),
                        static_cast<int>(bottom - top)};
    SDL_RenderSetClipRect(g_renderer, &clip);
}

bool C3D_FrameBegin(unsigned char) { return true; }

// ── Universal-Core's Gui, as far as the UI layer uses it ─────────────────────

// Shared by the file loader and the system font, which arrives as a buffer from
// the `pl` service rather than as a path.
C2D_Font sporegram_make_face(std::vector<unsigned char> data) {
    if (g_freetype == nullptr || data.empty()) return nullptr;
    auto* handle = new C2D_Font_s();
    handle->data = std::move(data);
    if (FT_New_Memory_Face(g_freetype, handle->data.data(),
                           static_cast<FT_Long>(handle->data.size()), 0,
                           &handle->face) != 0) {
        delete handle;
        return nullptr;
    }
    handle->base_pixels = kBaseFontPixels;
    FT_Set_Pixel_Sizes(handle->face, 0, kBaseFontPixels);
    // Real metrics from the face, not plausible constants: the layout code
    // places every baseline from these.
    handle->info.storage.cellHeight =
        static_cast<float>(handle->face->size->metrics.height) / 64.0f;
    handle->info.ascent = static_cast<unsigned char>(std::min(
        255L, std::lround(handle->face->size->metrics.ascender / 64.0)));
    return handle;
}

namespace Gui {

// The 3DS loads BCFNT files from romfs. Those are converted from the TTFs in
// assets/, which ship in this repository — so on Switch freetype reads the
// originals directly and the conversion step disappears, along with the loss of
// hinting quality it cost.
Result loadFont(C2D_Font& font, const char* path) {
    if (g_freetype == nullptr) return -1;

    static const std::map<std::string, const char*> kFaces{
        {"romfs:/telegram-ui.bcfnt", "romfs:/NotoSans-Regular.ttf"},
        {"romfs:/telegram-ui-11.bcfnt", "romfs:/NotoSans-Regular.ttf"},
        {"romfs:/telegram-bold.bcfnt", "romfs:/Telegram3DS-Bold.ttf"},
        {"romfs:/telegram-italic.bcfnt", "romfs:/Telegram3DS-Italic.ttf"},
        {"romfs:/telegram-bold-italic.bcfnt", "romfs:/Telegram3DS-BoldItalic.ttf"},
        {"romfs:/telegram-mono.bcfnt", "romfs:/Telegram3DS-Mono.ttf"},
    };

    const char* resolved = path;
    if (const auto it = kFaces.find(path != nullptr ? path : ""); it != kFaces.end()) {
        resolved = it->second;
    }

    SDL_RWops* stream = SDL_RWFromFile(resolved, "rb");
    if (stream == nullptr) return -1;
    const Sint64 size = SDL_RWsize(stream);
    if (size <= 0) {
        SDL_RWclose(stream);
        return -1;
    }

    std::vector<unsigned char> data(static_cast<std::size_t>(size));
    const std::size_t read =
        SDL_RWread(stream, data.data(), 1, static_cast<std::size_t>(size));
    SDL_RWclose(stream);
    if (read != static_cast<std::size_t>(size)) return -1;

    C2D_Font handle = sporegram_make_face(std::move(data));
    if (handle == nullptr) return -1;
    font = handle;
    return 0;
}

Result unloadFont(C2D_Font& font) {
    if (font == nullptr) return 0;
    for (auto& entry : font->glyphs) {
        if (entry.second.texture != nullptr) SDL_DestroyTexture(entry.second.texture);
    }
    if (font->face != nullptr) FT_Done_Face(font->face);
    delete font;
    font = nullptr;
    return 0;
}

void DrawString(float x, float y, float size, u32 color, const std::string& text,
                int max_width, int /*max_height*/, C2D_Font font, int flags) {
    if (font == nullptr) return;
    C2D_Text run;
    C2D_TextFontParse(&run, font, nullptr, text.c_str());

    float scale = size;
    if (max_width > 0) {
        float width = 0.0f;
        C2D_TextGetDimensions(&run, scale, scale, &width, nullptr);
        if (width > static_cast<float>(max_width)) {
            scale *= static_cast<float>(max_width) / width;
        }
    }
    C2D_DrawText(&run, flags, x, y, 0.5f, scale, scale, color);
}

// The 3DS selects which panel subsequent drawing lands on. Here that becomes
// the choice of pane — viewport and scale — so render.cpp's begin_top() and
// begin_bottom() keep working untouched.
void ScreenDraw(C3D_RenderTarget* screen) {
    select_region(screen == Bottom ? g_active->bottom : g_active->top);
}

void clearTextBufs() {}

}  // namespace Gui

// ── Entry points for the Switch front end ────────────────────────────────────

extern "C" bool sporegram_gfx_init(SDL_Renderer* renderer) {
    if (renderer == nullptr) return false;
    if (FT_Init_FreeType(&g_freetype) != 0) return false;
    g_renderer = renderer;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    // Universal-Core's `Font` is the console's own system face, which fonts.cpp
    // uses as the fallback for anything the bundled content font lacks —
    // Japanese, Chinese and Korean above all. The Switch has exactly that, and
    // it needs no bundling: `pl` hands over the face the console's own
    // interface is drawn with, Cyrillic included.
    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        PlFontData shared{};
        if (R_SUCCEEDED(
                plGetSharedFontByType(&shared, PlSharedFontType_Standard))) {
            const auto* bytes = static_cast<const unsigned char*>(shared.address);
            Font = sporegram_make_face(
                std::vector<unsigned char>(bytes, bytes + shared.size));
        }
    }
    return true;
}

extern "C" void sporegram_gfx_exit() {
    if (g_freetype != nullptr) {
        FT_Done_FreeType(g_freetype);
        g_freetype = nullptr;
    }
    g_renderer = nullptr;
}

// 3DS: milliseconds since 1900, used only as a monotonic clock.
std::uint64_t osGetTime() { return SDL_GetTicks64(); }

// Universal-Core's screen globals. SDL owns the only surface, so these carry no
// state — but they must be distinct and non-null, because that identity is the
// whole seam: render.cpp passes one of them to Gui::ScreenDraw and
// C2D_TargetClear, and the compat layer reads which pane was meant.
//
// TopRight is the 3DS's right eye. Nothing on a Switch is stereoscopic, so it
// aliases Top; the second-eye pass never runs, because the front end leaves
// stereo in Eye::Mono.
namespace {
C3D_RenderTarget* const kTopTarget = reinterpret_cast<C3D_RenderTarget*>(1);
C3D_RenderTarget* const kBottomTarget = reinterpret_cast<C3D_RenderTarget*>(2);
}  // namespace

C3D_RenderTarget* Top = kTopTarget;
C3D_RenderTarget* TopRight = kTopTarget;
C3D_RenderTarget* Bottom = kBottomTarget;

// Universal-Core's system font. fonts.cpp declares it extern and falls back to
// it for anything the bundled content face lacks. Loaded from the console's own
// shared font in sporegram_gfx_init.
C2D_Font Font = nullptr;

// Which region's system font got loaded. fonts.cpp reads it to decide whether
// the system face is a CJK variant needing special handling; the only values it
// tests for are CHN, KOR and TWN.
//
// The Switch's `Standard` shared font covers Japan, US and Europe — Cyrillic
// included — but **not** full Chinese or Korean, which live in separate faces
// (PlSharedFontType_ChineseSimplified, _ChineseTraditional, _KO). So this
// reports a non-CJK region, which is accurate.
//
// The honest consequence: Chinese and Korean text will not render until those
// faces are loaded too and the fallback chain is extended to reach them. That
// is a real gap, not a rounding error, and it is recorded in HANDOFF.md.
CFG_Region loadedSystemFont = CFG_REGION_USA;
bool fadeout = false, fadein = false, fadeout2 = false, fadein2 = false;
int fadealpha = 0, fadecolor = 0;
