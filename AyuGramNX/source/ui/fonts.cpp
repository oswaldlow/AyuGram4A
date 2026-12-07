#include "tg3ds/ui/fonts.hpp"

#include "tg3ds/ui/stereo.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <cmath>
#include <deque>
#include <cstring>
#include <limits>
#include "tg3ds/platform/slow_trace.hpp"
#include <fstream>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "gui.hpp"
#include "tg3ds/ui/emoji_pack.hpp"
#include "tg3ds/ui/image_decode.hpp"
#include "tg3ds/ui/media_cpu.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/ui/rich_text.hpp"

// Universal-Core keeps the region-aware system font in this global. Measuring
// through the same handle keeps advances identical to what Gui::DrawString
// rasterizes for Japanese/CJK runs.
extern C2D_Font Font;
extern CFG_Region loadedSystemFont;

namespace tg3ds::ui {
namespace {

C2D_Font g_content_font = nullptr;
C2D_Font g_reading_font_11 = nullptr;
std::array<C2D_Font, 4> g_rich_fonts{};
constexpr const char* kRichFontPaths[] = {
    "romfs:/telegram-bold.bcfnt", "romfs:/telegram-italic.bcfnt",
    "romfs:/telegram-bold-italic.bcfnt", "romfs:/telegram-mono.bcfnt",
};

constexpr std::size_t kColorEmojiPageCount = 2;
constexpr std::size_t kColorEmojiEntriesPerPage = 21U * 21U;
constexpr std::size_t kColorEmojiAtlasSize = 512;
constexpr std::size_t kColorEmojiTileSize = 24;
constexpr std::size_t kColorEmojiAtlasBytes =
    kColorEmojiAtlasSize * kColorEmojiAtlasSize * 4U;
// An emoji is drawn as a square from the top of the line box down to the
// baseline, so it stands on the same line as the letters beside it instead of
// hanging above them. citro2d places text with its block top at y and the
// baseline at y + ascent, so the square is exactly the font's ascender: this
// also makes an emoji as tall as a capital letter plus its overshoot, which is
// how emoji read at text size everywhere else.
constexpr float kEmojiEmFallback = 21.0f;
float emoji_em_units_cached = 0.0f;


constexpr const char* kColorEmojiAtlasPaths[kColorEmojiPageCount] = {
    "romfs:/emoji-color-atlas-0.rgba8",
    "romfs:/emoji-color-atlas-1.rgba8",
};

std::array<C3D_Tex, kColorEmojiPageCount> g_color_emoji_atlases{};
std::array<bool, kColorEmojiPageCount> g_color_emoji_atlas_loaded{};
bool g_color_emoji_ready = false;

constexpr const char* kTwemojiPackPath = "romfs:/twemoji-17.pack";
constexpr std::size_t kTwemojiTextureSlots = 64;
constexpr int kTwemojiDecodePixels = 22;
constexpr std::size_t kLargeEmojiSlots = 4;

enum class TwemojiTextureState : std::uint8_t {
    Empty,
    Pending,
    Ready,
    Failed,
};

struct CachedTwemojiTexture {
    TwemojiTextureState state = TwemojiTextureState::Empty;
    std::size_t entry_index = 0;
    bool large = false;
    std::uint32_t last_used = 0;
    std::uint64_t cpu_token = 0;
    C3D_Tex texture{};
    Tex3DS_SubTexture subtexture{};
};

EmojiPack g_twemoji_pack;
std::array<CachedTwemojiTexture, kTwemojiTextureSlots + kLargeEmojiSlots> g_twemoji_cache{};
std::deque<std::pair<std::size_t, bool>> g_twemoji_queue;
std::uint32_t g_twemoji_use_counter = 0;

// Universal-Core parses every measured string into one shared 4096-glyph
// buffer that is cleared once per frame. Measuring layout through it starved
// the real draw calls, so glyph advances are learned once each through this
// private buffer and then summed arithmetically.
C2D_TextBuf g_measure_buffer = nullptr;
constexpr std::size_t kMeasureBufferGlyphs = 8;
std::unordered_map<C2D_Font, std::unordered_map<std::uint32_t, float>> g_content_advances;
std::unordered_map<std::uint32_t, float> g_system_advances;

struct Glyph {
    C2D_Font font = nullptr;
    std::uint32_t codepoint = 0;
};

struct FontRun {
    C2D_Font font = nullptr;
    std::string text;
    // Sum of glyph advances at scale 1.0; multiply by run_size() to draw.
    float advance = 0.0f;
};

enum class EmojiImageKind : std::uint8_t {
    Atlas,
    Packed,
};

struct EmojiImageMatch {
    EmojiImageKind kind = EmojiImageKind::Atlas;
    std::size_t image_index = 0;
    std::size_t byte_width = 0;
};

// Cached text owns a private parse buffer: Universal-Core clears its shared
// buffer each frame. Emoji operations retain an index, never a texture pointer.
// C2D_DrawText copies glyph coordinates into Citro2D's vertex buffer before
// returning (citro2d/source/text.c, C2Di_AppendVtx). GPU commands reference font
// sheets, not this parse buffer; eviction after DrawText needs no GPU fence.
struct PreparedOp {
    C2D_Font font=nullptr;
    std::string text;
    C2D_Text parsed{};
    float advance=0, size=0;
    bool image=false;
    EmojiImageKind image_kind=EmojiImageKind::Atlas;
    std::size_t image_index=0;
};
struct PreparedText {
    std::string source;
    std::uint32_t hash=0;
    std::uint64_t used=0;
    float size=0,width=0;
    std::uint16_t style=0;
    bool occupied=false,built=false,fallback=false;
    std::vector<PreparedOp> ops;
    C2D_TextBuf buffer=nullptr;
    std::size_t glyph_capacity=0,units=0;
};
constexpr std::size_t kPreparedSlots=256,kPreparedWays=8,kPreparedGlyphBudget=8192;
std::array<PreparedText,kPreparedSlots> g_prepared{};
std::size_t g_prepared_glyphs=0,g_prepared_units=0;
std::uint64_t g_prepared_serial=0;
#if defined(TG3DS_FONT_CACHE_TESTING)
bool g_prepared_enabled=true;
#endif
void discard_prepared(PreparedText& entry) {
    if(entry.buffer)C2D_TextBufDelete(entry.buffer);
    g_prepared_glyphs-=entry.glyph_capacity;
    g_prepared_units-=entry.units;
    entry={};
}
void clear_prepared() {
    for(auto& entry:g_prepared)discard_prepared(entry);
    g_prepared_serial=0;
}
PreparedText* prepared_for(float size,const std::string& text,std::uint16_t style) {
#if defined(TG3DS_FONT_CACHE_TESTING)
    if(!g_prepared_enabled)return nullptr;
#endif
    // Large posts are measured by layout, not retained as draw commands.
    if(text.size()>4096 || !std::isfinite(size))return nullptr;
    std::uint32_t hash=2166136261U;
    for(unsigned char c:text){hash^=c;hash*=16777619U;}
    std::uint32_t size_bits;std::memcpy(&size_bits,&size,sizeof(size));
    hash^=size_bits;hash*=16777619U;hash^=style;
    const auto base=(hash%(kPreparedSlots/kPreparedWays))*kPreparedWays;
    auto* victim=&g_prepared[base];
    for(std::size_t i=base;i<base+kPreparedWays;++i) {
        auto& entry=g_prepared[i];
        if(entry.occupied && entry.hash==hash && entry.size==size && entry.style==style && entry.source==text) {
            entry.used=++g_prepared_serial;return &entry;
        }
        if(!entry.occupied || (victim->occupied && entry.used<victim->used))victim=&entry;
    }
    discard_prepared(*victim);victim->source=text;victim->size=size;victim->style=style;
    victim->hash=hash;victim->used=++g_prepared_serial;victim->occupied=true;
    victim->width=std::numeric_limits<float>::quiet_NaN();
    return victim;
}

// Distance from the top of a drawn line to its baseline, in pixels. Citro2D
// normalises every face to a 30 px cell, so a font's own ascent has to be
// rescaled by its cell height to land in screen pixels.
float baseline_pixels(C2D_Font font, float effective_size) {
    const auto* info = C2D_FontGetInfo(font);
    if (!info || !info->tglp || info->tglp->cellHeight == 0) return 0.0f;
    return static_cast<float>(info->ascent) * (30.0f / static_cast<float>(info->tglp->cellHeight)) *
           effective_size;
}

float run_size(float size, C2D_Font font) {
    // Preserve the established shell/system sizing. The dedicated quote
    // face below is the only path that bypasses Citro2D's cell normalization.
    if (font != nullptr && font == g_reading_font_11) {
        // Citro2D normalizes every font to a 30px cell. Cancel that built-in
        // scale so the glyph bitmap is sampled at exactly one screen pixel.
        return C2D_FontGetInfo(font)->tglp->cellHeight / 30.0f;
    }
    return font == nullptr ? size * 0.60f : size;
}

bool is_render_only_control(std::uint32_t codepoint) {
    return codepoint == 0x200dU || codepoint == 0xfe0eU ||
           codepoint == 0xfe0fU;
}

// Keep Japanese/CJK on Nintendo's region-aware shared font. The bundled
// faces cover Latin, Cyrillic and emoji. Missing glyphs are skipped.
bool resolve_glyph(const Utf8Codepoint& decoded, float size, Glyph& glyph, std::uint16_t style = 0) {
    const bool use_content_font =
        g_content_font != nullptr && !uses_3ds_system_font(decoded.value);
    if (!decoded.valid) {
        glyph = {use_content_font ? g_content_font : nullptr, 0xfffdU};
        return true;
    }
    if (use_content_font) {
        const std::optional<std::uint32_t> mapped =
            content_font_codepoint(decoded.value);
        if (!mapped.has_value()) {
            return false;
        }
        C2D_Font face = g_content_font;
        const float pixels = size * 18.0f;
        if (std::abs(pixels - 11.0f) < 0.01f && g_reading_font_11 != nullptr)
            face = g_reading_font_11;
        // Keep emoji on the regular face/atlas. Styled faces contain text only.
        if (!is_3ds_emoji(decoded.value) && !is_3ds_emoji_candidate(decoded.value)) {
            int index = -1;
            if (style & TextMono) index = 3;
            else if ((style & (TextBold | TextItalic)) == (TextBold | TextItalic)) index = 2;
            else if (style & TextBold) index = 0;
            else if (style & TextItalic) index = 1;
            if (index >= 0 && g_rich_fonts[index]) face = g_rich_fonts[index];
        }
        glyph = {face, *mapped};
        return true;
    }
    if (is_render_only_control(decoded.value)) {
        return false;
    }
    glyph = {nullptr, decoded.value};
    return true;
}

float glyph_advance(const Glyph& glyph) {
    std::unordered_map<std::uint32_t, float>& cache =
        glyph.font != nullptr ? g_content_advances[glyph.font] : g_system_advances;
    const auto found = cache.find(glyph.codepoint);
    if (found != cache.end()) {
        return found->second;
    }

    float width = 0.0f;
    if (glyph.codepoint >= 0x20U && g_measure_buffer != nullptr) {
        std::string utf8;
        append_utf8(utf8, glyph.codepoint);
        C2D_Text text;
        C2D_TextBufClear(g_measure_buffer);
        C2D_TextFontParse(&text, glyph.font != nullptr ? glyph.font : Font,
                          g_measure_buffer, utf8.c_str());
        float height = 0.0f;
        C2D_TextGetDimensions(&text, 1.0f, 1.0f, &width, &height);
        C2D_TextBufClear(g_measure_buffer);
    }
    cache.emplace(glyph.codepoint, width);
    return width;
}

void exit_color_emoji_atlases() {
    for (std::size_t page = 0; page < kColorEmojiPageCount; ++page) {
        if (g_color_emoji_atlas_loaded[page]) {
            C3D_TexDelete(&g_color_emoji_atlases[page]);
        }
        g_color_emoji_atlases[page] = {};
        g_color_emoji_atlas_loaded[page] = false;
    }
    g_color_emoji_ready = false;
}

bool init_color_emoji_atlases() {
    exit_color_emoji_atlases();
    std::vector<std::uint8_t> bytes(kColorEmojiAtlasBytes);
    for (std::size_t page = 0; page < kColorEmojiPageCount; ++page) {
        std::ifstream input(kColorEmojiAtlasPaths[page],
                            std::ios::binary | std::ios::ate);
        if (!input || input.tellg() !=
                          static_cast<std::streamoff>(kColorEmojiAtlasBytes)) {
            exit_color_emoji_atlases();
            return false;
        }
        input.seekg(0, std::ios::beg);
        input.read(reinterpret_cast<char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        if (!input ||
            !C3D_TexInit(&g_color_emoji_atlases[page],
                         static_cast<u16>(kColorEmojiAtlasSize),
                         static_cast<u16>(kColorEmojiAtlasSize), GPU_RGBA8)) {
            exit_color_emoji_atlases();
            return false;
        }
        g_color_emoji_atlas_loaded[page] = true;
        C3D_TexSetFilter(&g_color_emoji_atlases[page], GPU_LINEAR,
                         GPU_LINEAR);
        C3D_TexSetWrap(&g_color_emoji_atlases[page], GPU_CLAMP_TO_EDGE,
                       GPU_CLAMP_TO_EDGE);
        C3D_TexUpload(&g_color_emoji_atlases[page], bytes.data());
        C3D_TexFlush(&g_color_emoji_atlases[page]);
    }
    g_color_emoji_ready = true;
    return true;
}

void discard_twemoji_texture(CachedTwemojiTexture& entry) {
    cancel_media_cpu_job(entry.cpu_token);
    if (entry.state == TwemojiTextureState::Ready) {
        C3D_TexDelete(&entry.texture);
    }
    entry = {};
}

void exit_twemoji_pack() {
    for (CachedTwemojiTexture& entry : g_twemoji_cache) {
        discard_twemoji_texture(entry);
    }
    g_twemoji_queue.clear();
    g_twemoji_use_counter = 0;
    g_twemoji_pack.clear();
}

bool init_twemoji_pack() {
    exit_twemoji_pack();
    return g_twemoji_pack.load("romfs:/emoji-apple.pack") ||
           g_twemoji_pack.load(kTwemojiPackPath);
}

CachedTwemojiTexture* find_twemoji_texture(std::size_t entry_index, bool large = false) {
    for (CachedTwemojiTexture& entry : g_twemoji_cache) {
        if (entry.state != TwemojiTextureState::Empty &&
            entry.entry_index == entry_index && entry.large == large) {
            entry.last_used = ++g_twemoji_use_counter;
            return &entry;
        }
    }
    return nullptr;
}

CachedTwemojiTexture* queue_twemoji_texture(std::size_t entry_index, bool large = false) {
    if (CachedTwemojiTexture* existing =
            find_twemoji_texture(entry_index, large)) {
        return existing;
    }
    CachedTwemojiTexture* selected = nullptr;
    const auto begin = large ? kTwemojiTextureSlots : 0;
    const auto end = large ? g_twemoji_cache.size() : kTwemojiTextureSlots;
    for (auto i = begin; i < end; ++i) {
        auto& entry = g_twemoji_cache[i];
        if (entry.state == TwemojiTextureState::Empty) {
            selected = &entry;
            break;
        }
        if (selected == nullptr || entry.last_used < selected->last_used) {
            selected = &entry;
        }
    }
    if (selected == nullptr) return nullptr;
    discard_twemoji_texture(*selected);
    selected->state = TwemojiTextureState::Pending;
    selected->entry_index = entry_index;
    selected->large = large;
    selected->last_used = ++g_twemoji_use_counter;
    g_twemoji_queue.emplace_back(entry_index, large);
    return selected;
}

bool upload_twemoji_texture(CachedTwemojiTexture& entry,
                            DecodedImage& decoded) {
    if (!C3D_TexInit(&entry.texture,
                     static_cast<u16>(decoded.texture_width),
                     static_cast<u16>(decoded.texture_height), GPU_RGBA8)) {
        entry.state = TwemojiTextureState::Failed;
        return false;
    }
    const float u_max = static_cast<float>(decoded.width) /
                        static_cast<float>(decoded.texture_width);
    const float v_min = 1.0f - static_cast<float>(decoded.height) /
                                  static_cast<float>(decoded.texture_height);
    entry.subtexture = {static_cast<u16>(decoded.width),
                        static_cast<u16>(decoded.height), 0.0f, 1.0f,
                        u_max, v_min};
    C3D_TexSetFilter(&entry.texture, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&entry.texture, GPU_CLAMP_TO_EDGE,
                   GPU_CLAMP_TO_EDGE);
    C3D_TexUpload(&entry.texture, decoded.pixels.data());
    C3D_TexFlush(&entry.texture);
    entry.state = TwemojiTextureState::Ready;
    return true;
}

bool draw_twemoji(std::size_t index, float x, float y, float size,
                  float advance) {
    if (stereo::suppressed()) return true;
    CachedTwemojiTexture* entry = queue_twemoji_texture(index);
    if (entry == nullptr || entry->state != TwemojiTextureState::Ready) {
        return false;
    }
    const C2D_Image image{&entry->texture, &entry->subtexture};
    const float draw_size = emoji_em_units() * size;
    // An emoji inside a line of text is text: it stays on the plane of the
    // line it belongs to.
    return C2D_DrawImageAt(
        image, x + stereo::shift() + (advance - draw_size) * 0.5f, y, 0.51f, nullptr,
        draw_size / static_cast<float>(entry->subtexture.width),
        draw_size / static_cast<float>(entry->subtexture.height));
}

std::optional<EmojiImageMatch> emoji_image_at(const std::string& text,
                                              std::size_t offset) {
    const std::optional<EmojiPackMatch> packed =
        g_twemoji_pack.match(text, offset);
    const std::optional<ColorEmojiSequenceMatch> atlas_sequence =
        g_color_emoji_ready ? color_emoji_sequence_at(text, offset)
                            : std::nullopt;

    // The tiny fixed atlas is the zero-latency fast path for its exact legacy
    // sequence. A longer modern grapheme beginning with the same codepoint
    // must still win as one image.
    if (atlas_sequence.has_value() &&
        (!packed.has_value() ||
         atlas_sequence->byte_width >= packed->byte_width)) {
        return EmojiImageMatch{EmojiImageKind::Atlas,
                               atlas_sequence->atlas_index,
                               atlas_sequence->byte_width};
    }
    if (!packed.has_value()) return std::nullopt;

    // Existing single-codepoint atlas entries stay immediate and avoid LRU
    // churn. Packed Twemoji handles the 587 newer singles and every modern
    // skin-tone/ZWJ/flag sequence that the old atlas cannot represent.
    if (g_color_emoji_ready && packed->component_count == 1) {
        const Utf8Codepoint first = utf8_decode(text, offset);
        if (first.valid && color_emoji_atlas_index(first.value).has_value()) {
            return std::nullopt;
        }
    }
    return EmojiImageMatch{EmojiImageKind::Packed, packed->entry_index,
                           packed->byte_width};
}

bool draw_color_emoji(std::size_t index, float x, float y, float size,
                      float advance) {
    const std::size_t page = index / kColorEmojiEntriesPerPage;
    if (!g_color_emoji_ready || page >= kColorEmojiPageCount ||
        !g_color_emoji_atlas_loaded[page]) {
        return false;
    }
    if (stereo::suppressed()) return true;
    const std::size_t local = index % kColorEmojiEntriesPerPage;
    const std::size_t column = local % 21U;
    const std::size_t row = local / 21U;
    const float left = static_cast<float>(column * kColorEmojiTileSize) /
                       static_cast<float>(kColorEmojiAtlasSize);
    const float right =
        static_cast<float>((column + 1U) * kColorEmojiTileSize) /
        static_cast<float>(kColorEmojiAtlasSize);
    const float top = 1.0f -
                      static_cast<float>(row * kColorEmojiTileSize) /
                          static_cast<float>(kColorEmojiAtlasSize);
    const float bottom =
        1.0f - static_cast<float>((row + 1U) * kColorEmojiTileSize) /
                   static_cast<float>(kColorEmojiAtlasSize);
    const Tex3DS_SubTexture subtexture{
        static_cast<u16>(kColorEmojiTileSize),
        static_cast<u16>(kColorEmojiTileSize), left, top, right, bottom};
    const C2D_Image image{&g_color_emoji_atlases[page], &subtexture};
    const float draw_size = emoji_em_units() * size;
    return C2D_DrawImageAt(
        image, x + stereo::shift() + (advance - draw_size) * 0.5f, y, 0.51f, nullptr,
        draw_size / static_cast<float>(kColorEmojiTileSize),
        draw_size / static_cast<float>(kColorEmojiTileSize));
}

}  // namespace

// The ascender of the loaded content font, read once it exists.
C2D_Font content_font_handle() { return g_content_font; }
C2D_Font system_font_handle() { return Font; }
C2D_Font reading_font_handle() { return g_reading_font_11; }

float emoji_em_units() {
    if (emoji_em_units_cached <= 0.0f) {
        const auto* info = g_content_font ? C2D_FontGetInfo(g_content_font) : nullptr;
        const float ascent = info ? static_cast<float>(info->ascent) : 0.0f;
        if (!g_content_font) return kEmojiEmFallback;
        emoji_em_units_cached = ascent > 0.0f ? ascent : kEmojiEmFallback;
    }
    return emoji_em_units_cached;
}

bool init_content_font() {
    exit_content_font();
    (void)Gui::loadFont(g_content_font, "romfs:/telegram-ui.bcfnt");
    (void)Gui::loadFont(g_reading_font_11, "romfs:/telegram-ui-11.bcfnt");
    if (g_reading_font_11 != nullptr)
        C2D_FontSetFilter(g_reading_font_11, GPU_NEAREST, GPU_NEAREST);
    for (std::size_t i = 0; i < g_rich_fonts.size(); ++i)
        (void)Gui::loadFont(g_rich_fonts[i], kRichFontPaths[i]);
    g_measure_buffer = C2D_TextBufNew(kMeasureBufferGlyphs);
    (void)init_color_emoji_atlases();
    (void)init_twemoji_pack();
    return g_content_font != nullptr;
}

void pump_content_font() {
    // GPU ownership stays here. Pack reads and PNG decoding happen only on the
    // shared CPU worker, and a completed image cannot outlive its cache slot.
    for (auto& entry : g_twemoji_cache) {
        if (!entry.cpu_token) continue;
        MediaCpuResult result;
        if (!take_media_cpu_result(entry.cpu_token, result)) continue;
        entry.cpu_token = 0;
        if (!result.ok || !upload_twemoji_texture(entry, result.image))
            entry.state = TwemojiTextureState::Failed;
        return;
    }
    while (!g_twemoji_queue.empty()) {
        const auto key = g_twemoji_queue.front();
        const auto index = key.first;
        g_twemoji_queue.pop_front();
        auto* entry = find_twemoji_texture(index, key.second);
        if (!entry || entry->state != TwemojiTextureState::Pending || entry->cpu_token) continue;
        MediaCpuJob job;job.kind=MediaCpuKind::DecodeImageFileRange;job.dimension=entry->large ? 72 : kTwemojiDecodePixels;
        if (!g_twemoji_pack.png_location(index,job.path,job.offset,job.length)) {
            entry->state=TwemojiTextureState::Failed;return;
        }
        entry->cpu_token=submit_media_cpu_job(std::move(job));
        if (!entry->cpu_token) g_twemoji_queue.push_front(key);
        return;
    }
}

bool is_single_display_emoji(const std::string& text) {
    if (text.empty() || text.size() > 64) return false;
    const auto match = g_twemoji_pack.match(text, 0);
    if (match && match->byte_width == text.size()) return true;
    const auto fallback = color_emoji_sequence_at(text, 0);
    return fallback && fallback->byte_width == text.size();
}

bool draw_large_emoji(const std::string& text, float x, float y, float pixels, bool breathe) {
    if (stereo::suppressed()) return true;
    const auto match = g_twemoji_pack.match(text, 0);
    if (!match || match->byte_width != text.size()) return false;
    auto* entry = queue_twemoji_texture(match->entry_index, true);
    if (!entry || entry->state != TwemojiTextureState::Ready) return false;
    const C2D_Image image{&entry->texture, &entry->subtexture};
    // A message that is one emoji steps out of the screen and breathes. Every
    // other use of this drawing, such as the call verification row, keeps the
    // plane of whatever is drawing it.
    const float scale = breathe ? stereo::breathing_scale() : 1.0f;
    const stereo::ScopedLayer layer(breathe ? stereo::breathing_layer()
                                            : stereo::current_layer());
    const float size = pixels * scale;
    const float inset = (pixels - size) * 0.5f;
    return C2D_DrawImageAt(image, x + inset + stereo::shift(), y + inset, 0.51f, nullptr,
        size / entry->subtexture.width, size / entry->subtexture.height);
}

void exit_content_font() {
    clear_prepared();
    exit_twemoji_pack();
    exit_color_emoji_atlases();
    if (g_content_font != nullptr) {
        (void)Gui::unloadFont(g_content_font);
    }
    g_content_font = nullptr;
    emoji_em_units_cached = 0.0f;
    if (g_reading_font_11 != nullptr) (void)Gui::unloadFont(g_reading_font_11);
    g_reading_font_11 = nullptr;
    for (auto& font : g_rich_fonts) { if (font) (void)Gui::unloadFont(font); font = nullptr; }
    if (g_measure_buffer != nullptr) {
        C2D_TextBufDelete(g_measure_buffer);
    }
    g_measure_buffer = nullptr;
    g_content_advances.clear();
    g_system_advances.clear();
}

static float measure_uncached(float size, const std::string& text, std::uint16_t style) {
    platform::ScopedSlowTrace trace("text/measure-cold");
    float width = 0.0f;
    for (std::size_t offset = 0; offset < text.size();) {
        const std::optional<EmojiImageMatch> image =
            emoji_image_at(text, offset);
        if (image.has_value()) {
            width += emoji_em_units() * size;
            offset += image->byte_width;
            continue;
        }
        const Utf8Codepoint decoded = utf8_decode(text, offset);
        offset += decoded.width == 0 ? 1 : decoded.width;
        Glyph glyph;
        if (resolve_glyph(decoded, size, glyph, style)) {
            float advance = glyph_advance(glyph);
            if (g_color_emoji_ready && decoded.valid && advance <= 0.0f &&
                color_emoji_atlas_index(decoded.value).has_value()) {
                advance = emoji_em_units();
            }
            width += advance * run_size(size, glyph.font);
        }
    }
    return width;
}

float measure_styled_text(float size,const std::string& text,std::uint16_t style) {
    platform::ScopedSlowTrace trace("text/measure");
    auto* entry=prepared_for(size,text,style);
    if(!entry)return measure_uncached(size,text,style);
    if(std::isnan(entry->width))entry->width=measure_uncached(size,text,style);
    return entry->width;
}
static void draw_source(float x, float y, float size, u32 color,
                      const std::string& text, std::uint16_t style, int flags, PreparedText* capture=nullptr) {
    float cursor = x;
    const float width = measure_styled_text(size, text, style);
    switch (flags & C2D_AlignMask) {
        case C2D_AlignRight:
            cursor -= width;
            break;
        case C2D_AlignCenter:
            cursor -= width / 2.0f;
            break;
        default:
            break;
    }

    const int draw_flags = flags & ~C2D_AlignMask;
    FontRun pending;
    const auto flush_pending = [&]() {
        if (pending.text.empty()) return;
        const float effective_size = run_size(size, pending.font);
        if(capture) {
            PreparedOp op;op.font=pending.font;op.text=std::move(pending.text);
            op.advance=pending.advance;op.size=effective_size;
            capture->ops.push_back(std::move(op));
        } else if (!stereo::suppressed()) {
            // Same baseline alignment as the prepared path below: the two must
            // draw identically, cached or not.
            float draw_y = std::round(y);
            if (!pending.font) {
                const float shared = baseline_pixels(nullptr, effective_size);
                const float own = baseline_pixels(g_content_font, size);
                if (shared > 0.0f && own > 0.0f) draw_y = std::round(y + own - shared);
            }
            Gui::DrawString(std::round(cursor + stereo::shift()), draw_y, effective_size,
                            color, pending.text, 0, 0, pending.font, draw_flags);
        }
        cursor += pending.advance * effective_size;
        pending = {};
    };

    for (std::size_t offset = 0; offset < text.size();) {
        const std::optional<EmojiImageMatch> image =
            emoji_image_at(text, offset);
        if (image.has_value()) {
            flush_pending();
            const float advance = emoji_em_units() * size;
            if(capture) {
                PreparedOp op;op.image=true;op.image_kind=image->kind;op.image_index=image->image_index;
                op.advance=emoji_em_units();op.size=size;capture->ops.push_back(std::move(op));
                cursor+=advance;offset+=image->byte_width;continue;
            }
            const bool drawn =
                image->kind == EmojiImageKind::Atlas
                    ? draw_color_emoji(image->image_index, cursor, y, size,
                                       advance)
                    : draw_twemoji(image->image_index, cursor, y, size,
                                   advance);
            if (drawn || image->kind == EmojiImageKind::Packed) {
                // A new packed emoji is queued here and appears on the next
                // frame. Reserve its final width immediately so messages and
                // controls never jump as textures arrive.
                cursor += advance;
                offset += image->byte_width;
                continue;
            }
        }
        const Utf8Codepoint decoded = utf8_decode(text, offset);
        offset += decoded.width == 0 ? 1 : decoded.width;
        Glyph glyph;
        if (!resolve_glyph(decoded, size, glyph, style)) continue;

        float unscaled_advance = glyph_advance(glyph);
        const std::optional<std::size_t> atlas_index =
            decoded.valid ? color_emoji_atlas_index(decoded.value)
                          : std::nullopt;
        if (g_color_emoji_ready && atlas_index.has_value()) {
            flush_pending();
            if (unscaled_advance <= 0.0f) {
                unscaled_advance = emoji_em_units();
            }
            const float effective_size = run_size(size, glyph.font);
            const float advance = unscaled_advance * effective_size;
            if(capture) {
                PreparedOp op;op.image=true;op.image_kind=EmojiImageKind::Atlas;op.image_index=*atlas_index;
                op.advance=unscaled_advance;op.size=effective_size;capture->ops.push_back(std::move(op));
                cursor+=advance;continue;
            }
            if (draw_color_emoji(*atlas_index, cursor, y, effective_size,
                                 advance)) {
                cursor += advance;
                continue;
            }
        }

        if (!pending.text.empty() && pending.font != glyph.font) {
            flush_pending();
        }
        pending.font = glyph.font;
        append_utf8(pending.text, glyph.codepoint);
        pending.advance += unscaled_advance;
    }
    flush_pending();
}

void draw_styled_text(float x,float y,float size,u32 color,const std::string& text,std::uint16_t style,int flags) {
    platform::ScopedSlowTrace trace("text/draw");
    // The second eye redraws the top screen only; bottom-screen text would
    // otherwise land on the top target, which is still bound.
    if (stereo::suppressed()) return;
    auto* entry=prepared_for(size,text,style);
    if(!entry){draw_source(x,y,size,color,text,style,flags);return;}
    if(std::isnan(entry->width))entry->width=measure_uncached(size,text,style);
    if(entry->fallback){draw_source(x,y,size,color,text,style,flags);return;}
    if(!entry->built) {
        platform::ScopedSlowTrace prepare_trace("text/prepare-cold");
        draw_source(0,0,size,color,text,style,0,entry);
        std::size_t capacity=0;
        bool atlas_fallback=false;
        for(const auto& op:entry->ops) {
            capacity+=op.text.size();
            atlas_fallback=atlas_fallback || (op.image && op.image_kind==EmojiImageKind::Atlas);
        }
        // A failed atlas draw falls back to font glyphs (and, for sequences,
        // the remaining components), changing run grouping and advances. Keep
        // that exact path rather than replaying already drawn text after an
        // image failure. Packed emoji always reserves its width, so it is safe
        // to retain. No GPU command has been issued during capture above.
        if(atlas_fallback) {
            entry->fallback=true;
            std::vector<PreparedOp>().swap(entry->ops);
            draw_source(x,y,size,color,text,style,flags);
            return;
        }
        // C2D allocation is bounded even if many unrelated strings are drawn.
        if(capacity>1024 || entry->ops.size()>1024){entry->fallback=true;std::vector<PreparedOp>().swap(entry->ops);draw_source(x,y,size,color,text,style,flags);return;}
        const auto units=capacity+entry->ops.capacity()*4;
        while(g_prepared_units+units>kPreparedGlyphBudget) {
            PreparedText* victim=nullptr;
            for(auto& other:g_prepared)if(&other!=entry && other.units &&
                (!victim||other.used<victim->used))victim=&other;
            if(!victim)break;
            discard_prepared(*victim);
        }
        if(capacity) {
            entry->buffer=C2D_TextBufNew(capacity);
            if(!entry->buffer){entry->fallback=true;std::vector<PreparedOp>().swap(entry->ops);draw_source(x,y,size,color,text,style,flags);return;}
            entry->glyph_capacity=capacity;g_prepared_glyphs+=capacity;
            platform::ScopedSlowTrace parse_trace("text/parse-cold");
            for(auto& op:entry->ops)if(!op.image) {
                C2D_TextFontParse(&op.parsed,op.font?op.font:Font,entry->buffer,op.text.c_str());
                C2D_TextOptimize(&op.parsed);
                std::string().swap(op.text);
            }
        }
        entry->units=units;g_prepared_units+=units;
        entry->built=true;
    }
    float cursor=x;
    if((flags&C2D_AlignMask)==C2D_AlignRight)cursor-=entry->width;
    else if((flags&C2D_AlignMask)==C2D_AlignCenter)cursor-=entry->width/2.0f;
    platform::ScopedSlowTrace command_trace("text/commands");
    // Glyphs stay pixel aligned in both eyes: the parallax is applied before
    // rounding, never as a blurry half-pixel offset in one eye only.
    const float text_shift = stereo::shift();
    for(const auto& op:entry->ops) {
        if(op.image) {
            if(op.image_kind==EmojiImageKind::Atlas)draw_color_emoji(op.image_index,cursor,y,op.size,op.advance*op.size);
            else draw_twemoji(op.image_index,cursor,y,op.size,op.advance*op.size);
        } else {
            float draw_y=std::round(y);
            if(!op.font) {
                // Japanese and the other scripts the bundled faces do not cover
                // come from the console's shared font, which has its own cell
                // and ascent. Line them up by baseline instead of by the top of
                // the line box, or they hang above the text they sit in. When
                // either face refuses its metrics, keep the previous placement.
                const float shared=baseline_pixels(nullptr,op.size);
                const float own=baseline_pixels(g_content_font,size);
                if(shared>0.0f && own>0.0f) draw_y=std::round(y+own-shared);
                // Gui::DrawString applies this nudge itself on the uncached
                // path; the prepared path draws through Citro2D directly, so it
                // has to match, or cached and uncached text would disagree.
                if(loadedSystemFont==CFG_REGION_CHN || loadedSystemFont==CFG_REGION_KOR ||
                   loadedSystemFont==CFG_REGION_TWN)
                    draw_y+=3.0f*op.size;
            }
            C2D_DrawText(&op.parsed,C2D_WithColor|(flags&~C2D_AlignMask),std::round(cursor+text_shift),draw_y,0.5f,op.size,op.size,color);
        }
        cursor+=op.advance*op.size;
    }
}
#if defined(TG3DS_FONT_CACHE_TESTING)
void set_text_preparation_cache_enabled(bool enabled){clear_prepared();g_prepared_enabled=enabled;}
#endif

float measure_text(float size, const std::string& text) {
    return measure_styled_text(size, text, TextRegular);
}
void draw_text(float x, float y, float size, u32 color,
               const std::string& text, int flags) {
    draw_styled_text(x, y, size, color, text, TextRegular, flags);
}

}  // namespace tg3ds::ui
