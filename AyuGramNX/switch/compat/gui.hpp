// Sporegram — Universal-Core's "gui.hpp" as the Switch build sees it.
//
// Universal-Core is a 3DS/DS library: it owns citro3d render targets, the two
// physical screens and the console's font loader, none of which exist here. The
// UI layer only reaches into it for a handful of calls, so those are declared
// with the same signatures and implemented over SDL2 in switch/citro2d_sdl.cpp.
//
// Default arguments matter: call sites pass three arguments to DrawString and
// let the rest default, so the defaults have to match Universal-Core's exactly
// or the calls stop compiling.

#pragma once

#include <citro2d.h>

#include <string>

// Universal-Core takes a render target here. There is one surface on a Switch
// and SDL owns it, so the parameter is accepted and ignored.
struct C3D_RenderTarget;

// Universal-Core's system font. fonts.cpp declares this extern itself and uses
// it as the fallback for anything the bundled content face lacks — Japanese,
// Chinese and Korean above all. On Switch it is the console's own shared face,
// loaded from the `pl` service.
extern C2D_Font Font;

namespace Gui {

Result loadFont(C2D_Font& font, const char* path = "");
Result unloadFont(C2D_Font& font);

void DrawString(float x, float y, float size, u32 color, const std::string& text,
                int max_width = 0, int max_height = 0, C2D_Font font = nullptr,
                int flags = 0);
void DrawStringCentered(float x, float y, float size, u32 color,
                        const std::string& text, int max_width = 0,
                        int max_height = 0, C2D_Font font = nullptr,
                        int flags = 0);

float GetStringWidth(float size, const std::string& text, C2D_Font font = nullptr);
float GetStringHeight(float size, const std::string& text, C2D_Font font = nullptr);

void ScreenDraw(C3D_RenderTarget* screen);

// Universal-Core recycles its glyph buffers once a frame. Nothing is pooled per
// frame here — glyphs live in a cache keyed by face, size and codepoint, which
// survives across frames deliberately — so this is a no-op kept for the call.
void clearTextBufs();

}  // namespace Gui
