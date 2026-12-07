// Sporegram — Universal-Core's "screenCommon.hpp" as the Switch build sees it.
//
// Upstream declares the three citro3d render targets the 3DS draws into: the
// top screen, its right eye, and the touch screen. A Switch has one surface and
// SDL owns it, so these are declared to satisfy the reference and left null —
// render.cpp passes them to Gui::ScreenDraw, which ignores its argument here.
//
// The fade globals belong to Universal-Core's screen transitions, which this
// project does not use; they are declared because the header is included whole.

#pragma once

#include <citro2d.h>

struct C3D_RenderTarget;

extern C3D_RenderTarget *Top, *TopRight, *Bottom;
extern bool fadeout, fadein, fadeout2, fadein2;
extern int fadealpha, fadecolor;
