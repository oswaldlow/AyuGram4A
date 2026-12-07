#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <3ds.h>

#include "tg3ds/model.hpp"
#include "tg3ds/ui/stereo.hpp"

namespace tg3ds::ui::render {

// Palette from the v2 design (docs/design/claude-v2): dark warm-neutral
// surfaces, Telegram blue as the only accent.
namespace color {
extern u32 top;            // top screen ground, footers
extern u32 bottom;         // bottom screen ground, chat header bar
extern u32 panel;          // cards, pills
extern u32 panel_high;     // selected rows, search field, keys
extern u32 border;         // placeholder icon boxes
extern u32 key;            // space bar, clear button
extern u32 ink;            // primary text, key chips
extern u32 muted;          // labels, "You:" prefix, hint labels
extern u32 dim;            // previews, timestamps
extern u32 faint;          // section labels, edge rows
extern u32 blue;
extern u32 blue_dark;      // unread pill ground
extern u32 outgoing;       // outgoing bubble
extern u32 outgoing_meta;  // timestamp inside an outgoing bubble
extern u32 check;          // delivered mark
extern u32 failed;         // failed bubble
extern u32 danger;
extern u32 warning;        // pending marks
extern u32 banner_ink;     // offline banner text
extern u32 banner;         // offline banner ground
extern u32 online;
extern u32 offline;
extern u32 connecting;
extern u32 white;
extern u32 brand;          // AAhead wordmark red
extern u32 overlay_soft;   // media/attachment cards inside bubbles
extern u32 overlay;        // reply quotes, reaction chips inside bubbles
extern u32 overlay_strong; // own reaction chip inside an outgoing bubble
extern u32 inset;          // quote ground inside an incoming bubble
extern u32 keyboard;       // system-keyboard look: ground
extern u32 keyboard_key;   // system-keyboard look: key
extern u32 keyboard_ink;
}  // namespace color

// Three dots with a travelling pulse, for any state the user has to wait
// through. A waiting screen that never changes is indistinguishable from a
// frozen one, and almost nothing here is instant: the key exchange, the QR
// poll after a scan, a dialog sync, a search.
void waiting_dots(float cx, float y, u32 tint);

// Hints that did not fit their bar and were therefore not drawn. key_hint
// drops silently by design - half a word beside a key tells the reader less
// than nothing - but a silent drop is invisible loss, so every one is
// recorded here and shown on the debug screen (hold L+R). An empty list is
// the only acceptable state before a release.
// A filled pill with a label inside it. Font runs occupy a fixed depth, so a
// shape drawn afterwards at the default depth is rejected by the depth test
// wherever an earlier glyph quad already claimed those pixels - which is how
// the unread badges ended up with the timestamp above them eating notches out
// of their top edge, one per gap between its letters. Draw the pill raised
// above the text depth and paint the label with the test off, the same dance
// the "New messages" pill already does by hand.
void badge(float x, float y, float w, float h, float radius, u32 fill,
           u32 ink, const std::string& text);

const std::vector<std::string>& dropped_hints();
void clear_dropped_hints();

// Existing shell sizes stay stable. Reply quotes use a dedicated font raster
// at their final size instead of shrinking the general content face.
namespace type {
constexpr float logo = 1.33f;
constexpr float hero = 1.0f;
constexpr float large = 0.83f;
constexpr float title = 0.72f;
constexpr float body = 0.67f;
constexpr float secondary = 0.61f;
constexpr float meta = 0.56f;
constexpr float tiny = 0.5f;
constexpr float micro = 0.44f;
constexpr float quote = 11.0f / 18.0f;
}  // namespace type

// Height of the surface currently being drawn into, in layout units.
//
// On a 3DS this is always 240: both screens are that tall and nothing can
// change it, which is why every metric below could be a constant. A Switch pane
// is far taller, and a list that still drew six rows would leave most of it
// empty. Views that can show more when given more ask here instead of assuming.
//
// Set by the platform before each surface; defaults to 240, so the 3DS build
// behaves exactly as before.
float surface_height();
void set_surface_height(float height);

// Width of the surface being drawn into, in layout units. 400 on a 3DS top
// screen, 320 on its touch screen — which is why the views are full of 384s and
// 388s, those being "the width, less a margin". A Switch pane is a different
// width again, and a different one in each pane, so anything spanning the
// surface asks rather than assumes.
float surface_width();
void set_surface_width(float width);

namespace metric {
constexpr float list_top = 20.0f;
constexpr float dialog_row = 34.0f;
// The 3DS row count. Use visible_dialog_rows() instead of this constant when
// deciding how many rows to draw — it is the same six on a 3DS.
constexpr std::size_t dialog_rows = 6;
constexpr float chat_header = 25.0f;
constexpr float footer_y = 218.0f;
constexpr float footer_h = 22.0f;
// Five 32-px rows from 26 put the last pill at 154..184 under a compose bar
// that starts at 180; the bar painted over its own bottom edge. 22 lands the
// last row exactly on the bar.
constexpr float switcher_top = 22.0f;
constexpr float switcher_row = 32.0f;
constexpr std::size_t switcher_rows = 5;
constexpr float compose_bar_y = 180.0f;
constexpr float compose_bar_h = 34.0f;
constexpr float bubble_line = 16.0f;
constexpr float bubble_max_width = 290.0f;
}  // namespace metric

enum class Icon {
    Check,
    Clock,
    Sending,
    Up,
    Down,
    Cross,
    Backspace,
    Return,
    Search,
    Send,
    Bookmark,
    Pencil,
    Refresh,
    Picture,
    Play,
    Pause,
    Microphone,
    Sticker,
    Archive,
    Pin,
    File,
    Lock,
};

void set_light_theme(bool light);
void set_text_size(std::uint32_t preference);

void begin_top();
void begin_bottom();
// Clears the second eye's target before its pass, so a screen that never
// draws a top surface cannot leave the previous frame standing in one eye.
void clear_second_eye();
// Stereoscopic depth for the top screen; see tg3ds/ui/stereo.hpp.
namespace depth = stereo::depth;
using stereo::ScopedLayer;
using stereo::ScopedLift;
void rect(float x, float y, float w, float h, u32 fill, float z = 0.40f);
void rounded(float x, float y, float w, float h, float radius, u32 fill,
             float z = 0.40f);
// Chat bubble with one sharp corner: `tail_left` for incoming, otherwise the
// sharp corner sits bottom-right.
void bubble(float x, float y, float w, float h, float radius, bool tail_left,
            u32 fill, float z = 0.40f);
void outlined(float x, float y, float w, float h, float radius, u32 outline,
              u32 fill, float thickness = 1.0f);
void circle(float cx, float cy, float radius, u32 fill, float z = 0.40f);
void stroke(float x1, float y1, float x2, float y2, float thickness, u32 fill,
            float z = 0.45f);
void icon(Icon kind, float cx, float cy, float size, u32 fill,
          u32 background = 0, float z = 0.45f);

void line(float x, float y, float size, u32 ink, const std::string& text,
          float max_width, int flags = 0);
void centered(float x, float y, float size, u32 ink,
              const std::string& text, float max_width);
float text_width(float size, const std::string& text);
float styled_text_width(float size, const std::string& text, std::uint16_t style);
void styled_line(float x, float y, float size, u32 ink, const std::string& text,
                 float max_width, std::uint16_t style);
std::vector<std::string> wrap(const std::string& text, float size,
                              float max_width, std::size_t max_lines);

// Dialog rows that fit the current surface, never fewer than the 3DS's six.
// `show_banner` costs one row, as it always has.
std::size_t visible_dialog_rows(bool show_banner);

std::string first_character(const std::string& text);
std::string initials(const std::string& title);
// Per-sender ink for group author names, from the avatar palette.
u32 author_color(std::size_t index);
std::size_t page_first(std::size_t selected, std::size_t total,
                       std::size_t visible);
void avatar(float cx, float cy, float radius, std::size_t color_index,
            const std::string& label);
void avatar_saved(float cx, float cy, float radius);
void dialog_avatar(const AppModel& model,const Dialog& dialog,float cx,float cy,float radius);
void status_pill(float right, float y, const AppModel& model);
// Footer key hint; returns the x where the next hint may start. A hint that
// would not fit the bar whole is not drawn and returns `x` unchanged.
float key_hint(float x, const char* button, const char* label);
void footer();
// A button that also names the key that presses it, for the screens whose
// actions are drawn as buttons rather than listed in the footer. One badge
// shape everywhere, so a key never appears typed into a label ("A  Download")
// on one screen and set in a badge on the next.
void action_button(float x, float y, float w, float h, float radius, u32 fill,
                   u32 ink, const char* key, const std::string& label);
void focus_rail(float x, float y, float h);
void dim_top();

bool is_boot_surface(const AppModel& model);
bool can_retry_connection(const AppModel& model);
std::string boot_line(const AppModel& model);

}  // namespace tg3ds::ui::render
