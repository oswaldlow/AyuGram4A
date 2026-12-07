// Sporegram — <3ds.h> as the Switch build sees it.
//
// Twenty-six files in the UI layer include <3ds.h> or <citro2d.h> without a
// platform guard. Editing every one of them would mean twenty-six conflicts
// against every upstream merge, forever, to say something that belongs in the
// build rather than in the sources. So the Switch build puts this directory
// ahead of the toolchain's include path and the sources compile unchanged.
//
// The pattern is upstream's own: tests/font_cache_stubs/ does exactly this to
// compile UI files on a development host.
//
// This is NOT an emulation of Horizon-on-3DS. It supplies the handful of type
// names and calls the unguarded code needs, mapped to their Switch equivalents.
// Anything genuinely 3DS-specific stays behind `#ifdef __3DS__`, which is false
// here, so it is never reached.

#pragma once

#include <switch.h>

#include <cstdint>

// libnx already defines u8/u16/u32/u64 and Result with the same meanings, so
// the integer vocabulary carries over untouched. Only what libnx lacks is
// declared below.

// 3DS: milliseconds since 1900. Only ever used as a monotonic-ish clock for
// animation and cache ages, never as a wall clock, so the epoch does not
// matter as long as it advances at the right rate and does not jump.
std::uint64_t osGetTime();

// ── Buttons ──────────────────────────────────────────────────────────────────
// The 3DS and the Switch both report held buttons as a bitmask, so the names
// map straight onto libnx's without any translation layer. The UI reads these
// directly, which is what makes a rename enough.
//
// Two are not literal mappings:
//   * The circle pad becomes the left stick, which is what it is.
//   * KEY_TOUCH has no Switch equivalent — a touch is not a button — so it
//     takes a free bit that the front end raises itself when the touchscreen
//     reports a press. It stays low while docked, where there is no
//     touchscreen, which is exactly the behaviour the UI needs.
enum {
    KEY_A = HidNpadButton_A,
    KEY_B = HidNpadButton_B,
    KEY_X = HidNpadButton_X,
    KEY_Y = HidNpadButton_Y,
    KEY_L = HidNpadButton_L,
    KEY_R = HidNpadButton_R,
    KEY_ZL = HidNpadButton_ZL,
    KEY_ZR = HidNpadButton_ZR,
    KEY_START = HidNpadButton_Plus,
    KEY_SELECT = HidNpadButton_Minus,

    KEY_DUP = HidNpadButton_Up,
    KEY_DDOWN = HidNpadButton_Down,
    KEY_DLEFT = HidNpadButton_Left,
    KEY_DRIGHT = HidNpadButton_Right,

    KEY_CPAD_UP = HidNpadButton_StickLUp,
    KEY_CPAD_DOWN = HidNpadButton_StickLDown,
    KEY_CPAD_LEFT = HidNpadButton_StickLLeft,
    KEY_CPAD_RIGHT = HidNpadButton_StickLRight,

    KEY_UP = HidNpadButton_Up | HidNpadButton_StickLUp,
    KEY_DOWN = HidNpadButton_Down | HidNpadButton_StickLDown,
    KEY_LEFT = HidNpadButton_Left | HidNpadButton_StickLLeft,
    KEY_RIGHT = HidNpadButton_Right | HidNpadButton_StickLRight,

    KEY_TOUCH = 1u << 30,
};

// A touch point in screen pixels. libctru names it in lower case, and the UI
// layer passes it through its own signatures, so the name has to match. The
// Switch reports touches through hidGetTouchScreenStates; the front end fills
// this in from there — and leaves it empty while docked, where there is no
// touchscreen at all.
typedef struct {
    u16 px;
    u16 py;
} touchPosition;

// The console's region, used to pick a default language. Horizon on Switch
// reports this through `set`, not `cfg`; the compat layer maps it.
enum CFG_Region {
    CFG_REGION_JPN = 0,
    CFG_REGION_USA = 1,
    CFG_REGION_EUR = 2,
    CFG_REGION_AUS = 3,
    CFG_REGION_CHN = 4,
    CFG_REGION_KOR = 5,
    CFG_REGION_TWN = 6,
};
