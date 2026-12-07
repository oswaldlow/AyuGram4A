// Sporegram — the drawing layer, on SDL2 and freetype.

#include "draw.hpp"

#include <switch.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "tg3ds/ui/emoji_pack.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/ui/unicode.hpp"

namespace sporegram::draw {
namespace {

struct Glyph {
    SDL_Texture* texture = nullptr;
    int width = 0;
    int height = 0;
    int bearing_x = 0;
    int bearing_y = 0;
    float advance = 0.0f;  // physical pixels
};

struct FontFace {
    FT_Face face = nullptr;
    std::vector<unsigned char> data;  // freetype does not copy the buffer
    std::map<std::pair<int, unsigned>, Glyph> glyphs;
};

SDL_Renderer* g_renderer = nullptr;
FT_Library g_freetype = nullptr;

// The packed Twemoji resource. Only its index is resident; each PNG is read
// from the file the first time it appears on screen.
tg3ds::ui::EmojiPack g_emoji_pack;
struct EmojiTexture {
    SDL_Texture* texture = nullptr;
    int side = 0;
    // When this was last handed out, for eviction. A counter rather than a
    // frame number: every use goes through one function, so a counter is exact
    // and needs no per-frame hook.
    std::uint64_t used = 0;
};
// Keyed on (pixel side, pack entry): the same emoji at two text sizes is two
// rasters, exactly as it is for a glyph.
std::map<std::pair<int, std::size_t>, EmojiTexture> g_emoji_cache;
std::uint64_t g_emoji_clock = 0;

// The pack holds 1914 emoji and the sheet can show them all. Unbounded, this
// map grew a texture per emoji per text size and never gave one back — several
// megabytes that the animated stickers then could not have, which is the same
// shortage that stopped them twice before. Three hundred is a full sheet and
// then some.
constexpr std::size_t kMaxEmojiTextures = 320;

FontFace g_faces[4];

// Fallback faces, tried in order when the requested one has no glyph for a
// codepoint. These come from the console itself rather than romfs: Nintendo
// ships the faces its own interface is drawn with, and they cover Japanese,
// both Chinese variants and Korean — none of which is in Noto Sans Regular,
// where they render as the .notdef box.
//
// This mirrors what upstream does on the 3DS, where the system font is the CJK
// fallback for exactly the same reason.
std::vector<FontFace> g_fallbacks;
float g_scale = 1.0f;
int g_width = 1280;
int g_height = 720;
std::vector<SDL_Rect> g_clips;

FontFace& face_of(Face face) { return g_faces[static_cast<int>(face)]; }

void set_color(theme::Color c) {
    SDL_SetRenderDrawColor(g_renderer, c.r, c.g, c.b, c.a);
}

// Design units to physical pixels. Rounding here rather than at each call site
// keeps adjacent shapes from developing seams when the scale is fractional.
float px(float design) { return design * g_scale; }

int glyph_pixels(float size) {
    return std::max(1, static_cast<int>(std::lround(px(size))));
}

// A face from memory. The console's shared fonts arrive as a pointer into
// mapped memory, not as a file, and freetype does not copy the buffer — so the
// bytes are held in the slot for as long as the face lives.
bool load_face_bytes(FontFace& slot, const void* data, std::size_t size) {
    if (data == nullptr || size == 0) return false;
    const auto* bytes = static_cast<const unsigned char*>(data);
    slot.data.assign(bytes, bytes + size);
    return FT_New_Memory_Face(g_freetype, slot.data.data(),
                              static_cast<FT_Long>(slot.data.size()), 0,
                              &slot.face) == 0;
}

// The console's own faces, in the order they should be consulted. Standard
// carries Japanese; the others are the scripts it does not.
void load_fallback_faces() {
    if (R_FAILED(plInitialize(PlServiceType_User))) return;

    constexpr PlSharedFontType kOrder[] = {
        PlSharedFontType_Standard,              // Japan, US, Europe
        PlSharedFontType_ChineseSimplified,
        PlSharedFontType_ExtChineseSimplified,
        PlSharedFontType_ChineseTraditional,
        PlSharedFontType_KO,
        PlSharedFontType_NintendoExt,           // the console's own symbols
    };

    for (const PlSharedFontType type : kOrder) {
        PlFontData font{};
        if (R_FAILED(plGetSharedFontByType(&font, type))) continue;
        FontFace slot;
        if (load_face_bytes(slot, font.address, font.size)) {
            g_fallbacks.push_back(std::move(slot));
        }
    }
}

bool load_face(FontFace& slot, const char* path) {
    SDL_RWops* stream = SDL_RWFromFile(path, "rb");
    if (stream == nullptr) return false;
    const Sint64 size = SDL_RWsize(stream);
    if (size <= 0) {
        SDL_RWclose(stream);
        return false;
    }
    slot.data.resize(static_cast<std::size_t>(size));
    const std::size_t read =
        SDL_RWread(stream, slot.data.data(), 1, static_cast<std::size_t>(size));
    SDL_RWclose(stream);
    if (read != static_cast<std::size_t>(size)) return false;

    return FT_New_Memory_Face(g_freetype, slot.data.data(),
                              static_cast<FT_Long>(slot.data.size()), 0,
                              &slot.face) == 0;
}

const EmojiTexture* emoji_for(std::size_t entry, int side) {
    const auto key = std::make_pair(side, entry);
    ++g_emoji_clock;
    if (auto it = g_emoji_cache.find(key); it != g_emoji_cache.end()) {
        it->second.used = g_emoji_clock;
        return &it->second;
    }

    EmojiTexture entry_texture;
    entry_texture.used = g_emoji_clock;
    std::vector<std::uint8_t> png;
    tg3ds::ui::DecodedImage image;
    if (g_emoji_pack.read_png(entry, png) &&
        tg3ds::ui::decode_image_scaled(png, side, image) &&
        image.texture_width > 0) {
        // RGBA8888 with a plain pitch: tiled_rgba8_index writes rows on this
        // platform. The decoded image sits in the top-left of a power-of-two
        // buffer, so the source rectangle crops the padding away.
        if (SDL_Texture* texture = SDL_CreateTexture(
                g_renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC,
                image.texture_width, image.texture_height)) {
            SDL_UpdateTexture(texture, nullptr, image.pixels.data(),
                              image.texture_width * 4);
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
            entry_texture.texture = texture;
            entry_texture.side = image.width;
        }
    }
    const EmojiTexture* stored =
        &g_emoji_cache.emplace(key, entry_texture).first->second;
    // Trimmed after the insert, and never the entry just made: `stored` is
    // returned to the caller and freeing it here would hand back a texture
    // that has already been destroyed.
    if (g_emoji_cache.size() > kMaxEmojiTextures) {
        const auto keep = key;
        while (g_emoji_cache.size() > kMaxEmojiTextures) {
            auto oldest = g_emoji_cache.end();
            for (auto it = g_emoji_cache.begin(); it != g_emoji_cache.end();
                 ++it) {
                if (it->first == keep) continue;
                if (oldest == g_emoji_cache.end() ||
                    it->second.used < oldest->second.used) {
                    oldest = it;
                }
            }
            if (oldest == g_emoji_cache.end()) break;
            if (oldest->second.texture != nullptr) {
                SDL_DestroyTexture(oldest->second.texture);
            }
            g_emoji_cache.erase(oldest);
        }
        stored = &g_emoji_cache.find(key)->second;
    }
    return stored;
}

// Which face actually has this character.
//
// FT_Load_Char does not fail on a missing glyph — it quietly returns .notdef,
// the empty box — so the coverage question has to be asked before loading,
// with FT_Get_Char_Index. Falling back on the box is what put squares in a
// Japanese nickname.
FontFace* face_with_glyph(FontFace& primary, unsigned codepoint) {
    if (primary.face != nullptr &&
        FT_Get_Char_Index(primary.face, codepoint) != 0) {
        return &primary;
    }
    for (FontFace& fallback : g_fallbacks) {
        if (fallback.face != nullptr &&
            FT_Get_Char_Index(fallback.face, codepoint) != 0) {
            return &fallback;
        }
    }
    // Nothing covers it: draw the primary face's box, which at least occupies
    // the right width and says plainly that the character is unavailable.
    return primary.face != nullptr ? &primary : nullptr;
}

const Glyph* glyph_for(FontFace& slot, int pixels, unsigned codepoint) {
    if (slot.face == nullptr) return nullptr;
    const auto key = std::make_pair(pixels, codepoint);
    if (auto it = slot.glyphs.find(key); it != slot.glyphs.end()) {
        return &it->second;
    }

    if (FT_Set_Pixel_Sizes(slot.face, 0, static_cast<FT_UInt>(pixels)) != 0 ||
        FT_Load_Char(slot.face, codepoint, FT_LOAD_RENDER) != 0) {
        return nullptr;
    }

    const FT_GlyphSlot g = slot.face->glyph;
    Glyph glyph;
    glyph.width = static_cast<int>(g->bitmap.width);
    glyph.height = static_cast<int>(g->bitmap.rows);
    glyph.bearing_x = g->bitmap_left;
    glyph.bearing_y = g->bitmap_top;
    glyph.advance = static_cast<float>(g->advance.x) / 64.0f;

    if (glyph.width > 0 && glyph.height > 0) {
        // freetype returns 8-bit coverage; expand to white pixels carrying it
        // as alpha, so one cached glyph serves every colour through a modulate.
        std::vector<Uint32> pixels_rgba(
            static_cast<std::size_t>(glyph.width) * glyph.height);
        for (int row = 0; row < glyph.height; ++row) {
            const unsigned char* src =
                g->bitmap.buffer + static_cast<std::size_t>(row) * g->bitmap.pitch;
            for (int col = 0; col < glyph.width; ++col) {
                pixels_rgba[static_cast<std::size_t>(row) * glyph.width + col] =
                    (static_cast<Uint32>(src[col]) << 24) | 0x00FFFFFFU;
            }
        }
        if (SDL_Texture* texture = SDL_CreateTexture(
                g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                glyph.width, glyph.height)) {
            SDL_UpdateTexture(texture, nullptr, pixels_rgba.data(), glyph.width * 4);
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
            glyph.texture = texture;
        }
    }
    return &slot.glyphs.emplace(key, glyph).first->second;
}

// One drawable unit: a glyph or an emoji image. Both carry an advance, which is
// all measurement needs to know about them.
struct Item {
    const Glyph* glyph = nullptr;
    const EmojiTexture* emoji = nullptr;
    float advance = 0.0f;  // physical pixels
};

// An emoji is a square as tall as the face's ascender, so it stands on the same
// baseline as the letters around it rather than floating.
float emoji_side_for(FontFace& slot, int pixels) {
    if (slot.face == nullptr) return static_cast<float>(pixels);
    if (FT_Set_Pixel_Sizes(slot.face, 0, static_cast<FT_UInt>(pixels)) != 0) {
        return static_cast<float>(pixels);
    }
    return static_cast<float>(slot.face->size->metrics.ascender) / 64.0f;
}

// Walks a UTF-8 string, visiting each glyph or emoji in order.
//
// The emoji pack is tried *first* at every offset, because a match can span
// several codepoints — a flag, a keycap, a skin tone, a ZWJ family — and
// decoding one scalar at a time would split them into their unrecognisable
// parts. The pack's keys are sorted longest-first, so the first hit is the
// right one.
//
// The scalar decoder advances a byte on invalid input, so a malformed payload
// from the network cannot loop forever — which is why it is worth reusing
// rather than writing a fresh one here.
template <typename Visit>
void walk(FontFace& slot, int pixels, float emoji_side, const std::string& utf8,
          Visit visit) {
    for (std::size_t offset = 0; offset < utf8.size();) {
        if (g_emoji_pack.loaded()) {
            if (const auto hit = g_emoji_pack.match(utf8, offset)) {
                Item item;
                item.emoji = emoji_for(hit->entry_index,
                                       static_cast<int>(std::lround(emoji_side)));
                // The width is reserved whether or not the image decoded. A
                // failed emoji leaves a gap; letting it collapse would reflow
                // the line and move text that was already measured.
                item.advance = emoji_side;
                visit(item);
                offset += std::max<std::size_t>(1, hit->byte_width);
                continue;
            }
        }
        const tg3ds::ui::Utf8Codepoint decoded = tg3ds::ui::utf8_decode(utf8, offset);
        offset += std::max<std::size_t>(1, decoded.width);
        FontFace* covering = face_with_glyph(slot, decoded.value);
        if (covering == nullptr) continue;
        if (const Glyph* glyph = glyph_for(*covering, pixels, decoded.value)) {
            Item item;
            item.glyph = glyph;
            item.advance = glyph->advance;
            visit(item);
        }
    }
}

}  // namespace

// ── Lifecycle ────────────────────────────────────────────────────────────────

bool init(SDL_Renderer* renderer, int width, int height) {
    if (renderer == nullptr) return false;
    if (FT_Init_FreeType(&g_freetype) != 0) return false;
    g_renderer = renderer;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    resize(width, height);

    // The faces AAhead already ships, read straight from romfs. Noto Sans
    // carries Cyrillic in full, which the console's own shared font also does —
    // but these are the faces the text engine's metrics were tuned against.
    struct { Face face; const char* path; } kFonts[] = {
        {Face::Regular, "romfs:/NotoSans-Regular.ttf"},
        {Face::Bold, "romfs:/Telegram3DS-Bold.ttf"},
        {Face::Italic, "romfs:/Telegram3DS-Italic.ttf"},
        {Face::Mono, "romfs:/Telegram3DS-Mono.ttf"},
    };
    std::string emoji_error;
    (void)g_emoji_pack.load("romfs:/twemoji-17.pack", &emoji_error);

    // Before the bundled faces, so a fallback is available the first time a
    // name in another script is measured.
    load_fallback_faces();

    bool ok = true;
    for (const auto& font : kFonts) {
        if (!load_face(face_of(font.face), font.path)) {
            // Only Regular is fatal: bold and italic falling back to regular is
            // a cosmetic loss, a missing regular face means no text at all.
            if (font.face == Face::Regular) ok = false;
        }
    }
    return ok;
}

void shutdown() {
    for (auto& entry : g_emoji_cache) {
        if (entry.second.texture != nullptr) SDL_DestroyTexture(entry.second.texture);
    }
    g_emoji_cache.clear();
    g_emoji_pack.clear();

    const auto release = [](FontFace& slot) {
        for (auto& entry : slot.glyphs) {
            if (entry.second.texture != nullptr) SDL_DestroyTexture(entry.second.texture);
        }
        slot.glyphs.clear();
        if (slot.face != nullptr) FT_Done_Face(slot.face);
        slot.face = nullptr;
    };
    for (FontFace& slot : g_faces) release(slot);
    for (FontFace& slot : g_fallbacks) release(slot);
    g_fallbacks.clear();
    plExit();

    if (g_freetype != nullptr) FT_Done_FreeType(g_freetype);
    g_freetype = nullptr;
    g_renderer = nullptr;
}

void resize(int width, int height) {
    g_width = width;
    g_height = height;
    // 720p is the design resolution, so handheld is 1.0 and docked is 1.5.
    const float next = static_cast<float>(height) / 720.0f;
    if (std::abs(next - g_scale) < 0.001f) return;
    g_scale = next;
    // Cached rasters were made for the old scale and would be resampled.
    for (auto& entry : g_emoji_cache) {
        if (entry.second.texture != nullptr) SDL_DestroyTexture(entry.second.texture);
    }
    g_emoji_cache.clear();
    const auto drop = [](FontFace& slot) {
        for (auto& entry : slot.glyphs) {
            if (entry.second.texture != nullptr) SDL_DestroyTexture(entry.second.texture);
        }
        slot.glyphs.clear();
    };
    for (FontFace& slot : g_faces) drop(slot);
    for (FontFace& slot : g_fallbacks) drop(slot);
}

SDL_Renderer* renderer() { return g_renderer; }

float scale() { return g_scale; }
float width() { return static_cast<float>(g_width) / g_scale; }
float height() { return static_cast<float>(g_height) / g_scale; }

// ── Shapes ───────────────────────────────────────────────────────────────────

void rect(float x, float y, float w, float h, theme::Color color) {
    if (g_renderer == nullptr) return;
    set_color(color);
    const SDL_FRect r{px(x), px(y), px(w), px(h)};
    SDL_RenderFillRectF(g_renderer, &r);
}

void circle(float cx, float cy, float radius, theme::Color color) {
    if (g_renderer == nullptr) return;
    set_color(color);
    // Horizontal spans. A triangle fan would need a vertex buffer for no gain
    // at the radii an avatar or a corner uses.
    const float r = px(radius);
    const float x = px(cx), y = px(cy);
    const int steps = static_cast<int>(std::ceil(r));
    for (int dy = -steps; dy <= steps; ++dy) {
        const float dx = std::sqrt(std::max(0.0f, r * r - static_cast<float>(dy) * dy));
        const SDL_FRect span{x - dx, y + static_cast<float>(dy), dx * 2.0f, 1.0f};
        SDL_RenderFillRectF(g_renderer, &span);
    }
}

void bubble(float x, float y, float w, float h, float radius, unsigned corners,
            theme::Color color) {
    radius = std::max(0.0f, std::min(radius, std::min(w, h) / 2.0f));
    if (radius < 0.5f) {
        rect(x, y, w, h, color);
        return;
    }
    // A cross of two rectangles, then a disc in each rounded corner and a square
    // patch in each sharp one.
    rect(x + radius, y, w - radius * 2.0f, h, color);
    rect(x, y + radius, radius, h - radius * 2.0f, color);
    rect(x + w - radius, y + radius, radius, h - radius * 2.0f, color);

    const struct { unsigned bit; float cx, cy; } kCorners[] = {
        {static_cast<unsigned>(Corner::TopLeft), x + radius, y + radius},
        {static_cast<unsigned>(Corner::TopRight), x + w - radius, y + radius},
        {static_cast<unsigned>(Corner::BottomLeft), x + radius, y + h - radius},
        {static_cast<unsigned>(Corner::BottomRight), x + w - radius, y + h - radius},
    };
    for (const auto& corner : kCorners) {
        if (corners & corner.bit) {
            circle(corner.cx, corner.cy, radius, color);
        } else {
            rect(corner.cx - radius, corner.cy - radius, radius, radius, color);
            rect(corner.cx, corner.cy - radius, radius, radius, color);
            rect(corner.cx - radius, corner.cy, radius, radius, color);
            rect(corner.cx, corner.cy, radius, radius, color);
        }
    }
}

void rounded(float x, float y, float w, float h, float radius, theme::Color color) {
    bubble(x, y, w, h, radius, static_cast<unsigned>(Corner::All), color);
}

namespace {

// One rounded corner of an outline: the ring between two radii, a row of spans
// at a time, in whichever quarter `sign_x`/`sign_y` select.
void corner_ring(float cx, float cy, float outer, float inner, float sign_x,
                 float sign_y) {
    const int steps = static_cast<int>(std::ceil(outer));
    for (int i = 0; i <= steps; ++i) {
        const auto dy = static_cast<float>(i);
        if (dy > outer) break;
        const float ox = std::sqrt(std::max(0.0f, outer * outer - dy * dy));
        const float ix =
            dy < inner ? std::sqrt(std::max(0.0f, inner * inner - dy * dy)) : 0.0f;
        const float span = ox - ix;
        if (span <= 0.0f) continue;
        const float y = sign_y < 0.0f ? cy - dy - 1.0f : cy + dy;
        const float x = sign_x < 0.0f ? cx - ox : cx + ix;
        const SDL_FRect r{x, y, span, 1.0f};
        SDL_RenderFillRectF(g_renderer, &r);
    }
}

}  // namespace

void ring(float x, float y, float w, float h, float radius, float thickness,
          theme::Color color) {
    if (g_renderer == nullptr) return;
    if (w <= 0.0f || h <= 0.0f) return;
    thickness = std::max(0.5f, std::min(thickness, std::min(w, h) / 2.0f));
    radius = std::max(0.0f, std::min(radius, std::min(w, h) / 2.0f));
    set_color(color);

    // In physical pixels throughout: an outline one design unit thick is the
    // one place where rounding each edge separately opens a visible seam.
    const float px_x = px(x), px_y = px(y), px_w = px(w), px_h = px(h);
    const float r = px(radius);
    const float th = std::max(1.0f, px(thickness));

    const SDL_FRect edges[] = {
        {px_x + r, px_y, px_w - r * 2.0f, th},
        {px_x + r, px_y + px_h - th, px_w - r * 2.0f, th},
        {px_x, px_y + r, th, px_h - r * 2.0f},
        {px_x + px_w - th, px_y + r, th, px_h - r * 2.0f},
    };
    for (const SDL_FRect& edge : edges) {
        if (edge.w > 0.0f && edge.h > 0.0f) SDL_RenderFillRectF(g_renderer, &edge);
    }
    if (r <= 0.0f) return;
    const float inner = std::max(0.0f, r - th);
    corner_ring(px_x + r, px_y + r, r, inner, -1.0f, -1.0f);
    corner_ring(px_x + px_w - r, px_y + r, r, inner, 1.0f, -1.0f);
    corner_ring(px_x + r, px_y + px_h - r, r, inner, -1.0f, 1.0f);
    corner_ring(px_x + px_w - r, px_y + px_h - r, r, inner, 1.0f, 1.0f);
}

void ring_circle(float cx, float cy, float radius, float thickness,
                 theme::Color color) {
    ring(cx - radius, cy - radius, radius * 2.0f, radius * 2.0f, radius,
         thickness, color);
}

void vgradient(float x, float y, float w, float h, theme::Color top,
               theme::Color bottom) {
    if (g_renderer == nullptr || h <= 0.0f || w <= 0.0f) return;
    // One band per physical row would be exact and pointless; sixteen steps is
    // already below what the eye separates on this small a value range, and it
    // is sixteen fills rather than several hundred.
    constexpr int kBands = 16;
    const float band = h / static_cast<float>(kBands);
    for (int i = 0; i < kBands; ++i) {
        const float k = (static_cast<float>(i) + 0.5f) / kBands;
        const auto mix = [&](std::uint8_t a, std::uint8_t b) {
            return static_cast<std::uint8_t>(
                static_cast<float>(a) + (static_cast<float>(b) - a) * k);
        };
        const theme::Color step{mix(top.r, bottom.r), mix(top.g, bottom.g),
                                mix(top.b, bottom.b), mix(top.a, bottom.a)};
        // Half a unit of overlap: with a fractional scale two abutting bands
        // can otherwise round to rows that leave the ground showing between.
        rect(x, y + band * static_cast<float>(i), w,
             i + 1 < kBands ? band + 1.0f : band, step);
    }
}

// ── Text ─────────────────────────────────────────────────────────────────────

float measure(float size, const std::string& utf8, Face face) {
    if (g_renderer == nullptr) return 0.0f;
    FontFace& slot = face_of(face);
    const int pixels = glyph_pixels(size);
    const float emoji_side = emoji_side_for(slot, pixels);
    float advance = 0.0f;
    walk(slot, pixels, emoji_side, utf8,
         [&](const Item& item) { advance += item.advance; });
    return advance / g_scale;
}

float line_height(float size, Face face) {
    FontFace& slot = face_of(face);
    if (slot.face == nullptr) return size * 1.2f;
    if (FT_Set_Pixel_Sizes(slot.face, 0, static_cast<FT_UInt>(glyph_pixels(size))) != 0) {
        return size * 1.2f;
    }
    return static_cast<float>(slot.face->size->metrics.height) / 64.0f / g_scale;
}

float text(float x, float y, float size, theme::Color color,
           const std::string& utf8, Face face) {
    if (g_renderer == nullptr) return 0.0f;
    FontFace& slot = face_of(face);
    const int pixels = glyph_pixels(size);
    if (slot.face == nullptr ||
        FT_Set_Pixel_Sizes(slot.face, 0, static_cast<FT_UInt>(pixels)) != 0) {
        return 0.0f;
    }
    // Drawn from the top of the line, not the baseline: every call site here
    // places text inside a box whose top edge it knows.
    const float baseline =
        px(y) + static_cast<float>(slot.face->size->metrics.ascender) / 64.0f;

    const float emoji_side = emoji_side_for(slot, pixels);
    float pen = px(x);
    walk(slot, pixels, emoji_side, utf8, [&](const Item& item) {
        if (item.emoji != nullptr && item.emoji->texture != nullptr) {
            // Sat on the baseline and left in its own colours — an emoji is
            // artwork, not ink, so no colour modulation.
            const SDL_FRect dst{pen, baseline - emoji_side, emoji_side, emoji_side};
            const SDL_Rect src{0, 0, item.emoji->side, item.emoji->side};
            SDL_SetTextureAlphaMod(item.emoji->texture, color.a);
            SDL_RenderCopyF(g_renderer, item.emoji->texture, &src, &dst);
        } else if (item.glyph != nullptr && item.glyph->texture != nullptr) {
            SDL_SetTextureColorMod(item.glyph->texture, color.r, color.g, color.b);
            SDL_SetTextureAlphaMod(item.glyph->texture, color.a);
            const SDL_FRect dst{pen + static_cast<float>(item.glyph->bearing_x),
                                baseline - static_cast<float>(item.glyph->bearing_y),
                                static_cast<float>(item.glyph->width),
                                static_cast<float>(item.glyph->height)};
            SDL_RenderCopyF(g_renderer, item.glyph->texture, nullptr, &dst);
        }
        pen += item.advance;
    });
    return (pen - px(x)) / g_scale;
}

std::string elide(float size, const std::string& utf8, float max_width, Face face) {
    if (g_renderer == nullptr) return utf8;
    if (measure(size, utf8, face) <= max_width) return utf8;

    // One pass over the advances, cutting where the budget runs out. Removing a
    // character and re-measuring the whole string each time is quadratic, and
    // this runs twice per row of the chat list, every frame.
    FontFace& slot = face_of(face);
    const int pixels = glyph_pixels(size);
    const float emoji_side = emoji_side_for(slot, pixels);
    const float budget = px(max_width) - px(measure(size, "…", face));

    // Cuts on the same boundaries walk() uses, so an emoji is never split into
    // half a sequence — which would render as its unrecognisable components.
    float advance = 0.0f;
    std::size_t cut = 0;
    for (std::size_t offset = 0; offset < utf8.size();) {
        std::size_t width = 0;
        float step = 0.0f;
        if (g_emoji_pack.loaded()) {
            if (const auto hit = g_emoji_pack.match(utf8, offset)) {
                width = std::max<std::size_t>(1, hit->byte_width);
                step = emoji_side;
            }
        }
        if (width == 0) {
            const tg3ds::ui::Utf8Codepoint decoded =
                tg3ds::ui::utf8_decode(utf8, offset);
            width = std::max<std::size_t>(1, decoded.width);
            FontFace* covering = face_with_glyph(slot, decoded.value);
            const Glyph* glyph =
                covering != nullptr ? glyph_for(*covering, pixels, decoded.value)
                                    : nullptr;
            step = glyph != nullptr ? glyph->advance : 0.0f;
        }
        if (advance + step > budget) break;
        advance += step;
        offset += width;
        cut = offset;
    }
    return utf8.substr(0, cut) + "…";
}

// ── Clipping ─────────────────────────────────────────────────────────────────

void push_clip(float x, float y, float w, float h) {
    if (g_renderer == nullptr) return;
    SDL_Rect next{static_cast<int>(std::floor(px(x))),
                  static_cast<int>(std::floor(px(y))),
                  static_cast<int>(std::ceil(px(w))),
                  static_cast<int>(std::ceil(px(h)))};
    // Intersect with the enclosing clip: a row inside a pane must not be able to
    // draw its way back out of it.
    if (!g_clips.empty()) {
        SDL_Rect intersection;
        if (SDL_IntersectRect(&g_clips.back(), &next, &intersection) == SDL_FALSE) {
            intersection = SDL_Rect{0, 0, 0, 0};
        }
        next = intersection;
    }
    g_clips.push_back(next);
    SDL_RenderSetClipRect(g_renderer, &next);
}

void pop_clip() {
    if (g_renderer == nullptr || g_clips.empty()) return;
    g_clips.pop_back();
    if (g_clips.empty()) {
        SDL_RenderSetClipRect(g_renderer, nullptr);
    } else {
        SDL_RenderSetClipRect(g_renderer, &g_clips.back());
    }
}

}  // namespace sporegram::draw
