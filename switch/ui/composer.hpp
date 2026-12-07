// Sporegram — the on-screen composer.
//
// This exists instead of the console's own keyboard for one reason: `swkbd`
// returns a **string**, and a Telegram message is text *plus entities*. Bold,
// italic, monospace, a spoiler and a premium emoji are all `DraftEntity`
// records with UTF-16 offsets into the text — none of them is a character, and
// no system keyboard can hand them back. So formatting a word or inserting a
// custom emoji is impossible through `swkbd` in principle, not merely awkward.
//
// Almost none of the work is here. `tg3ds::ui::DraftEditor` already is the
// engine: four key rows and a control row, four layouts, a focus cursor, a text
// cursor, a selection, `apply_format`, `insert_custom_emoji`, an emoji picker
// with nine categories, and a `snapshot()` that carries the entities out. It
// was written for the 3DS and is neutral. What was missing on this platform was
// the drawing and the buttons, which is what this file is.
//
// `swkbd` is still the right tool for the cloud password: that really is a
// plain string, and the system keyboard brings prediction and every layout the
// console has.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "tg3ds/ui/draft_editor.hpp"

namespace sporegram::ui {

class Composer {
   public:
    // What the pad press amounted to. The shell turns Send into a Compose
    // action and takes the text and entities from here.
    // `Stickers` asks the shell for the picker: stickers and premium emoji
    // live in the application layer's lists, not in the keyboard engine.
    enum class Result { None, Send, Close, Stickers, PremiumEmoji };

    bool open() const { return open_; }
    // `reply_to` is zero for an ordinary message. The text is kept between
    // openings, which is what the mockups mean by the draft saving itself.
    void begin(std::int32_t reply_to);
    // Opens on an existing message's text and formatting, for editing it.
    // `swkbd` cannot do this job: an edit carries entities, and the system
    // keyboard hands back characters — every bold word and every premium emoji
    // would be flattened by the act of correcting a typo.
    void begin_edit(const std::string& text,
                    const std::vector<tg3ds::ui::DraftEntity>& entities);
    void close();
    // Empties the draft. Closing does **not** — a send that the controller
    // refuses has to leave the text where it was, to be retried or edited —
    // so this is called only once a send is known to have been accepted.
    void clear_draft();

    Result handle_input(std::uint64_t down);
    // Drawn over the bottom of the screen, above the hint bar.
    void draw() const;

    const std::string& text() const { return editor_.text(); }
    const std::vector<tg3ds::ui::DraftEntity>& entities() const {
        return editor_.entities();
    }
    std::int32_t reply_to() const { return reply_to_; }
    bool formatting() const { return format_open_; }
    bool emoji_sheet() const { return emoji_open_; }

    // The sticker and premium-emoji grids live in the shell — they are model
    // data, not keyboard data — but they are drawn **in this panel**, in the
    // same place and at the same size as the emoji sheet. Otherwise one is a
    // bottom sheet and the other a separate window, which is the same feature
    // wearing two shapes.
    // Erase, for the sheets the shell draws in this panel: the draft is still
    // there under them, and X means the same thing on every screen.
    void backspace();

    // Touch. The shell registers the rectangles this class draws and calls
    // back with what was hit, so the panel has no layout of its own to keep
    // in step.
    // A tap is a press of A on that cell, and answers the same thing a press
    // of A answers — the shell has to act on it, or the keys that mean
    // something to the shell are dead under a finger.
    Result touch_key(std::size_t row, std::size_t column);
    Result touch_emoji(std::size_t cell);
    // Where the keys and the emoji cells are, for that registration. Called
    // while drawing, with the same numbers drawing used.
    void set_hit_sink(std::function<void(float, float, float, float,
                                         std::size_t)> keys,
                      std::function<void(float, float, float, float,
                                         std::size_t)> cells);
    // The panel's first tab: the emoji grid this class draws itself.
    void open_emoji();
    // `tab` is the strip index the shell is showing: 2 stickers, 3 premium.
    void show_sheet(bool shown, int tab);
    bool sheet() const { return sheet_open_; }
    // Where the shell may draw: the grid area under the draft line.
    float sheet_top() const;
    float sheet_height() const;
    // Whether a range is selected — the hint bar says different things with
    // and without one, because formatting needs a selection to apply to.
    bool has_selection() const;

    // Inserts a premium emoji at the cursor, as an entity: `alt` has to be the
    // exact ordinary emoji the document declares, or Telegram silently drops
    // the entity and only the alt text arrives.
    bool insert_custom_emoji(const std::string& alt, std::int64_t document_id);

    // The panel's height in design units. The emoji sheet is taller than the
    // keyboard — a grid of 1914 glyphs is worth the room, and three visible
    // rows would make scrolling the whole experience.
    float height() const;

   private:
    // Row movement that lands on the key **below**, not on the same column
    // index — rows differ in width, and the engine's own step keeps the
    // index.
    void step_row(int delta);

    // ── The emoji sheet ─────────────────────────────────────────────────────
    // One scrolling grid over all nine categories with their names in place,
    // rather than the engine's paged view: that paging exists because a 3DS
    // screen holds thirty glyphs, and this one holds a hundred.
    struct EmojiRow {
        // A heading row carries the category and no cells.
        bool heading = false;
        std::size_t category = 0;
        std::vector<const char*> cells;
    };
    void rebuild_emoji_rows(std::size_t columns) const;
    std::size_t emoji_columns() const;
    void step_emoji_row(int delta) const;
    void jump_emoji_category(int delta) const;
    void draw_emoji_sheet(float top, float height) const;
    Result handle_emoji_input(std::uint64_t down);

    bool emoji_open_ = false;
    bool sheet_open_ = false;
    mutable std::vector<EmojiRow> emoji_rows_;
    mutable std::size_t emoji_built_columns_ = 0;
    mutable std::size_t emoji_row_ = 0;
    mutable std::size_t emoji_col_ = 0;
    mutable std::size_t emoji_top_ = 0;
    void draw_format_menu(float x, float y) const;
    void draw_panel_tabs(float y) const;
    // Which cell of frame 03b's strip is lit: 0 letters, 1 emoji,
    // 2 stickers, 3 premium.
    int panel_tab_ = 0;

    // Handed the rectangles as they are drawn; empty when nobody is watching.
    std::function<void(float, float, float, float, std::size_t)> key_sink_;
    std::function<void(float, float, float, float, std::size_t)> cell_sink_;

    tg3ds::ui::DraftEditor editor_;
    bool open_ = false;
    bool format_open_ = false;
    std::size_t format_cursor_ = 0;
    std::int32_t reply_to_ = 0;
};

}  // namespace sporegram::ui
