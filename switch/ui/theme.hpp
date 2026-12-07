// Sporegram — palette and metrics for the Switch interface.
//
// Sizes are in design units, which are 720p pixels: the interface is laid out
// for a handheld screen and multiplied by Draw::scale() when docked (1080/720 =
// 1.5). That keeps one set of numbers for both modes and makes every constant
// here mean something you can see on the handheld panel.
//
// This replaces nothing from the 3DS layout. The old views were composed for
// two stacked 400x240 panels; these are composed for one wide screen, which is
// why they are new numbers rather than converted ones.

#pragma once

#include <cstddef>
#include <cstdint>

namespace sporegram::theme {

// ── Nocturne ─────────────────────────────────────────────────────────────────
// From the Switch Telegram mockups: a near-neutral blue-grey ground with a
// single blurple accent used as a line and a glow, never as a flood. Values are
// taken from the mockups themselves rather than from the design system's
// stylesheet, because the mockups are what has to be matched.
//
// The role *names* are the ones the rest of this interface already uses, so
// this is a token swap in one file rather than a rename across every call site.
// What each name means here:
//
//   kCrust    the bars, top and bottom          kBase     conversation ground
//   kMantle   the list ground                   kSurface0 focused row, fields
//   kSurface1 hairline borders                  kSurface2 chips and counters
//   kMauve    the accent                        kOverlay0 the dimmest label
//
// This replaces Catppuccin Mocha. The palette is no longer shared with SSBot;
// the mockups are their own design language and asked for it.

struct Color {
    std::uint8_t r, g, b, a;
};

constexpr Color rgb(std::uint32_t hex, std::uint8_t alpha = 0xFF) {
    return Color{static_cast<std::uint8_t>((hex >> 16) & 0xFF),
                 static_cast<std::uint8_t>((hex >> 8) & 0xFF),
                 static_cast<std::uint8_t>(hex & 0xFF), alpha};
}

constexpr Color kBase = rgb(0x161826);        // the ground, everywhere
constexpr Color kMantle = rgb(0x1B1D2B);      // the list, a step off the ground
constexpr Color kCrust = rgb(0x232532);       // bars and panels
constexpr Color kSurface0 = rgb(0x2C2F3E);    // focused row, input field
constexpr Color kSurface1 = rgb(0x3F424D);    // hairlines and outlines
constexpr Color kSurface2 = rgb(0x292B31);    // chips, unread counters
constexpr Color kOverlay0 = rgb(0x75798C);    // the dimmest legible label
constexpr Color kText = rgb(0xE9E9ED);
constexpr Color kSubtext1 = rgb(0xB2B6CA);    // body text off the accent
constexpr Color kSubtext0 = rgb(0x9397AB);    // previews, timestamps
constexpr Color kMauve = rgb(0x9184D9);       // the accent: focus, badges
constexpr Color kBlue = rgb(0xB5ABFC);        // accent-400, links
constexpr Color kTeal = rgb(0xD2CEFD);        // accent-300, text-size accent
// neutral-300 — the mockups' colour for the letter inside a key cap and for a
// caption that belongs to a live binding. One step brighter than kSubtext1,
// which is what separates "you can press this" from "this is a label".
constexpr Color kCapText = rgb(0xCFD3E5);

// The ground is a ramp, not a fill: the mockups paint every frame with
// `radial-gradient(120% 90% at 8% 0%, #1e2132, #161826 55%, #12131f)`. Drawn
// here as a vertical one — the horizontal term is barely two values wide at
// this size, and a vertical ramp is sixteen fills instead of a shader.
constexpr Color kGroundTop = rgb(0x1E2132);
constexpr Color kGroundBottom = rgb(0x12131F);

// A scrim over whatever does not have the focus. The mockups dim the chat list
// to 60% the moment the conversation takes over, and that one change says
// where the buttons will go better than any caption.
constexpr Color kScrim = rgb(0x12131F, 0x6E);
constexpr Color kGreen = rgb(0x8FD1A8);       // delivered, online
constexpr Color kYellow = rgb(0xD9C98A);      // pending
constexpr Color kRed = rgb(0xD98A98);         // failure
constexpr Color kPeach = rgb(0xA7A1DB);       // the second accent role

// The saturated ground the mockups use for presence — a section divider, not a
// fill. Never spread over a large area.
constexpr Color kSection = rgb(0x262A60);
constexpr Color kSectionGlow = rgb(0x353B80);

// Bubbles. The accent carries at low weight rather than a flat fill, so a long
// conversation does not become a wall of purple.
constexpr Color kOutgoing = rgb(0x2B2741);    // accent-900
constexpr Color kIncoming = rgb(0x232532);
// The hairline around a bubble. The mockups outline both kinds — `0 0 0 1px
// #3f424d` and `#423a6a` — and without it a bubble on the gradient ground has
// no edge at all at the top of the screen, where the two values meet.
constexpr Color kIncomingEdge = rgb(0x3F424D);
constexpr Color kOutgoingEdge = rgb(0x423A6A);

// Avatar discs, when a chat has no photo. Kept inside the accent's own ramp and
// the muted neutrals: this palette holds its chroma low outside the accent, so
// a spread of bright hues would sit outside the design.
constexpr Color kAvatar[] = {rgb(0x9184D9), rgb(0xA7A1DB), rgb(0x796CBF),
                             rgb(0x7972A9), rgb(0x8FD1A8), rgb(0xD9C98A),
                             rgb(0xD98A98)};
constexpr std::size_t kAvatarCount = sizeof(kAvatar) / sizeof(kAvatar[0]);

// ── Metrics ──────────────────────────────────────────────────────────────────

namespace metric {

// A little over a third since the redesign: the column carries its own
// header (who, connection state) and the section tabs, which used to sit in a
// full-width bar above both panes.
constexpr float kListPaneFraction = 0.35f;

// The full-screen views (settings, album, profile, forward…) open with a head
// of kTopBarHeight + 14. The two panes no longer have a global bar above them —
// each pane's header starts at y = 0.
constexpr float kTopBarHeight = 44.0f;
constexpr float kChipPadX = 17.0f;      // inside a section chip
constexpr float kChipHeight = 28.0f;

constexpr float kBarHeight = 52.0f;     // legacy pane bar

// The redesigned pane headers. Both panes share the first band, so the hairline
// under it runs straight across the screen; the list adds its section tabs in
// a second band underneath.
constexpr float kPaneHeaderHeight = 60.0f;
constexpr float kTabStripHeight = 40.0f;
constexpr float kListHeaderHeight = kPaneHeaderHeight + kTabStripHeight;
constexpr float kComposeHeight = 64.0f; // input row under the conversation

// The button-hint bar across the bottom. The mockups make this a rule rather
// than a decoration — "not one state without a caption at the bottom of the
// screen" — because on a console the only way to learn a binding is to be told
// it.
//
// Sized from the mockups and then checked against a television rather than
// against the handheld panel: the bar is 104px in a 1080-tall frame and the
// cap inside it is a 46px circle with a 2px border, which is 69 and 31 in
// these units. 69 is a tenth of the screen for a caption, so the bar takes 58
// and the cap 30 — the same proportions, one notch tighter. The caption at 16
// units is 24 physical pixels docked, which is what a console's own interface
// uses and roughly twice what this bar carried before.
constexpr float kFooterHeight = 58.0f;
constexpr float kKeyCapHeight = 30.0f;  // a face button: a circle of this width
constexpr float kKeyCapBorder = 2.0f;
constexpr float kKeyCapPadX = 11.0f;    // inside a pill cap — L/R, ZL/ZR, ↑↓
constexpr float kCapGap = 9.0f;         // between a cap and its caption
constexpr float kHintGap = 22.0f;       // between one hint and the next

constexpr float kRowHeight = 68.0f;     // one chat in the list
constexpr float kRowPadding = 12.0f;
constexpr float kAvatarRadius = 23.0f;

constexpr float kBubblePaddingX = 15.0f;
constexpr float kBubblePaddingY = 10.0f;
constexpr float kBubbleRadius = 14.0f;
constexpr float kBubbleGap = 6.0f;
// A bubble never spans the whole pane: a line that long is hard to read back,
// and the asymmetry is what makes incoming and outgoing legible at a glance.
constexpr float kBubbleMaxFraction = 0.72f;

constexpr float kPadding = 16.0f;
constexpr float kFocusRail = 3.0f;      // the accent bar marking the focused pane

}  // namespace metric

namespace type {

// The mockups' own scale, divided by 1.5 to reach these units: 32 → 21 for a
// name, 28 → 19 for message text, 26 → 17 for a preview or a caption, 22 → 15
// for a stamp. Every size here went up by a step when the interface was
// checked on a television instead of on the handheld panel — the old 13-unit
// stamp is 19 physical pixels docked, which is unreadable from a sofa.
constexpr float kTitle = 22.0f;      // pane headers
constexpr float kName = 19.0f;       // chat name in the list
constexpr float kBody = 19.0f;       // message text
constexpr float kPreview = 17.0f;    // list preview line
constexpr float kMeta = 15.0f;       // timestamps, badges
constexpr float kHint = 16.0f;       // key hints in the footer
constexpr float kLabel = 13.0f;      // the smallest thing on screen: a shoulder
                                     // cap, a section kicker

}  // namespace type

}  // namespace sporegram::theme
