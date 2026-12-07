// Sporegram — <citro2d.h> as the Switch build sees it: the same API, backed by
// SDL2.
//
// The whole UI layer draws through citro2d, but it uses a remarkably small
// part of it — about twenty functions, all plain 2D. Reimplementing that
// surface is far less work than forking render.cpp and fonts.cpp, and it ports
// all twenty-four citro-coupled files at once instead of two, with no edit to
// any of them.
//
// Two differences from the real citro2d are deliberate and worth knowing:
//
//   * There is no depth buffer. citro2d resolves overlap with a depth test, so
//     `z` arguments are accepted and ignored, and drawing is resolved by order
//     instead — the painter's algorithm. Upstream already compensates for the
//     depth test in places (see the badge comment in render.hpp); under draw
//     order those compensations remain correct, because they work by drawing
//     the pill before the label either way. C3D_DepthTest becomes a no-op.
//
//   * Colours keep citro2d's packing, 0xAABBGGRR — red in the low byte. This
//     is not arbitrary: render.cpp unpacks an ink colour by hand to derive a
//     translucent badge, so a different order would silently swap red and blue
//     rather than fail to build.

#pragma once

#include <3ds.h>

#include <cstddef>
#include <string>

// ── Colour ───────────────────────────────────────────────────────────────────

constexpr u32 C2D_Color32(int r, int g, int b, int a) {
    return (static_cast<u32>(a & 0xFF) << 24) | (static_cast<u32>(b & 0xFF) << 16) |
           (static_cast<u32>(g & 0xFF) << 8) | static_cast<u32>(r & 0xFF);
}

constexpr u32 C2D_Color32f(float r, float g, float b, float a) {
    return C2D_Color32(static_cast<int>(r * 255.0f), static_cast<int>(g * 255.0f),
                       static_cast<int>(b * 255.0f), static_cast<int>(a * 255.0f));
}

// ── Texture formats and sampler state ────────────────────────────────────────
// Accepted for source compatibility. SDL textures are always RGBA8 with linear
// filtering and clamped edges, which is what every call site asks for anyway.

enum GPU_TEXCOLOR { GPU_RGBA8 = 0 };
enum GPU_TEXTURE_FILTER_PARAM { GPU_NEAREST = 0, GPU_LINEAR = 1 };
enum GPU_TEXTURE_WRAP_PARAM { GPU_CLAMP_TO_EDGE = 0, GPU_REPEAT = 1 };
enum GPU_TESTFUNC { GPU_NEVER = 0, GPU_ALWAYS = 1 };
enum GPU_WRITEMASK { GPU_WRITE_COLOR = 0x4 };
enum GPU_SCISSORMODE { GPU_SCISSOR_DISABLE = 0, GPU_SCISSOR_NORMAL = 3 };

// ── Textures and images ──────────────────────────────────────────────────────

struct C3D_Tex {
    void* handle = nullptr;   // SDL_Texture*, opaque here to keep SDL out of the API
    u16 width = 0;
    u16 height = 0;
    bool live = false;
};

struct Tex3DS_SubTexture {
    u16 width = 0;
    u16 height = 0;
    float left = 0.0f;
    float top = 0.0f;
    float right = 1.0f;
    float bottom = 1.0f;
};

struct C2D_Image {
    C3D_Tex* tex = nullptr;
    const Tex3DS_SubTexture* subtex = nullptr;
};

bool C3D_TexInit(C3D_Tex* tex, u16 width, u16 height, GPU_TEXCOLOR format);
void C3D_TexDelete(C3D_Tex* tex);
void C3D_TexSetFilter(C3D_Tex* tex, GPU_TEXTURE_FILTER_PARAM mag,
                      GPU_TEXTURE_FILTER_PARAM min);
void C3D_TexSetWrap(C3D_Tex* tex, GPU_TEXTURE_WRAP_PARAM s,
                    GPU_TEXTURE_WRAP_PARAM t);
// citro2d takes tiled data; this takes plain row-major RGBA8, because every
// caller here builds its pixels itself rather than loading a .t3x.
void C3D_TexUpload(C3D_Tex* tex, const void* data);
void C3D_TexFlush(C3D_Tex* tex);

bool C2D_DrawImageAt(C2D_Image image, float x, float y, float z,
                     const void* tint = nullptr, float scale_x = 1.0f,
                     float scale_y = 1.0f);

// ── Shapes ───────────────────────────────────────────────────────────────────

