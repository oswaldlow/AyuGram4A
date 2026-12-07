// Sporegram — the drawing layer for the Switch interface.
//
// SDL2 for shapes, freetype for glyphs. No citro2d and no compatibility layer:
// this interface is composed for one wide screen, so it draws against the
// hardware directly rather than through a translation of the 3DS's API.
//
// Coordinates are design units (720p pixels). Draw multiplies by the display
// scale, so `rect(0, 0, 100, 20)` is 100x20 handheld and 150x30 docked, and
// every constant in theme.hpp means the same thing in both modes.

#pragma once

#include <SDL2/SDL.h>

#include <cstddef>
#include <string>

#include "theme.hpp"

namespace sporegram::draw {

enum class Face {
    Regular,
    Bold,
    Italic,
    Mono,
};

// Loads the faces from romfs and binds the renderer. Fails if freetype or the
// fonts are unavailable, which is worth surfacing: an interface with shapes and
// no text reads as a broken renderer rather than a missing file.
bool init(SDL_Renderer* renderer, int width, int height);
void shutdown();

// Call when the surface size changes — docking, principally.
void resize(int width, int height);

// For code that manages its own textures — the avatar cache, principally —
// rather than drawing through the primitives below.
SDL_Renderer* renderer();

float scale();
float width();   // in design units
float height();

// ── Shapes ───────────────────────────────────────────────────────────────────

void rect(float x, float y, float w, float h, theme::Color color);
void rounded(float x, float y, float w, float h, float radius,
             theme::Color color);
void circle(float cx, float cy, float radius, theme::Color color);

// One-sided rounding, for a bubble whose tail corner stays square.
enum class Corner : unsigned {
    None = 0,
    TopLeft = 1,
    TopRight = 2,
    BottomLeft = 4,
    BottomRight = 8,
    All = 15,
};
void bubble(float x, float y, float w, float h, float radius, unsigned corners,
            theme::Color color);

// A hollow outline. Until this existed an outline was two filled rectangles,
// one inside the other, which works only where the caller knows what is behind
// it — so a focus ring could never be drawn over a photograph, and a key cap
// could not be a circle with the ground showing through. `thickness` grows
// inwards from the given rectangle.
void ring(float x, float y, float w, float h, float radius, float thickness,
          theme::Color color);
void ring_circle(float cx, float cy, float radius, float thickness,
                 theme::Color color);

// A vertical ramp between two colours, in horizontal bands. The mockups ground
// every screen in one — `radial-gradient(… #1e2132, #161826, #12131f)` — and a
// flat fill is the one thing that makes a dark interface look unfinished.
void vgradient(float x, float y, float w, float h, theme::Color top,
               theme::Color bottom);

// ── Text ─────────────────────────────────────────────────────────────────────

// Draws one line, unwrapped, from its top-left corner. Returns the advance, so
// runs of mixed faces can be laid end to end.
float text(float x, float y, float size, theme::Color color,
           const std::string& utf8, Face face = Face::Regular);

float measure(float size, const std::string& utf8, Face face = Face::Regular);

// Height of one line at this size, from the face's own metrics rather than a
// guessed multiple of the size.
float line_height(float size, Face face = Face::Regular);

// Trims to fit, appending an ellipsis, on whole characters — trimming by byte
// would cut a Cyrillic character in half and render a replacement glyph.
std::string elide(float size, const std::string& utf8, float max_width,
                  Face face = Face::Regular);

// ── Clipping ─────────────────────────────────────────────────────────────────
// Panes and scrolling lists both need content cut at their edges. Nested, so a
// row inside a pane can clip further without losing the pane's bound.

void push_clip(float x, float y, float w, float h);
void pop_clip();

}  // namespace sporegram::draw
