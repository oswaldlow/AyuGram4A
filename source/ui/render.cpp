#include "tg3ds/ui/stereo.hpp"
#include "tg3ds/app_identity.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/hint_diagnostics.hpp"
#include "tg3ds/ui/avatar_cache.hpp"

#include <algorithm>
#include <cctype>
#include <array>
#include "tg3ds/platform/slow_trace.hpp"
#include <cmath>

#include <citro2d.h>

#include "gui.hpp"
#include "screenCommon.hpp"
#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include "tg3ds/ui/unicode.hpp"

namespace tg3ds::ui::render {

namespace color {
u32 top = C2D_Color32(34, 36, 42, 255);
u32 bottom = C2D_Color32(38, 40, 47, 255);
u32 panel = C2D_Color32(45, 48, 55, 255);
u32 panel_high = C2D_Color32(52, 56, 65, 255);
u32 border = C2D_Color32(63, 67, 77, 255);
u32 key = C2D_Color32(69, 73, 85, 255);
u32 ink = C2D_Color32(236, 235, 231, 255);
u32 muted = C2D_Color32(185, 187, 194, 255);
u32 dim = C2D_Color32(143, 146, 156, 255);
u32 faint = C2D_Color32(95, 98, 107, 255);
u32 blue = C2D_Color32(46, 166, 230, 255);
u32 blue_dark = C2D_Color32(26, 42, 54, 255);
u32 outgoing = C2D_Color32(31, 58, 82, 255);
u32 outgoing_meta = C2D_Color32(143, 196, 230, 255);
u32 check = C2D_Color32(111, 211, 255, 255);
u32 failed = C2D_Color32(58, 34, 34, 255);
u32 danger = C2D_Color32(240, 96, 90, 255);
u32 warning = C2D_Color32(224, 168, 58, 255);
u32 banner_ink = C2D_Color32(224, 196, 106, 255);
u32 banner = C2D_Color32(42, 38, 24, 255);
u32 online = C2D_Color32(63, 143, 94, 255);
u32 offline = C2D_Color32(176, 64, 58, 255);
u32 connecting = C2D_Color32(201, 162, 39, 255);
u32 white = C2D_Color32(255, 255, 255, 255);
u32 brand = C2D_Color32(192, 57, 43, 255);
u32 overlay_soft = C2D_Color32(255, 255, 255, 13);
u32 overlay = C2D_Color32(255, 255, 255, 18);
u32 overlay_strong = C2D_Color32(255, 255, 255, 40);
u32 inset = C2D_Color32(38, 40, 47, 255);
u32 keyboard = C2D_Color32(230, 230, 233, 255);
u32 keyboard_key = C2D_Color32(251, 251, 252, 255);
u32 keyboard_ink = C2D_Color32(28, 29, 34, 255);
}  // namespace color

namespace {

constexpr float kPi = 3.14159265359f;
constexpr float kHalfPi = 1.57079632679f;
float gTextScale = 1.0f;

float effective_text_size(float size) {
    // Branding and large display labels keep their designed physical size;
    // the preference targets reading/UI text.
    return size >= type::large ? size : size * gTextScale;
}

float width_adapter(void*, float size, const std::string& text) {
    return measure_text(size, text);
}

const TextMeasure kMeasure{nullptr, width_adapter};

u32 avatar_color(std::size_t index) {
    constexpr u32 colors[] = {
        C2D_Color32(91, 127, 214, 255), C2D_Color32(201, 106, 69, 255),
        C2D_Color32(74, 154, 106, 255), C2D_Color32(143, 99, 201, 255),
        C2D_Color32(184, 149, 42, 255), C2D_Color32(58, 149, 168, 255),
        C2D_Color32(184, 90, 146, 255), C2D_Color32(122, 127, 138, 255),
    };
    return colors[index % (sizeof(colors) / sizeof(colors[0]))];
}

const char* connection_label(const AppModel& model) {
    if (model.phase == AppPhase::AuthConnecting ||
        model.phase == AppPhase::AuthQrConfig ||
        model.phase == AppPhase::AuthQrLoading ||
        model.phase == AppPhase::AuthQr ||
        model.phase == AppPhase::AuthQrExpired ||
        model.phase == AppPhase::AuthQrImporting ||
        model.phase == AppPhase::AuthPhone ||
        model.phase == AppPhase::AuthSendingCode ||
        model.phase == AppPhase::AuthCode ||
        model.phase == AppPhase::AuthPasswordLoading ||
        model.phase == AppPhase::AuthPassword ||
        model.phase == AppPhase::AuthSigningIn) {
        return "Login";
    }
    if (model.connected) {
        return model.phase == AppPhase::SyncingDialogs ? "Syncing" : "Online";
    }
    if (model.phase == AppPhase::Connecting ||
        model.phase == AppPhase::Connected) {
        return "Connecting";
    }
    return "Offline";
}

u32 connection_color(const AppModel& model) {
    if (model.phase == AppPhase::AuthConnecting ||
        model.phase == AppPhase::AuthQrConfig ||
        model.phase == AppPhase::AuthQrLoading ||
        model.phase == AppPhase::AuthQr ||
        model.phase == AppPhase::AuthQrExpired ||
        model.phase == AppPhase::AuthQrImporting ||
        model.phase == AppPhase::AuthPhone ||
        model.phase == AppPhase::AuthSendingCode ||
        model.phase == AppPhase::AuthCode ||
        model.phase == AppPhase::AuthPasswordLoading ||
        model.phase == AppPhase::AuthPassword ||
        model.phase == AppPhase::AuthSigningIn) {
        return color::connecting;
    }
    if (model.connected && model.phase != AppPhase::SyncingDialogs) {
        return color::online;
    }
    if (model.phase == AppPhase::Connecting ||
        model.phase == AppPhase::Connected ||
        model.phase == AppPhase::SyncingDialogs) {
        return color::connecting;
    }
    return color::offline;
}

void corner(float cx, float cy, float radius, float start, u32 fill,
            float z) {
    constexpr int segments = 8;
    // Evaluate the exact original float expressions once for each quadrant.
    // No radius/position rounding or tessellation change.
    static const auto points=[] {
        std::array<std::array<std::array<float,2>,segments+1>,4> values{};
        const float starts[]={0.0f,kHalfPi,kPi,kPi+kHalfPi};
        for(unsigned q=0;q<4;++q)for(int i=0;i<=segments;++i) {
            const float angle=starts[q]+kHalfPi*i/segments;
            values[q][i]={std::cos(angle),std::sin(angle)};
        }
        return values;
    }();
    if (stereo::suppressed()) return;
    cx += stereo::shift();
    const unsigned q=start==0.0f?0:start==kHalfPi?1:start==kPi?2:3;
    for(int segment=0;segment<segments;++segment) {
        const auto& a=points[q][segment];const auto& b=points[q][segment+1];
        C2D_DrawTriangle(cx,cy,fill,cx+radius*a[0],cy+radius*a[1],fill,
                         cx+radius*b[0],cy+radius*b[1],fill,z);
    }
}

void ring(float cx, float cy, float radius, float thickness, u32 fill,
          float start, float sweep, float z) {
    platform::ScopedSlowTrace trace("geometry/ring");
    if (stereo::suppressed()) return;
    cx += stereo::shift();
    constexpr int segments = 16;
    const float inner = std::max(0.0f, radius - thickness);
    for (int segment = 0; segment < segments; ++segment) {
        const float a = start + sweep * segment / segments;
        const float b = start + sweep * (segment + 1) / segments;
        const float ax = std::cos(a), ay = std::sin(a);
        const float bx = std::cos(b), by = std::sin(b);
        C2D_DrawTriangle(cx + inner * ax, cy + inner * ay, fill,
                         cx + radius * ax, cy + radius * ay, fill,
                         cx + radius * bx, cy + radius * by, fill, z);
        C2D_DrawTriangle(cx + inner * ax, cy + inner * ay, fill,
                         cx + radius * bx, cy + radius * by, fill,
                         cx + inner * bx, cy + inner * by, fill, z);
    }
}

void triangle(float x1, float y1, float x2, float y2, float x3, float y3,
              u32 fill, float z) {
    if (stereo::suppressed()) return;
    const float sx = stereo::shift();
    C2D_DrawTriangle(x1 + sx, y1, fill, x2 + sx, y2, fill, x3 + sx, y3, fill, z);
}

}  // namespace

void set_light_theme(bool light) {
    if (!light) {
        color::top = C2D_Color32(34, 36, 42, 255);
        color::bottom = C2D_Color32(38, 40, 47, 255);
        color::panel = C2D_Color32(45, 48, 55, 255);
        color::panel_high = C2D_Color32(52, 56, 65, 255);
        color::border = C2D_Color32(63, 67, 77, 255);
        color::key = C2D_Color32(69, 73, 85, 255);
        color::ink = C2D_Color32(236, 235, 231, 255);
        color::muted = C2D_Color32(185, 187, 194, 255);
        color::dim = C2D_Color32(143, 146, 156, 255);
        color::faint = C2D_Color32(95, 98, 107, 255);
        color::blue_dark = C2D_Color32(26, 42, 54, 255);
        color::outgoing = C2D_Color32(31, 58, 82, 255);
        color::outgoing_meta = C2D_Color32(143, 196, 230, 255);
        color::check = C2D_Color32(111, 211, 255, 255);
        color::failed = C2D_Color32(58, 34, 34, 255);
        color::danger = C2D_Color32(240, 96, 90, 255);
        color::brand = C2D_Color32(214, 69, 53, 255);
        color::warning = C2D_Color32(224, 168, 58, 255);
        color::banner_ink = C2D_Color32(224, 196, 106, 255);
        color::banner = C2D_Color32(42, 38, 24, 255);
        color::online = C2D_Color32(63, 143, 94, 255);
        color::offline = C2D_Color32(176, 64, 58, 255);
        color::connecting = C2D_Color32(201, 162, 39, 255);
        color::overlay_soft = C2D_Color32(255, 255, 255, 13);
        color::overlay = C2D_Color32(255, 255, 255, 18);
        color::overlay_strong = C2D_Color32(255, 255, 255, 40);
        color::inset = C2D_Color32(38, 40, 47, 255);
        return;
    }
    color::top = C2D_Color32(243, 244, 247, 255);
    color::bottom = C2D_Color32(232, 234, 240, 255);
    color::panel = C2D_Color32(255, 255, 255, 255);
    color::panel_high = C2D_Color32(221, 227, 236, 255);
    color::border = C2D_Color32(196, 202, 212, 255);
    color::key = C2D_Color32(213, 218, 226, 255);
    color::ink = C2D_Color32(28, 29, 34, 255);
    color::muted = C2D_Color32(82, 88, 102, 255);
    color::dim = C2D_Color32(115, 123, 137, 255);
    color::faint = C2D_Color32(152, 160, 173, 255);
    color::blue_dark = C2D_Color32(219, 239, 252, 255);
    color::outgoing = C2D_Color32(215, 235, 250, 255);
    color::outgoing_meta = C2D_Color32(66, 102, 122, 255);
    color::check = C2D_Color32(20, 127, 179, 255);
    color::failed = C2D_Color32(244, 221, 221, 255);
    color::danger = C2D_Color32(199, 71, 66, 255);
    color::brand = C2D_Color32(176, 58, 46, 255);
    color::warning = C2D_Color32(162, 118, 24, 255);
    color::banner_ink = C2D_Color32(124, 101, 15, 255);
    color::banner = C2D_Color32(244, 237, 207, 255);
    color::online = C2D_Color32(52, 126, 80, 255);
    color::offline = C2D_Color32(167, 56, 52, 255);
    color::connecting = C2D_Color32(170, 133, 28, 255);
    // Light bubbles need a dark translucent wash: white-on-white is invisible.
    color::overlay_soft = C2D_Color32(20, 40, 80, 20);
    color::overlay = C2D_Color32(20, 40, 80, 30);
    color::overlay_strong = C2D_Color32(20, 40, 80, 60);
    color::inset = C2D_Color32(20, 40, 80, 24);
}

void set_text_size(std::uint32_t preference) {
    constexpr float scales[] = {0.92f, 1.0f, 1.12f};
    gTextScale = scales[std::min<std::uint32_t>(preference, 2)];
}

void begin_top() {
    const bool right = stereo::current_eye() == stereo::Eye::Right;
    const auto target = right ? TopRight : Top;
    C2D_TargetClear(target, color::top);
    Gui::ScreenDraw(target);
    stereo::begin_surface(true);
#ifdef __3DS__
    // The two panels are different widths, and surface_width() is what the
    // views now measure against. Elsewhere the platform has already declared
    // the real surface and must not be overwritten with a 3DS panel's size.
    set_surface_width(400.0f);
    set_surface_height(240.0f);
#endif
}

void clear_second_eye() { C2D_TargetClear(TopRight, color::top); }

void begin_bottom() {
    stereo::begin_surface(false);
    // One bottom screen per frame: the second eye pass redraws only the top.
    if (stereo::suppressed()) return;
    C2D_TargetClear(Bottom, color::bottom);
    Gui::ScreenDraw(Bottom);
#ifdef __3DS__
    set_surface_width(320.0f);
    set_surface_height(240.0f);
#endif
}

namespace {
// 240 is the 3DS screen height, and the value every layout constant in this
// file was written against. A platform with a taller surface overrides it per
// surface; nothing else changes.
float g_surface_height = 240.0f;
float g_surface_width = 400.0f;
}  // namespace

float surface_height() { return g_surface_height; }
void set_surface_height(float height) {
    g_surface_height = height > 0.0f ? height : 240.0f;
}

float surface_width() { return g_surface_width; }
void set_surface_width(float width) {
    g_surface_width = width > 0.0f ? width : 400.0f;
}

std::size_t visible_dialog_rows(bool show_banner) {
    const float top = metric::list_top + (show_banner ? 18.0f : 0.0f);
    // Leave the footer its bar, exactly as the fixed six-row layout did.
    const float usable = surface_height() - top - metric::footer_h;
    const auto fits =
        static_cast<std::size_t>(std::max(0.0f, usable) / metric::dialog_row);
    const std::size_t floor_rows =
        show_banner ? metric::dialog_rows - 1 : metric::dialog_rows;
    // Never fewer than the 3DS showed: a shorter surface is not a reason to
    // start hiding conversations.
    return std::max(floor_rows, fits);
}

void rect(float x, float y, float w, float h, u32 fill, float z) {
    if (stereo::suppressed()) return;
    C2D_DrawRectSolid(x + stereo::shift(), y, z, w, h, fill);
}

void rounded(float x, float y, float w, float h, float radius, u32 fill,
             float z) {
    platform::ScopedSlowTrace trace("geometry/rounded");
    radius = std::max(0.0f, std::min(radius, std::min(w, h) / 2.0f));
    if (radius < 0.75f) {
        rect(x, y, w, h, fill, z);
        return;
    }
    rect(x + radius, y, w - radius * 2.0f, h, fill, z);
    rect(x, y + radius, radius, h - radius * 2.0f, fill, z);
    rect(x + w - radius, y + radius, radius, h - radius * 2.0f, fill, z);
    corner(x + radius, y + radius, radius, kPi, fill, z);
    corner(x + w - radius, y + radius, radius, kPi + kHalfPi, fill, z);
    corner(x + w - radius, y + h - radius, radius, 0.0f, fill, z);
    corner(x + radius, y + h - radius, radius, kHalfPi, fill, z);
}

void bubble(float x, float y, float w, float h, float radius, bool tail_left,
            u32 fill, float z) {
    rounded(x, y, w, h, radius, fill, z);
    // Square off the corner that points at the sender.
    const float r = std::min(radius, std::min(w, h) / 2.0f);
    if (tail_left) {
        rect(x, y + h - r, r, r, fill, z);
    } else {
        rect(x + w - r, y + h - r, r, r, fill, z);
    }
}

void outlined(float x, float y, float w, float h, float radius, u32 outline,
              u32 fill, float thickness) {
    rounded(x, y, w, h, radius, outline);
    rounded(x + thickness, y + thickness, w - thickness * 2.0f,
            h - thickness * 2.0f, std::max(0.0f, radius - thickness), fill,
            0.41f);
}

void circle(float cx, float cy, float radius, u32 fill, float z) {
    if (stereo::suppressed()) return;
    cx += stereo::shift();
    constexpr int segments = 24;
    for (int segment = 0; segment < segments; ++segment) {
        const float a = 2.0f * kPi * segment / segments;
        const float b = 2.0f * kPi * (segment + 1) / segments;
        C2D_DrawTriangle(cx, cy, fill, cx + radius * std::cos(a),
                         cy + radius * std::sin(a), fill,
                         cx + radius * std::cos(b), cy + radius * std::sin(b),
                         fill, z);
    }
}

void stroke(float x1, float y1, float x2, float y2, float thickness, u32 fill,
            float z) {
    const float dx = x2 - x1;
    const float dy = y2 - y1;
    const float length = std::sqrt(dx * dx + dy * dy);
    if (length < 0.01f) return;
    const float nx = -dy / length * thickness / 2.0f;
    const float ny = dx / length * thickness / 2.0f;
    triangle(x1 + nx, y1 + ny, x2 + nx, y2 + ny, x2 - nx, y2 - ny, fill, z);
    triangle(x1 + nx, y1 + ny, x2 - nx, y2 - ny, x1 - nx, y1 - ny, fill, z);
}

void icon(Icon kind, float cx, float cy, float size, u32 fill,
          u32 background, float z) {
    const float s = size / 2.0f;
    const float t = std::max(1.0f, size / 7.0f);
    switch (kind) {
        case Icon::Check:
            stroke(cx - s, cy + s * 0.1f, cx - s * 0.3f, cy + s * 0.8f, t, fill, z);
            stroke(cx - s * 0.3f, cy + s * 0.8f, cx + s, cy - s * 0.7f, t, fill, z);
            break;
        case Icon::Clock:
            ring(cx, cy, s, t, fill, 0.0f, 2.0f * kPi, z);
            stroke(cx, cy - s * 0.55f, cx, cy, t, fill, z);
            stroke(cx, cy, cx + s * 0.45f, cy, t, fill, z);
            break;
        case Icon::Sending:
            ring(cx, cy, s, t, fill, -kHalfPi, kPi * 1.4f, z);
            break;
        case Icon::Up:
            stroke(cx, cy + s, cx, cy - s, t, fill, z);
            stroke(cx - s * 0.7f, cy - s * 0.2f, cx, cy - s, t, fill, z);
            stroke(cx + s * 0.7f, cy - s * 0.2f, cx, cy - s, t, fill, z);
            break;
        case Icon::Down:
            stroke(cx, cy - s, cx, cy + s, t, fill, z);
            stroke(cx - s * 0.7f, cy + s * 0.2f, cx, cy + s, t, fill, z);
            stroke(cx + s * 0.7f, cy + s * 0.2f, cx, cy + s, t, fill, z);
            break;
        case Icon::Cross:
            stroke(cx - s * 0.8f, cy - s * 0.8f, cx + s * 0.8f, cy + s * 0.8f, t, fill, z);
            stroke(cx - s * 0.8f, cy + s * 0.8f, cx + s * 0.8f, cy - s * 0.8f, t, fill, z);
            break;
        case Icon::Backspace: {
            // Left-pointing pentagon with a cross knocked out of it.
            const float left = cx - s * 1.2f;
            const float right = cx + s * 1.0f;
            const float top = cy - s * 0.7f;
            const float bottom = cy + s * 0.7f;
            const float notch = cx - s * 0.4f;
            rect(notch, top, right - notch, bottom - top, fill, z);
            triangle(left, cy, notch, top, notch, bottom, fill, z);
            const u32 hole = background == 0 ? color::keyboard : background;
            const float cxx = (notch + right) / 2.0f;
            stroke(cxx - s * 0.32f, cy - s * 0.32f, cxx + s * 0.32f, cy + s * 0.32f, t, hole, z + 0.01f);
            stroke(cxx - s * 0.32f, cy + s * 0.32f, cxx + s * 0.32f, cy - s * 0.32f, t, hole, z + 0.01f);
            break;
        }
        case Icon::Return:
            stroke(cx + s * 0.8f, cy - s * 0.8f, cx + s * 0.8f, cy + s * 0.2f, t, fill, z);
            stroke(cx + s * 0.8f, cy + s * 0.2f, cx - s * 0.7f, cy + s * 0.2f, t, fill, z);
            triangle(cx - s * 1.0f, cy + s * 0.2f, cx - s * 0.35f, cy - s * 0.35f,
                     cx - s * 0.35f, cy + s * 0.75f, fill, z);
            break;
        case Icon::Search:
            ring(cx - s * 0.2f, cy - s * 0.2f, s * 0.65f, t, fill, 0.0f, 2.0f * kPi, z);
            stroke(cx + s * 0.25f, cy + s * 0.25f, cx + s * 0.85f, cy + s * 0.85f, t + 0.5f, fill, z);
            break;
        case Icon::Send:
            triangle(cx - s * 0.8f, cy - s * 0.8f, cx + s * 0.9f, cy,
                     cx - s * 0.8f, cy + s * 0.8f, fill, z);
            triangle(cx - s * 0.8f, cy - s * 0.8f, cx - s * 0.3f, cy,
                     cx - s * 0.8f, cy + s * 0.8f,
                     background == 0 ? color::blue : background, z + 0.01f);
            break;
        case Icon::Bookmark: {
            const float w = s * 1.1f;
            rect(cx - w / 2.0f, cy - s, w, s * 2.0f, fill, z);
            triangle(cx - w / 2.0f, cy + s, cx + w / 2.0f, cy + s, cx, cy + s * 0.4f,
                     background == 0 ? color::blue : background, z + 0.01f);
            break;
        }
        case Icon::Pencil:
            stroke(cx - s * 0.7f, cy + s * 0.7f, cx + s * 0.5f, cy - s * 0.5f, t + 1.0f, fill, z);
            triangle(cx + s * 0.5f, cy - s * 0.5f, cx + s * 0.85f, cy - s * 0.85f,
                     cx + s * 0.85f, cy - s * 0.15f, fill, z);
            break;
        case Icon::Refresh:
            ring(cx, cy, s, t, fill, -kHalfPi * 0.6f, kPi * 1.5f, z);
            triangle(cx + s * 0.1f, cy - s * 1.35f, cx + s * 1.0f, cy - s * 0.9f,
                     cx + s * 0.1f, cy - s * 0.45f, fill, z);
            break;
        case Icon::Picture:
            outlined(cx - s, cy - s * 0.8f, s * 2.0f, s * 1.6f, 2, fill,
                     background == 0 ? color::border : background, 1.0f);
            triangle(cx - s * 0.7f, cy + s * 0.5f, cx - s * 0.1f, cy - s * 0.3f,
                     cx + s * 0.4f, cy + s * 0.5f, fill, z);
            circle(cx + s * 0.45f, cy - s * 0.35f, s * 0.18f, fill, z);
            break;
        case Icon::Play:
            triangle(cx - s * 0.55f, cy - s * 0.8f, cx + s * 0.8f, cy,
                     cx - s * 0.55f, cy + s * 0.8f, fill, z);
            break;
        case Icon::Pause:
            rect(cx - s * 0.65f, cy - s * 0.75f, s * 0.42f, s * 1.5f, fill,
                 z);
            rect(cx + s * 0.23f, cy - s * 0.75f, s * 0.42f, s * 1.5f, fill,
                 z);
            break;
        case Icon::Microphone:
            rounded(cx - s * 0.35f, cy - s * 0.9f, s * 0.7f, s * 1.2f,
                    s * 0.35f, fill, z);
            stroke(cx - s * 0.78f, cy + s * 0.05f, cx - s * 0.78f,
                   cy + s * 0.05f, t, fill, z);
            stroke(cx - s * 0.78f, cy + s * 0.05f, cx - s * 0.42f,
                   cy + s * 0.78f, t, fill, z);
            stroke(cx - s * 0.42f, cy + s * 0.78f, cx + s * 0.42f,
                   cy + s * 0.78f, t, fill, z);
            stroke(cx + s * 0.42f, cy + s * 0.78f, cx + s * 0.78f,
                   cy + s * 0.05f, t, fill, z);
            stroke(cx + s * 0.78f, cy + s * 0.05f, cx + s * 0.78f,
                   cy + s * 0.05f, t, fill, z);
            stroke(cx, cy + s * 0.78f, cx, cy + s * 1.05f, t, fill, z);
            break;
        case Icon::Sticker:
            outlined(cx - s, cy - s, s * 2.0f, s * 2.0f, 3, fill,
                     background == 0 ? color::border : background, 1.0f);
            stroke(cx + s * 0.15f, cy + s, cx + s, cy + s * 0.15f, t, fill,
                   z);
            break;
        case Icon::Archive:
            outlined(cx - s, cy - s * 0.65f, s * 2.0f, s * 1.35f,
                     s * 0.2f, fill,
                     background == 0 ? color::panel_high : background,
                     1.4f);
            stroke(cx - s * 0.75f, cy - s * 0.25f,
                   cx + s * 0.75f, cy - s * 0.25f, 1.4f, fill, z);
            stroke(cx, cy - s * 0.95f, cx, cy - s * 0.05f, 1.4f,
                   fill, z);
            stroke(cx - s * 0.35f, cy - s * 0.4f, cx, cy - s * 0.05f,
                   1.4f, fill, z);
            stroke(cx + s * 0.35f, cy - s * 0.4f, cx, cy - s * 0.05f,
                   1.4f, fill, z);
            break;
        case Icon::Pin:
            circle(cx, cy - s * 0.45f, s * 0.42f, fill, z);
            stroke(cx - s * 0.7f, cy - s * 0.05f,
                   cx + s * 0.7f, cy - s * 0.05f, t, fill, z);
            stroke(cx, cy - s * 0.05f, cx, cy + s * 0.72f, t, fill, z);
            triangle(cx - s * 0.22f, cy + s * 0.55f,
                     cx + s * 0.22f, cy + s * 0.55f,
                     cx, cy + s, fill, z);
            break;
        case Icon::File:
            outlined(cx - s * 0.75f, cy - s, s * 1.5f, s * 2.0f, 2, fill,
                     background == 0 ? color::border : background, 1.0f);
            stroke(cx + s * 0.15f, cy - s, cx + s * 0.15f, cy - s * 0.15f,
                   t, fill, z);
            stroke(cx + s * 0.15f, cy - s * 0.15f, cx + s * 0.75f,
                   cy - s * 0.15f, t, fill, z);
            break;
        case Icon::Lock:
            ring(cx, cy - s * 0.35f, s * 0.52f, t, fill, kPi,
                 2.0f * kPi, z);
            rounded(cx - s * 0.78f, cy - s * 0.08f, s * 1.56f,
                    s * 1.08f, s * 0.16f, fill, z);
            break;
    }
}

void line(float x, float y, float size, u32 ink_value,
          const std::string& text_in, float max_width, int flags) {
    // A draft or forwarded preview may contain line breaks; a single-line
    // slot must not paint its second line over the next row.
    std::string flattened;
    const bool multiline = text_in.find('\n') != std::string::npos ||
                           text_in.find('\r') != std::string::npos;
    if (multiline) {
        flattened = text_in;
        for (char& c : flattened)
            if (c == '\n' || c == '\r') c = ' ';
    }
    const std::string& text = multiline ? flattened : text_in;
    const float effective_size = effective_text_size(size);
    // Most visible lines fit. Avoid copying an unchanged std::string just to
    // return it from ellipsize; its width is retained by the font cache.
    if(max_width<=0.0f || measure_text(effective_size,text)<=max_width)
        draw_text(x,y,effective_size,ink_value,text,flags);
    else draw_text(x, y, effective_size, ink_value,
              ellipsize(kMeasure, text, effective_size, max_width), flags);
}

void centered(float x, float y, float size, u32 ink_value,
              const std::string& text, float max_width) {
    line(x, y, size, ink_value, text, max_width, C2D_AlignCenter);
}

float styled_text_width(float size, const std::string& text, std::uint16_t style) {
    return measure_styled_text(effective_text_size(size), text, style);
}
void styled_line(float x, float y, float size, u32 ink, const std::string& text,
                 float max_width, std::uint16_t style) {
    size = effective_text_size(size);
    if (measure_styled_text(size, text, style) <= max_width + 0.05f) {
        draw_styled_text(x, y, size, ink, text, style);
        return;
    }
    const TextMeasure measure{&style, [](void* ctx, float scale, const std::string& value) {
        return measure_styled_text(scale, value, *static_cast<std::uint16_t*>(ctx));
    }};
    draw_styled_text(x, y, size, ink, ellipsize(measure, text, size, max_width), style);
}

float text_width(float size, const std::string& text) {
    return measure_text(effective_text_size(size), text);
}

std::vector<std::string> wrap(const std::string& text, float size,
                              float max_width, std::size_t max_lines) {
    return wrap_lines(kMeasure, text, effective_text_size(size), max_width,
                      max_lines);
}

std::string first_character(const std::string& text) {
    return text.empty() ? "?" : text.substr(0, utf8_next(text, 0));
}

u32 author_color(std::size_t index) { return avatar_color(index); }

std::string initials(const std::string& title) {
    // First letter of the first two words, upper-cased for Latin and
    // Cyrillic; anything else is shown as is.
    std::string result;
    std::size_t offset = 0;
    int words = 0;
    while (offset < title.size() && words < 2) {
        while (offset < title.size() && title[offset] == ' ') ++offset;
        if (offset >= title.size()) break;
        const Utf8Codepoint decoded = utf8_decode(title, offset);
        std::uint32_t value = decoded.value;
        // "Алексей · Telegram" must not yield "A·": skip words that start
        // with ASCII punctuation, U+00B7 or general punctuation.
        const bool separator = (value < 0x80U && !std::isalnum(static_cast<int>(value))) ||
                               value == 0xB7U || (value >= 0x2000U && value <= 0x206FU);
        if (separator) {
            while (offset < title.size() && title[offset] != ' ') offset = utf8_next(title, offset);
            continue;
        }
        if (value >= 'a' && value <= 'z') value -= 32;
        else if (value >= 0x430U && value <= 0x44fU) value -= 0x20U;
        else if (value == 0x451U) value = 0x401U;
        append_utf8(result, value);
        ++words;
        while (offset < title.size() && title[offset] != ' ') {
            offset = utf8_next(title, offset);
        }
    }
    return result.empty() ? "?" : result;
}

std::size_t page_first(std::size_t selected, std::size_t total,
                       std::size_t visible) {
    if (total <= visible) {
        return 0;
    }
    const std::size_t preferred =
        selected >= visible - 1 ? selected - (visible - 1) : 0;
    return std::min(preferred, total - visible);
}

void avatar(float cx, float cy, float radius, std::size_t color_index,
            const std::string& label) {
    circle(cx, cy, radius, avatar_color(color_index));
    const float size = radius >= 20.0f ? type::hero
                       : radius >= 12.0f ? type::meta
                       : radius >= 10.0f ? type::tiny
                                         : type::micro;
    // Text scale s renders about 18*s px tall; centre its cap height.
    centered(cx, cy - 9.0f * size - 1.0f, size, color::white, label,
             radius * 1.7f);
}

void dialog_avatar(const AppModel& model,const Dialog& dialog,float cx,float cy,float radius) {
    if(dialog.photo.known&&draw_avatar_photo({model.account_id,dialog.id,dialog.photo.id},cx,cy,radius))return;
    avatar(cx,cy,radius,static_cast<std::size_t>(dialog.id),initials(dialog.title));
}

void avatar_saved(float cx, float cy, float radius) {
    circle(cx, cy, radius, avatar_color(0));
    icon(Icon::Bookmark, cx, cy, radius * 0.95f, color::white,
         avatar_color(0));
}

void status_pill(float right, float y, const AppModel& model) {
    const std::string label = connection_label(model);
    const float width = std::max(55.0f, text_width(type::meta, label) + 26.0f);
    rounded(right - width, y, width, 16, 8, color::panel);
    circle(right - width + 10, y + 8, 3, connection_color(model));
    line(right - width + 18, y + 2, type::meta, color::muted, label,
         width - 22);
}

float key_hint(float x, const char* button, const char* label) {
    // Hints are written left to right in priority order across a 320 px bar.
    // The old fixed 64 px cap cut a word ("D-pad Choos") while the bar was
    // still half empty, and the advance it returned counted the whole word,
    // so the next chip started past its own text. Measure the room that is
    // actually left: a hint either fits or it is not drawn at all, because a
    // key chip beside half a word tells the reader less than nothing. This
    // also keeps the bar intact at the "Large" text-size preference, which
    // scales every label under type::large.
    constexpr float kRight = 314.0f;  // 320 minus the margin the bar keeps
    constexpr float kGap = 4.0f;      // chip to its word
    constexpr float kPitch = 8.0f;    // word to the next chip
    const float chip_w = std::max(15.0f, text_width(type::tiny, button) + 6.0f);
    const float label_x = x + chip_w + kGap;
    const float label_w = text_width(type::meta, label);
    if (label_x + label_w > kRight + 0.5f) {
        hint_diagnostics::record(button, label);
        return x;
    }
    const float y = metric::footer_y + 4.0f;
    rounded(x, y, chip_w, 15, 8, color::ink);
    // Measured on a console frame: the ink of a capital or digit is 8 px at
    // type::meta and the baseline sits 12.1 px below the text top, so an
    // offset chosen against the line box leaves the glyph 3 px low - the font
    // reserves descender room that a single uppercase letter never uses.
    // Centre the INK: gaps of (15 - 7.1) / 2 put the text top at +0.2.
    centered(x + chip_w / 2.0f, y + 0.25f, type::tiny, color::top, button,
             chip_w - 2);
    line(label_x, y + 1.0f, type::meta, color::muted, label, label_w + 1.0f);
    return label_x + label_w + kPitch;
}

void footer() {
    rect(0, metric::footer_y, 320, metric::footer_h, color::top);
    // Four units of lightness separate the bar from the ground it sits on;
    // a hairline is what actually reads as an edge on the 3DS panel.
    rect(0, metric::footer_y, 320, 1, color::border);
}

void action_button(float x, float y, float w, float h, float radius, u32 fill,
                   u32 ink, const char* key, const std::string& label) {
    rounded(x, y, w, h, radius, fill);
    // The badge is the button's own ink at low alpha, not a fixed white wash:
    // white over the light theme's white panels would leave no badge at all.
    const u32 badge = C2D_Color32(static_cast<int>(ink & 0xFFU),
                                  static_cast<int>((ink >> 8) & 0xFFU),
                                  static_cast<int>((ink >> 16) & 0xFFU), 56);
    const float badge_w = std::max(16.0f, text_width(type::meta, key) + 10.0f);
    const float label_w = text_width(type::body, label);
    const float start = x + std::max(6.0f, (w - (badge_w + 6.0f + label_w)) / 2.0f);
    const float badge_y = y + (h - 16.0f) / 2.0f;
    rounded(start, badge_y, badge_w, 16, 8, badge);
    centered(start + badge_w / 2.0f, badge_y + 2.0f, type::meta, ink, key,
             badge_w - 2.0f);
    const float label_x = start + badge_w + 6.0f;
    line(label_x, y + (h - 14.0f) / 2.0f, type::body, ink, label,
         std::max(0.0f, x + w - 6.0f - label_x));
}

void focus_rail(float x, float y, float h) {
    rounded(x, y, 3, h, 1.5f, color::blue, 0.55f);
}

void dim_top() {
    rect(0, 0, 400, 240, C2D_Color32(0, 0, 0, 128), 0.9f);
}

bool is_boot_surface(const AppModel& model) {
    // An authenticated list can be empty after filtering. Keep navigation
    // visible instead of replacing it with the first-run splash screen.
    return model.account_id == 0 && model.dialogs.empty() &&
           !model.chat_open && !model.archive_open;
}

bool can_retry_connection(const AppModel& model) {
    return !model.connected &&
           (model.phase == AppPhase::NetworkUnavailable ||
            model.phase == AppPhase::Error);
}

std::string boot_line(const AppModel& model) {
    switch (model.phase) {
        case AppPhase::Starting: return "Opening your chats...";
        case AppPhase::SessionUnavailable: return "Connect your Telegram account";
        case AppPhase::SessionRevoked: return "Sign in again";
        case AppPhase::NetworkUnavailable: return "No Wi-Fi connection";
        case AppPhase::Connecting:
        case AppPhase::Connected: return "Connecting...";
        case AppPhase::SyncingDialogs: return "Syncing...";
        case AppPhase::Ready: return "Ready";
        case AppPhase::AuthConnecting: return "Signing you in...";
        case AppPhase::AuthQrConfig: return "Preparing sign-in...";
        case AppPhase::AuthQrLoading: return "Creating sign-in code...";
        case AppPhase::AuthQr: return "Scan the QR code";
        case AppPhase::AuthQrExpired: return "Code expired";
        case AppPhase::AuthQrImporting: return "Finishing sign-in...";
        case AppPhase::AuthPhone: return "Enter phone number";
        case AppPhase::AuthSendingCode: return "Sending your code...";
        case AppPhase::AuthCode: return "Enter Telegram code";
        case AppPhase::AuthPasswordLoading: return "Finishing sign-in...";
        case AppPhase::AuthPassword: return "Enter two-step password";
        case AppPhase::AuthSigningIn: return "Checking your details...";
        case AppPhase::Error: return "Could not reach Telegram";
    }
    return app::kBrand;
}


void waiting_dots(float cx, float y, u32 tint) {
    constexpr int kCount = 3;
    constexpr float kGap = 11.0f;
    constexpr std::int64_t kPeriodUs = 1100000;
    // The frame instant comes from the stereo layer, which hands both eyes the
    // same value, so the dots do not shimmer between them in 3D.
    const std::int64_t now = stereo::frame_time();
    const std::int64_t wrapped = ((now % kPeriodUs) + kPeriodUs) % kPeriodUs;
    const float phase = static_cast<float>(wrapped) / kPeriodUs;
    const float left = cx - kGap * (kCount - 1) * 0.5f;
    for (int i = 0; i < kCount; ++i) {
        float local = phase - static_cast<float>(i) / (kCount + 1);
        local -= std::floor(local);
        const float lift = local < 0.5f ? 1.0f - local * 2.0f : 0.0f;
        circle(left + kGap * i, y, 2.0f + lift * 1.6f,
               lift > 0.35f ? tint : color::faint);
    }
}


void badge(float x, float y, float w, float h, float radius, u32 fill,
           u32 ink_value, const std::string& text) {
    rounded(x, y, w, h, radius, fill, 0.6f);
    C2D_Flush();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    // Ink-centred: a capital or digit is ~8 px tall at type::meta while the
    // baseline sits 12.1 px below the text top, so centring the line box
    // leaves the glyph sitting low.
    centered(x + w * 0.5f, y + (h - 16.0f) * 0.5f, type::meta, ink_value, text,
             w - 4.0f);
    C2D_Flush();
    C2D_Prepare();
}

const std::vector<std::string>& dropped_hints() { return hint_diagnostics::entries(); }
void clear_dropped_hints() { hint_diagnostics::clear(); }

}  // namespace tg3ds::ui::render