void C2D_DrawRectSolid(float x, float y, float z, float w, float h, u32 color);
void C2D_DrawTriangle(float x0, float y0, u32 c0, float x1, float y1, u32 c1,
                      float x2, float y2, u32 c2, float z);

// ── Text ─────────────────────────────────────────────────────────────────────
// citro2d parses a string into a C2D_Text against a glyph buffer, then draws
// it. Here a C2D_Text simply remembers the string and its face; the rasterising
// happens at draw time through freetype, cached by (string, face, size).

struct C2D_Font_s;
using C2D_Font = C2D_Font_s*;

struct C2D_TextBuf_s;
using C2D_TextBuf = C2D_TextBuf_s*;

struct C2D_Text {
    std::string text;
    C2D_Font font = nullptr;
    C2D_TextBuf buf = nullptr;
};

// Font metrics, in the shape citro2d reports them. cellHeight and ascent are
// read by the layout code to place baselines, so they must be real values from
// the loaded face rather than plausible constants.
struct C2D_FontTglp {
    float cellHeight = 0.0f;
};

struct C2D_FontInfo {
    C2D_FontTglp storage;
    C2D_FontTglp* tglp = &storage;
    unsigned char ascent = 0;
};

constexpr int C2D_AlignLeft = 0;
constexpr int C2D_AlignRight = 1;
constexpr int C2D_AlignCenter = 2;
constexpr int C2D_AlignMask = 3;
constexpr int C2D_WithColor = 4;

const C2D_FontInfo* C2D_FontGetInfo(C2D_Font font);
void C2D_FontSetFilter(C2D_Font font, GPU_TEXTURE_FILTER_PARAM mag,
                       GPU_TEXTURE_FILTER_PARAM min);

C2D_TextBuf C2D_TextBufNew(std::size_t glyph_capacity);
void C2D_TextBufDelete(C2D_TextBuf buf);
void C2D_TextBufClear(C2D_TextBuf buf);

void C2D_TextFontParse(C2D_Text* text, C2D_Font font, C2D_TextBuf buf,
                       const char* utf8);
void C2D_TextOptimize(C2D_Text* text);
void C2D_TextGetDimensions(const C2D_Text* text, float scale_x, float scale_y,
                           float* out_width, float* out_height);
void C2D_DrawText(const C2D_Text* text, int flags, float x, float y, float z,
                  float scale_x, float scale_y, u32 color);

// ── Panes ────────────────────────────────────────────────────────────────────
// The Switch has one wide screen where the 3DS has two stacked ones, so the
// layout puts the chat list beside the conversation rather than above it. Each
// pane is a self-contained virtual console: begin_top() and begin_bottom()
// select the upper and lower surface *of the active pane*, which keeps every
// view's "I own both screens" assumption true while producing a side-by-side
// layout.
//
// Only the draw dispatch calls this, to say which pane a view belongs in.

#define SPOREGRAM_PANE_LEFT 0
#define SPOREGRAM_PANE_RIGHT 1
// The whole surface. Boot, login, settings and the media viewer are not part of
// the list/conversation pair and leave the dispatch before it, so they want the
// screen rather than a pane. The front end selects this at the start of every
// frame, and only the paired dispatch moves away from it.
#define SPOREGRAM_PANE_FULL 2

extern "C" void sporegram_pane(int pane);

// Where a pane actually sits, in physical pixels. For the diagnostic overlay:
// a layout that looks wrong is far quicker to read from an outline of the panes
// than from guessing which of scale, viewport and view is misplaced.
extern "C" void sporegram_pane_rect(int pane, int* x, int* y, int* w, int* h);
extern "C" float sporegram_scale();

// ── Frame and target state ───────────────────────────────────────────────────

void C2D_Prepare();
void C2D_Flush();
void C2D_TargetClear(void* target, u32 color);

// No depth buffer exists, so this is accepted and ignored; see the note above.
void C3D_DepthTest(bool enable, GPU_TESTFUNC function, GPU_WRITEMASK mask);
// Maps to SDL's clip rectangle. The 3DS expresses scissor rectangles in the
// rotated screen space of its panels; here the arguments are plain screen
// pixels, which is how every call site already reasons about them.
void C3D_SetScissor(GPU_SCISSORMODE mode, u32 left, u32 top, u32 right,
                    u32 bottom);
bool C3D_FrameBegin(unsigned char flags);
