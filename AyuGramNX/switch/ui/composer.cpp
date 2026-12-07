// Sporegram — the on-screen composer.

#include "composer.hpp"

#include "strings.hpp"

#include <switch.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "draw.hpp"
#include "theme.hpp"
#include "tg3ds/ui/emoji_categories.hpp"

namespace sporegram::ui {
namespace {

namespace d = sporegram::draw;
namespace t = sporegram::theme;

using tg3ds::MessageEntityKind;
using tg3ds::ui::DraftEditor;

constexpr float kKeyHeight = 38.0f;
constexpr float kKeyGap = 4.0f;
constexpr float kDraftRow = 46.0f;
constexpr float kPanelPad = 8.0f;
// AyuGram NX: the input method's candidate bar, between the draft and keys.
constexpr float kCandidateRow = 36.0f;

// The emoji sheet: a dense grid, and tall enough that scrolling is occasional
// rather than constant.
constexpr float kEmojiCell = 58.0f;
constexpr float kEmojiHeadingRow = 30.0f;
constexpr float kEmojiSheetHeight = 372.0f;

// Frame 03b's tab strip, above the grid. GIF is dropped — there is no GIF
// anywhere in this client — and premium emoji take that slot, being the one
// thing the deck's panel lacks and the account actually has.
constexpr float kTabStrip = 32.0f;
constexpr std::size_t kPanelTabCount = 4;

// Resolved when drawn, never in a table: `tr()` in a namespace-scope
// initialiser runs once during static initialisation, before the stored
// preference has been read, and freezes the string in whatever language was
// current then — which is always Russian.
const char* panel_tab_label(std::size_t index) {
    switch (index) {
        case 0: return tr("Буквы", "Letters");
        case 1: return tr("Эмодзи", "Emoji");
        case 2: return tr("Стикеры", "Stickers");
        default: return tr("Премиум", "Premium");
    }
}

// The categories come from the generated table with English names. These are
// the same nine, in the same order, in the language the interface speaks.
constexpr std::size_t kCategoryCount = 9;
const char* category_name(std::size_t index) {
    switch (index) {
        case 0: return tr("Улыбки", "Smileys");
        case 1: return tr("Люди", "People");
        case 2: return tr("Природа", "Nature");
        case 3: return tr("Еда", "Food");
        case 4: return tr("Путешествия", "Travel");
        case 5: return tr("Занятия", "Activities");
        case 6: return tr("Предметы", "Objects");
        case 7: return tr("Символы", "Symbols");
        default: return tr("Флаги", "Flags");
    }
}

// Rows the focus can reach: the four key rows plus the control row. The emoji
// category strip is a separate virtual row in the engine, reached by ZL and ZR
// rather than by the d-pad, so it is not one of these.
constexpr std::size_t kRows = DraftEditor::kTextRows + 1;

// What each formatting entry does. Only kinds the editor and Telegram both
// accept on a plain selection: `simple_entity_style` in text_entity.hpp lets
// these five nest freely, and Code stands alone because `entity_mono` forbids
// it overlapping anything.
struct Format {
    const char* ru;
    const char* en;
    MessageEntityKind kind;
};
constexpr Format kFormats[] = {
    {"Жирный", "Bold", MessageEntityKind::Bold},
    {"Курсив", "Italic", MessageEntityKind::Italic},
    {"Подчёркнутый", "Underline", MessageEntityKind::Underline},
    {"Зачёркнутый", "Strikethrough", MessageEntityKind::Strike},
    {"Спойлер", "Spoiler", MessageEntityKind::Spoiler},
    {"Моно", "Monospace", MessageEntityKind::Code},
};
// Both strings stored, the choice made when the row is drawn: a `tr()` inside
// the table would be evaluated once, during static initialisation.
const char* format_label(std::size_t index) {
    return tr(kFormats[index].ru, kFormats[index].en);
}
constexpr std::size_t kFormatCount = sizeof(kFormats) / sizeof(kFormats[0]);
// One past the list: "remove formatting", which is `clear_format()`.
constexpr std::size_t kFormatEntries = kFormatCount + 1;

// Byte offset of a character index, walking UTF-8 code points exactly as the
// editor's own `utf8_next` does. Needed because the editor reports the cursor
// and the selection in characters while measuring text needs bytes.
std::size_t byte_offset(const std::string& text, std::size_t characters) {
    std::size_t offset = 0;
    for (std::size_t i = 0; i < characters && offset < text.size(); ++i) {
        ++offset;
        while (offset < text.size() &&
               (static_cast<unsigned char>(text[offset]) & 0xC0U) == 0x80U) {
            ++offset;
        }
    }
    return offset;
}

// One stretch of the draft that shares a style. Entities carry **UTF-16**
// offsets while the text is UTF-8 and the editor counts characters, so the walk
// tracks all three coordinate systems at once — mixing them up is how a bold
// range ends up covering the wrong word.
struct Run {
    std::string text;
    std::size_t first_char = 0;
    std::size_t chars = 0;
    d::Face face = d::Face::Regular;
    t::Color colour = t::kText;
    bool underline = false;
    bool strike = false;
    bool spoiler = false;
};

std::size_t next_code_point(const std::string& text, std::size_t offset) {
    if (offset >= text.size()) return text.size();
    ++offset;
    while (offset < text.size() &&
           (static_cast<unsigned char>(text[offset]) & 0xC0U) == 0x80U) {
        ++offset;
    }
    return offset;
}

// A style mask per character, coalesced into runs.
std::vector<Run> draft_runs(const DraftEditor& editor) {
    const std::string& text = editor.text();
    const std::size_t characters = editor.character_count();
    std::vector<Run> runs;
    std::size_t byte = 0;
    std::uint32_t previous = 0xFFFFFFFFU;

    for (std::size_t i = 0; i < characters && byte < text.size(); ++i) {
        const std::int32_t position = editor.utf16_position(i);
        std::uint32_t mask = 0;
        for (const tg3ds::ui::DraftEntity& entity : editor.entities()) {
            if (position < entity.offset ||
                position >= entity.offset + entity.length) {
                continue;
            }
            switch (entity.kind) {
                case MessageEntityKind::Bold: mask |= 1U; break;
                case MessageEntityKind::Italic: mask |= 2U; break;
                case MessageEntityKind::Underline: mask |= 4U; break;
                case MessageEntityKind::Strike: mask |= 8U; break;
                case MessageEntityKind::Spoiler: mask |= 16U; break;
                case MessageEntityKind::Code:
                case MessageEntityKind::Pre: mask |= 32U; break;
                case MessageEntityKind::CustomEmoji: mask |= 64U; break;
                default: break;
            }
        }

        if (mask != previous) {
            Run run;
            run.first_char = i;
            run.face = (mask & 32U) ? d::Face::Mono
                                    : ((mask & 1U) ? d::Face::Bold
                                                   : ((mask & 2U)
                                                          ? d::Face::Italic
                                                          : d::Face::Regular));
            // A premium emoji shows its alt text here, tinted so it reads as
            // the entity it is rather than as an ordinary emoji.
            run.colour = (mask & 64U) ? t::kMauve : t::kText;
            run.underline = (mask & 4U) != 0;
            run.strike = (mask & 8U) != 0;
            run.spoiler = (mask & 16U) != 0;
            runs.push_back(std::move(run));
            previous = mask;
        }

        const std::size_t next = next_code_point(text, byte);
        runs.back().text.append(text, byte, next - byte);
        ++runs.back().chars;
        byte = next;
    }
    return runs;
}

// How many keys a row actually has. `row_length` answers only for the four
// character rows; the control row's width is the engine's own constant.
std::size_t row_columns(const DraftEditor& editor, std::size_t row) {
    return row < DraftEditor::kTextRows ? editor.row_length(row)
                                        : DraftEditor::kControlKeys;
}

// The bottom strip, cell for cell out of frame 03: a case cell marked with the
// L it also answers to, the layout, a wide space marked Y, the panel, and erase
// marked X. Three of the five repeat a button **on purpose** — the deck draws
// the badge inside the cell so the binding is learnt from the keyboard instead
// of from the hint bar — and each cell still works under A, which costs nothing
// and catches a user who reaches for the wrong one.
//
// The deck's own widths: 182 182 540 182 182 at 1920, so the space cell is
// three cells wide and the rest are equal.
struct ControlCell {
    const char* badge;   // empty when the cell is only a key
    std::string label;
    float weight;
};

// The deck labels this cell "RU / EN" because its keyboard carries a permanent
// digit row. Ours does not — digits are the engine's third layout — so the cell
// cycles all three and says which one is up.
const char* layout_label(tg3ds::ui::KeyboardLayout layout) {
    switch (layout) {
        case tg3ds::ui::KeyboardLayout::Cyrillic: return "RU";
        case tg3ds::ui::KeyboardLayout::Latin: return "EN";
        default: return "?12";
    }
}

// The deck's button badge: a circle with the letter in it, outlined rather
// than filled, exactly as every hint in the deck draws one.
void draw_badge(float x, float y, float side, const char* letter,
                t::Color ink) {
    d::rounded(x, y, side, side, side / 2.0f, ink);
    d::rounded(x + 1.5f, y + 1.5f, side - 3.0f, side - 3.0f,
               (side - 3.0f) / 2.0f, t::kSurface1);
    const float size = t::type::kMeta;
    d::text(x + (side - d::measure(size, letter)) / 2.0f,
            y + (side - size) / 2.0f - 1.0f, size, ink, letter);
}

std::array<ControlCell, DraftEditor::kControlKeys> control_cells(
    const DraftEditor& editor, const char* language) {
    return {{
        {"", std::string{editor.case_label()}, 1.0f},
        {"", std::string{language}, 1.0f},
        {"Y", tr("Пробел", "Space"), 3.0f},
        {"", "☺", 1.0f},
        // The deck draws "⌫" here. U+232B is in neither NotoSans nor the
        // console's shared fonts, and it is not an emoji either, so it came
        // out as a tofu box — the word says the same thing and renders.
        {"X", tr("Стереть", "Erase"), 1.0f},
    }};
}

// There is no setter for the layout, only a cycle — so this walks it. Four
// steps at most, because there are four layouts.
void set_layout(DraftEditor& editor, tg3ds::ui::KeyboardLayout wanted) {
    for (int step = 0; step < 4 && editor.layout() != wanted; ++step) {
        editor.cycle_layout();
    }
}

}  // namespace

float Composer::height() const {
    if (emoji_open_ || sheet_open_) {
        return kPanelPad * 2.0f + kDraftRow + kTabStrip + kEmojiSheetHeight;
    }
    return kPanelPad * 2.0f + kDraftRow +
           (ime_bar_visible() ? kCandidateRow : 0.0f) +
           static_cast<float>(kRows) * (kKeyHeight + kKeyGap);
}

// ── AyuGram NX: input languages ─────────────────────────────────────────────

bool Composer::ime_active() const {
    return !masked_ && ime_.mode() != ime::Mode::Direct &&
           editor_.layout() == tg3ds::ui::KeyboardLayout::Latin;
}

bool Composer::ime_bar_visible() const {
    return ime_active() && !emoji_open_ && !sheet_open_;
}

const char* Composer::language_label() const {
    if (editor_.layout() == tg3ds::ui::KeyboardLayout::Latin && !masked_) {
        return ime::mode_label(ime_.mode());
    }
    return layout_label(editor_.layout());
}

void Composer::cycle_input_language() {
    using Layout = tg3ds::ui::KeyboardLayout;
    // Whatever is half-typed goes into the draft as typed before the
    // language changes under it.
    if (ime_.composing()) ime_commit(ime_.commit_raw());
    const Layout layout = editor_.layout();
    const ime::Mode mode = ime_.mode();
    if (masked_) {
        // A password is Latin, Cyrillic or symbols — never converted text.
        set_layout(editor_, layout == Layout::Latin      ? Layout::Cyrillic
                            : layout == Layout::Cyrillic ? Layout::Symbols
                                                         : Layout::Latin);
        ime_.set_mode(ime::Mode::Direct);
        return;
    }
    if (layout == Layout::Latin && mode == ime::Mode::Direct) {
        ime_.set_mode(ime::Mode::Pinyin);
    } else if (layout == Layout::Latin && mode == ime::Mode::Pinyin) {
        ime_.set_mode(ime::Mode::Japanese);
    } else if (layout == Layout::Latin) {
        ime_.set_mode(ime::Mode::Direct);
        set_layout(editor_, Layout::Cyrillic);
    } else if (layout == Layout::Cyrillic) {
        set_layout(editor_, Layout::Symbols);
    } else {
        set_layout(editor_, Layout::Latin);
        ime_.set_mode(ime::Mode::Direct);
    }
}

void Composer::set_masked(bool masked) {
    masked_ = masked;
    if (masked_) {
        ime_.cancel();
        ime_.set_mode(ime::Mode::Direct);
    }
}

void Composer::ime_commit(const std::string& text) {
    if (!text.empty()) (void)editor_.insert(text);
}

bool Composer::ime_take_focused_key() {
    if (!ime_active() || editor_.focus_row() >= DraftEditor::kTextRows) {
        return false;
    }
    const char* label =
        editor_.key_label(editor_.focus_row(), editor_.focus_column());
    if (label == nullptr || label[0] == '\0') return false;
    std::string commit;
    if (ime_.feed(label, commit)) {
        ime_commit(commit);
        return true;
    }
    // Not for the input method (an upper-case letter, a Turkish letter on
    // the fourth row): finish the composition, then type the key itself.
    if (ime_.composing()) ime_commit(ime_.commit_raw());
    return false;
}

void Composer::draw_candidate_bar(float x, float y, float w) const {
    const float h = kCandidateRow - 6.0f;
    d::rounded(x, y, w, h, 6.0f, t::kSurface2);
    const float size = t::type::kName;
    const float text_y = y + (h - size) / 2.0f - 1.0f;
    float cx = x + 10.0f;

    if (!ime_.ready()) {
        d::text(cx, text_y, t::type::kMeta, t::kRed,
                tr("Словарь не найден в romfs", "Dictionary missing from romfs"));
        return;
    }
    const std::string preedit = ime_.preedit();
    if (preedit.empty()) {
        d::text(cx, text_y, t::type::kMeta, t::kOverlay0,
                ime_.mode() == ime::Mode::Pinyin
                    ? "拼音  ·  L3 切换语言"
                    : "ローマ字入力  ·  L3 で言語切替");
        return;
    }
    // The reading, underlined as every IME marks text it has not committed.
    const float pre_w = d::text(cx, text_y, size, t::kTeal, preedit);
    d::rect(cx, text_y + size * 0.98f, pre_w, 1.0f, t::kTeal);
    cx += pre_w + 16.0f;

    const auto& list = ime_.candidates();
    const std::size_t start = ime_.page_start();
    const std::size_t end = std::min(list.size(), start + ime_.page_size());
    d::push_clip(cx, y, x + w - cx - 70.0f, h);
    for (std::size_t i = start; i < end; ++i) {
        const bool chosen = i == ime_.selected();
        const std::string number = std::to_string(i - start + 1);
        const float label_w = d::measure(size, list[i]);
        const float cell_w = label_w + d::measure(t::type::kMeta, number) + 18.0f;
        if (chosen) {
            d::rounded(cx - 4.0f, y + 3.0f, cell_w, h - 6.0f, 5.0f, t::kOutgoing);
        }
        d::text(cx, text_y + 2.0f, t::type::kMeta, t::kOverlay0, number);
        d::text(cx + d::measure(t::type::kMeta, number) + 4.0f, text_y, size,
                chosen ? t::kText : t::kSubtext1, list[i]);
        if (key_sink_) {
            key_sink_(cx - 4.0f, y, cell_w, h,
                      kCandidateTouchRow * 16 + (i - start));
        }
        cx += cell_w + 6.0f;
    }
    d::pop_clip();
    // Where the list goes on: ZL/ZR walk it, and the count says how far.
    const std::string where = std::to_string(ime_.selected() + 1) + "/" +
                              std::to_string(list.size());
    d::text(x + w - 10.0f - d::measure(t::type::kMeta, where), text_y + 2.0f,
            t::type::kMeta, t::kOverlay0, where);
}

void Composer::begin(std::int32_t reply_to) {
    reply_to_ = reply_to;
    format_open_ = false;
    format_cursor_ = 0;
    // Reopened rather than reset: the text written last time is still there,
    // which is what the mockups mean by the draft keeping itself.
    if (!editor_.is_open()) editor_.open(editor_.snapshot());
    open_ = true;
}

void Composer::begin_edit(const std::string& text,
                          const std::vector<tg3ds::ui::DraftEntity>& entities) {
    reply_to_ = 0;
    format_open_ = false;
    format_cursor_ = 0;
    emoji_open_ = false;
    sheet_open_ = false;
    panel_tab_ = 0;

    // Replaces whatever was being written, rather than reopening it: this is a
    // different message. The cursor goes to the end, which is where a
    // correction usually starts.
    tg3ds::ui::DraftState state;
    state.text = text;
    state.entities = entities;
    state.layout = editor_.layout();
    editor_.close();
    editor_.open(state);
    editor_.move_cursor(static_cast<int>(editor_.character_count()));
    open_ = true;
}

void Composer::close() {
    open_ = false;
    format_open_ = false;
    emoji_open_ = false;
    sheet_open_ = false;
}

void Composer::clear_draft() {
    editor_.clear();
    reply_to_ = 0;
}

void Composer::backspace() {
    if (ime_.backspace()) return;
    (void)editor_.backspace();
}

void Composer::set_hit_sink(
    std::function<void(float, float, float, float, std::size_t)> keys,
    std::function<void(float, float, float, float, std::size_t)> cells) {
    key_sink_ = std::move(keys);
    cell_sink_ = std::move(cells);
}

// A tap on a key is the focus moving there and A being pressed — the same two
// steps, so a key can never behave differently under a finger than under the
// pad.
// Both of these **answer** what the press amounted to, exactly as the pad path
// does. They used to throw that answer away, and the keys that mean something
// to the shell rather than to the editor — Send, Close, the sticker and
// premium-emoji tabs — therefore did nothing at all under a finger. A key that
// works on the pad and not on the screen is the sort of difference this whole
// arrangement exists to prevent.
Composer::Result Composer::touch_key(std::size_t row, std::size_t column) {
    if (row == kCandidateTouchRow) {
        // A candidate in the bar: the same as walking to it and pressing R.
        const std::size_t index = ime_.page_start() + column;
        if (index < ime_.candidates().size()) ime_commit(ime_.choose(index));
        return Result::None;
    }
    if (row >= kRows) return Result::None;
    const std::size_t columns = row_columns(editor_, row);
    if (column >= columns) return Result::None;
    // Straight there. This used to walk the focus with `move_focus` until it
    // arrived — and `move_focus` **wraps**: at the end of a row it starts
    // again from the beginning, and it skips empty rows. A target the walk
    // stepped over was a target the loop could circle for ever, so a tap on
    // the wrong key did not press the wrong key, it stopped the interface.
    // The editor has had a setter all along.
    editor_.set_focus(row, column);
    return handle_input(HidNpadButton_A);
}

Composer::Result Composer::touch_emoji(std::size_t cell) {
    // Packed as row * 32 + column, where the row is an index into
    // `emoji_rows_` — which includes the heading rows, so it is not a uniform
    // grid and a plain row*columns would land on the wrong glyph.
    emoji_row_ = cell / 32;
    emoji_col_ = cell % 32;
    return handle_input(HidNpadButton_A);
}

void Composer::open_emoji() {
    emoji_open_ = true;
    sheet_open_ = false;
    panel_tab_ = 1;
}

void Composer::show_sheet(bool shown, int tab) {
    sheet_open_ = shown;
    // The two sheets share the panel, so only one can hold it.
    if (shown) {
        emoji_open_ = false;
        panel_tab_ = tab;
    } else {
        panel_tab_ = 0;
    }
}

float Composer::sheet_top() const {
    return d::height() - t::metric::kFooterHeight - height() + kPanelPad +
           kDraftRow + kTabStrip;
}

float Composer::sheet_height() const { return kEmojiSheetHeight; }

bool Composer::has_selection() const {
    return editor_.selection_end() > editor_.selection_start();
}

bool Composer::insert_custom_emoji(const std::string& alt,
                                   std::int64_t document_id) {
    return editor_.insert_custom_emoji(alt, document_id);
}

// Moving between rows follows **position**, not the column number. The
// engine's own `move_focus` keeps the index and clamps it, so with 12 keys
// above and 10 below, column 9 lands nowhere near the key it sat under — which
// is exactly the "it picks the wrong one" of a row that is not the same width.
// All keys in a row share a width, so the centre of a key is a fraction of the
// row and needs no pixel geometry to compare.
void Composer::step_row(int delta) {
    const std::size_t from = editor_.focus_row();
    const std::size_t columns = row_columns(editor_, from);
    const float centre =
        columns > 0 ? (static_cast<float>(editor_.focus_column()) + 0.5f) /
                          static_cast<float>(columns)
                    : 0.5f;

    // Skip a row that has no keys at all — an emoji page's last row can be
    // short or empty, and stopping on it would look like the press was lost.
    long target = static_cast<long>(from);
    for (std::size_t step = 0; step < kRows; ++step) {
        target += delta;
        if (target < 0 || target >= static_cast<long>(kRows)) return;
        if (row_columns(editor_, static_cast<std::size_t>(target)) > 0) break;
    }
    if (target < 0 || target >= static_cast<long>(kRows)) return;

    const std::size_t row = static_cast<std::size_t>(target);
    const std::size_t width = row_columns(editor_, row);
    if (width == 0) return;
    auto column =
        static_cast<std::size_t>(centre * static_cast<float>(width));
    if (column >= width) column = width - 1;
    editor_.set_focus(row, column);
}


std::size_t Composer::emoji_columns() const {
    const float usable = d::width() - t::metric::kPadding * 2.0f;
    const auto columns = static_cast<std::size_t>(usable / kEmojiCell);
    return std::max<std::size_t>(1, columns);
}

// Built once per width: the table is constant, so the only thing that can
// change the shape of the grid is docking.
void Composer::rebuild_emoji_rows(std::size_t columns) const {
    if (emoji_built_columns_ == columns && !emoji_rows_.empty()) return;
    emoji_rows_.clear();
    emoji_built_columns_ = columns;

    const std::size_t categories =
        kCategoryCount;
    for (std::size_t category = 0; category < categories; ++category) {
        const auto& view = tg3ds::ui::detail::kEmojiCategories[category];
        EmojiRow heading;
        heading.heading = true;
        heading.category = category;
        emoji_rows_.push_back(std::move(heading));

        for (std::size_t i = 0; i < view.size();) {
            EmojiRow row;
            row.category = category;
            for (std::size_t c = 0; c < columns && i < view.size(); ++c, ++i) {
                row.cells.push_back(view[i]);
            }
            emoji_rows_.push_back(std::move(row));
        }
    }
    emoji_row_ = std::min(emoji_row_, emoji_rows_.size() - 1);
}

// Headings are skipped rather than landed on: they are not choices, and
// stopping the cursor on one would read as the press being swallowed.
void Composer::step_emoji_row(int delta) const {
    if (emoji_rows_.empty() || delta == 0) return;
    long row = static_cast<long>(emoji_row_);
    while (true) {
        row += delta;
        if (row < 0 || row >= static_cast<long>(emoji_rows_.size())) return;
        if (!emoji_rows_[static_cast<std::size_t>(row)].heading) break;
    }
    emoji_row_ = static_cast<std::size_t>(row);
    const std::size_t width = emoji_rows_[emoji_row_].cells.size();
    if (width > 0) emoji_col_ = std::min(emoji_col_, width - 1);
}

void Composer::jump_emoji_category(int delta) const {
    if (emoji_rows_.empty() || delta == 0) return;
    const std::size_t current = emoji_rows_[emoji_row_].category;
    const std::size_t categories =
        kCategoryCount;
    const long wanted = static_cast<long>(current) + delta;
    if (wanted < 0 || wanted >= static_cast<long>(categories)) return;

    for (std::size_t i = 0; i < emoji_rows_.size(); ++i) {
        if (emoji_rows_[i].category == static_cast<std::size_t>(wanted) &&
            !emoji_rows_[i].heading) {
            emoji_row_ = i;
            emoji_col_ = 0;
            return;
        }
    }
}

Composer::Result Composer::handle_emoji_input(std::uint64_t down) {
    rebuild_emoji_rows(emoji_columns());

    if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        step_emoji_row(1);
    }
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        step_emoji_row(-1);
    }
    if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
        const std::size_t width = emoji_rows_[emoji_row_].cells.size();
        if (emoji_col_ + 1 < width) {
            ++emoji_col_;
        } else {
            step_emoji_row(1);
            emoji_col_ = 0;
        }
    }
    if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
        if (emoji_col_ > 0) {
            --emoji_col_;
        } else {
            step_emoji_row(-1);
            const std::size_t width = emoji_rows_[emoji_row_].cells.size();
            emoji_col_ = width > 0 ? width - 1 : 0;
        }
    }
    if (down & HidNpadButton_ZR) jump_emoji_category(1);
    if (down & HidNpadButton_ZL) jump_emoji_category(-1);
    // Erase keeps its button here too. Nine categories are worth the bumpers,
    // but a key that means one thing while typing and another inside a sheet
    // is a key nobody can trust.
    if (down & HidNpadButton_X) (void)editor_.backspace();

    if (down & HidNpadButton_A) {
        const EmojiRow& row = emoji_rows_[emoji_row_];
        if (!row.heading && emoji_col_ < row.cells.size()) {
            (void)editor_.insert(row.cells[emoji_col_]);
        }
    }
    if (down & HidNpadButton_R) {
        if (editor_.has_text()) return Result::Send;
    }
    if (down & HidNpadButton_Y) (void)editor_.insert_space();
    // The strip from frame 03b: L back to the letters, R on to the stickers.
    if (down & HidNpadButton_L) {
        emoji_open_ = false;
        panel_tab_ = 0;
        return Result::None;
    }
    if (down & HidNpadButton_R) {
        emoji_open_ = false;
        return Result::Stickers;
    }
    if (down & HidNpadButton_B) {
        emoji_open_ = false;
        return Result::None;
    }
    return Result::None;
}

void Composer::draw_emoji_sheet(float top, float height) const {
    const std::size_t columns = emoji_columns();
    rebuild_emoji_rows(columns);

    const float cell = (d::width() - t::metric::kPadding * 2.0f) /
                       static_cast<float>(columns);
    const auto visible =
        static_cast<std::size_t>(height / kEmojiCell);

    // The scroll follows the cursor and nothing else: the sheet holds still
    // while the cursor moves inside it.
    if (emoji_row_ < emoji_top_) emoji_top_ = emoji_row_;
    if (visible > 0 && emoji_row_ >= emoji_top_ + visible) {
        emoji_top_ = emoji_row_ - visible + 1;
    }
    // A heading immediately above the first visible row comes with it, so the
    // grid is never a field of glyphs with no idea which category it is.
    if (emoji_top_ > 0 && emoji_rows_[emoji_top_ - 1].heading) --emoji_top_;

    d::push_clip(0, top, d::width(), height);
    float y = top;
    for (std::size_t index = emoji_top_;
         index < emoji_rows_.size() && y < top + height; ++index) {
        const EmojiRow& row = emoji_rows_[index];
        if (row.heading) {
            d::text(t::metric::kPadding, y + 6.0f, t::type::kMeta, t::kMauve,
                    category_name(row.category));
            y += kEmojiHeadingRow;
            continue;
        }
        for (std::size_t column = 0; column < row.cells.size(); ++column) {
            const float x = t::metric::kPadding +
                            static_cast<float>(column) * cell;
            const bool focused = index == emoji_row_ && column == emoji_col_;
            if (focused) {
                d::rounded(x + 1.0f, y + 1.0f, cell - 2.0f, kEmojiCell - 2.0f,
                           7.0f, t::kMauve);
                d::rounded(x + 3.0f, y + 3.0f, cell - 6.0f, kEmojiCell - 6.0f,
                           5.0f, t::kSurface0);
            }
            const std::string glyph = row.cells[column];
            d::text(x + (cell - d::measure(t::type::kTitle, glyph)) / 2.0f,
                    y + (kEmojiCell - t::type::kTitle) / 2.0f, t::type::kTitle,
                    t::kText, glyph);
            if (cell_sink_ && column < 32) {
                cell_sink_(x, y, cell, kEmojiCell, index * 32 + column);
            }
        }
        y += kEmojiCell;
    }
    d::pop_clip();
}

Composer::Result Composer::handle_input(std::uint64_t down) {
    if (!open_) return Result::None;
    // The shell owns the pad while its own grid is in the panel: the data it
    // draws is the model's, and splitting the handling would mean two places
    // deciding what A does.
    if (sheet_open_) return Result::None;
    if (emoji_open_) return handle_emoji_input(down);

    if (format_open_) {
        if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
            format_cursor_ = (format_cursor_ + 1) % kFormatEntries;
        }
        if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
            format_cursor_ = (format_cursor_ + kFormatEntries - 1) % kFormatEntries;
        }
        if (down & HidNpadButton_A) {
            if (format_cursor_ < kFormatCount) {
                (void)editor_.apply_format(kFormats[format_cursor_].kind);
            } else {
                (void)editor_.clear_format();
            }
            format_open_ = false;
        }
        if (down & (HidNpadButton_B | HidNpadButton_Plus)) format_open_ = false;
        return Result::None;
    }

    // L3 cycles the input language from anywhere on the grid.
    if (down & HidNpadButton_StickL) cycle_input_language();

    // While the input method holds a composition the buttons that would act
    // on the draft act on it instead: Y and R take the highlighted
    // candidate, ZL/ZR walk the candidates, L pages back, X erases a letter
    // of the reading and B abandons it. Nothing is sent and nothing closes
    // with half a word in the bar.
    if (ime_.composing()) {
        if (down & (HidNpadButton_Y | HidNpadButton_R)) {
            ime_commit(ime_.choose_selected());
            down &= ~static_cast<std::uint64_t>(HidNpadButton_Y | HidNpadButton_R);
        }
        if (down & HidNpadButton_ZR) ime_.move_selection(1);
        if (down & HidNpadButton_ZL) ime_.move_selection(-1);
        if (down & HidNpadButton_L) {
            ime_.move_selection(-static_cast<int>(ime_.page_size()));
        }
        if (down & HidNpadButton_X) (void)ime_.backspace();
        if (down & HidNpadButton_B) ime_.cancel();
        if (down & HidNpadButton_Minus) ime_commit(ime_.commit_raw());
        down &= ~static_cast<std::uint64_t>(
            HidNpadButton_ZR | HidNpadButton_ZL | HidNpadButton_L |
            HidNpadButton_X | HidNpadButton_B | HidNpadButton_Minus);
        // Fall through for movement and A.
    }

    // The d-pad walks the keys; the stick walks the text. That split is the
    // mockups' own — one hand shapes the message, the other points at it.
    if (down & HidNpadButton_Down) step_row(1);
    if (down & HidNpadButton_Up) step_row(-1);
    if (down & HidNpadButton_Right) editor_.move_focus(0, 1);
    if (down & HidNpadButton_Left) editor_.move_focus(0, -1);

    if (down & HidNpadButton_StickLRight) (void)editor_.move_cursor(1);
    if (down & HidNpadButton_StickLLeft) (void)editor_.move_cursor(-1);

    // Inside the emoji layout the bumpers page through the categories, which is
    // what the mockups bind them to. Everywhere else they extend the selection,
    // because a selection is what formatting applies to and there is no other
    // way to make one without a pointer.
    if (editor_.emoji_picker_active()) {
        if (down & HidNpadButton_ZR) (void)editor_.cycle_emoji_category(1);
        if (down & HidNpadButton_ZL) (void)editor_.cycle_emoji_category(-1);
    } else {
        if (down & HidNpadButton_ZR) (void)editor_.move_selection(1, true);
        if (down & HidNpadButton_ZL) (void)editor_.move_selection(-1, true);
    }

    if (down & HidNpadButton_A) {
        if (editor_.focus_row() < DraftEditor::kTextRows) {
            if (!ime_take_focused_key()) (void)editor_.activate_focused();
        } else {
            switch (editor_.focus_column()) {
                case 0:
                    if (editor_.case_available()) editor_.toggle_case();
                    break;
                case 1:
                    // EN → 中 → あ → RU → ?12. The engine's own Emoji layout
                    // is a paged 3DS view this panel replaces, so the cycle
                    // steps over it.
                    cycle_input_language();
                    break;
                case 2:
                    if (ime_.composing()) {
                        ime_commit(ime_.choose_selected());
                    } else {
                        (void)editor_.insert_space();
                    }
                    break;
                case 3:
                    // The panel. Its first tab is the emoji grid this class
                    // draws; stickers and premium are the next two, reached
                    // with R exactly as frame 03b's strip shows.
                    emoji_open_ = true;
                    panel_tab_ = 1;
                    break;
                case 4: backspace(); break;
            }
        }
    }
    if (down & HidNpadButton_Y) (void)editor_.insert_space();
    if (down & HidNpadButton_X) (void)editor_.backspace();
    // A line break, which no key in the row spends a slot on.
    if (down & HidNpadButton_Minus) (void)editor_.insert_newline();

    if (down & HidNpadButton_L) {
        // Frame 03b's strip runs Буквы · Эмодзи · Стикеры · Премиум and is
        // operated with L and R. From the letters there is nothing to the
        // left, so L means "into the panel" — and inside the panel it means
        // "back to the letters". One button, one direction, everywhere.
        emoji_open_ = true;
        panel_tab_ = 1;
    }
    if (down & HidNpadButton_Plus) {
        // Formatting needs something to apply to. Offering the menu without a
        // selection would only let the user pick an entry that does nothing.
        if (has_selection()) {
            format_open_ = true;
            format_cursor_ = 0;
        }
    }

    if (down & HidNpadButton_R) {
        if (editor_.has_text()) return Result::Send;
    }
    if (down & HidNpadButton_B) return Result::Close;
    return Result::None;
}

void Composer::draw_format_menu(float x, float y) const {
    float widest = 0.0f;
    for (std::size_t i = 0; i < kFormatCount; ++i) {
        widest = std::max(widest, d::measure(t::type::kPreview, format_label(i)));
    }
    widest = std::max(widest, d::measure(t::type::kPreview, "Убрать формат"));

    const float row = 30.0f;
    const float panel_w = widest + t::metric::kPadding * 2.0f + 16.0f;
    const float panel_h = static_cast<float>(kFormatEntries) * row + 12.0f;
    const float panel_y = y - panel_h - 6.0f;

    d::rounded(x, panel_y, panel_w, panel_h, 8.0f, t::kSurface1);
    d::rounded(x + 1.0f, panel_y + 1.0f, panel_w - 2.0f, panel_h - 2.0f, 7.0f,
               t::kCrust);

    for (std::size_t i = 0; i < kFormatEntries; ++i) {
        const bool chosen = i == format_cursor_;
        const float row_y = panel_y + 6.0f + static_cast<float>(i) * row;
        if (chosen) {
            d::rounded(x + 5.0f, row_y + 1.0f, panel_w - 10.0f, row - 2.0f,
                       5.0f, t::kOutgoing);
        }
        const std::string label = i < kFormatCount
                                      ? std::string{format_label(i)}
                                      : std::string{"Убрать формат"};
        // A style already on the selection is marked, so the menu reports the
        // state rather than only offering to change it.
        const bool active = i < kFormatCount &&
                            editor_.selection_has_format(kFormats[i].kind);
        d::text(x + t::metric::kPadding, row_y + (row - t::type::kPreview) / 2.0f,
                t::type::kPreview,
                chosen ? t::kText : (active ? t::kMauve : t::kSubtext0), label);
    }
}

// Frame 03b's strip: L at the left end, the four tabs, R at the right. The
// active one carries the accent glow the deck gives every focused surface.
void Composer::draw_panel_tabs(float y) const {
    const float w = d::width();
    const float badge = 20.0f;
    float x = t::metric::kPadding;

    draw_badge(x, y + (kTabStrip - badge) / 2.0f, badge, "L", t::kOverlay0);
    x += badge + 10.0f;

    for (std::size_t i = 0; i < kPanelTabCount; ++i) {
        const bool active = static_cast<int>(i) == panel_tab_;
        const std::string label = panel_tab_label(i);
        const float text_w = d::measure(t::type::kMeta, label);
        const float chip_w = text_w + 22.0f;
        if (active) {
            d::rounded(x, y + 3.0f, chip_w, kTabStrip - 6.0f, 5.0f,
                       t::kSectionGlow);
            d::rounded(x + 1.0f, y + 4.0f, chip_w - 2.0f, kTabStrip - 8.0f,
                       4.0f, t::kSection);
        }
        d::text(x + (chip_w - text_w) / 2.0f,
                y + (kTabStrip - t::type::kMeta) / 2.0f - 1.0f, t::type::kMeta,
                active ? t::kText : t::kOverlay0, label);
        x += chip_w + 6.0f;
    }

    draw_badge(w - t::metric::kPadding - badge, y + (kTabStrip - badge) / 2.0f,
               badge, "R", t::kOverlay0);
}

void Composer::draw() const {
    if (!open_) return;

    const float w = d::width();
    const float panel_h = height();
    const float top = d::height() - t::metric::kFooterHeight - panel_h;

    d::rect(0, top, w, panel_h, t::kCrust);
    d::rect(0, top, w, 1.0f, t::kSurface1);

    // ── The draft itself ────────────────────────────────────────────────────
    const std::string& text = editor_.text();
    const float draft_x = t::metric::kPadding;
    const float draft_y = top + kPanelPad;
    d::rounded(draft_x, draft_y, w - t::metric::kPadding * 2.0f,
               kDraftRow - 6.0f, 6.0f, t::kSurface0);

    const float field_w = w - t::metric::kPadding * 2.0f;
    const float text_x = draft_x + 10.0f;
    const float text_y = draft_y + (kDraftRow - 6.0f - t::type::kBody) / 2.0f;
    const float field_right = draft_x + field_w - 12.0f;

    // Measured before anything is drawn, because the caret decides how far the
    // line has to slide left to stay on screen, and the runs decide where the
    // caret is.
    std::vector<Run> runs = draft_runs(editor_);
    if (masked_ && !runs.empty()) {
        // A password: one dot per character, so the caret arithmetic below
        // (which counts characters) still lands between the right two.
        Run dots;
        dots.chars = editor_.character_count();
        for (std::size_t i = 0; i < dots.chars; ++i) dots.text += "•";
        runs.assign(1, dots);
    }
    const std::size_t caret_chars = editor_.cursor();
    float caret_offset = 0.0f;
    float total = 0.0f;
    for (const Run& run : runs) {
        if (caret_chars > run.first_char) {
            const std::size_t within =
                std::min(caret_chars - run.first_char, run.chars);
            if (within >= run.chars) {
                caret_offset = total + d::measure(t::type::kBody, run.text,
                                                  run.face);
            } else {
                const std::size_t bytes = byte_offset(run.text, within);
                caret_offset = total + d::measure(t::type::kBody,
                                                   run.text.substr(0, bytes),
                                                   run.face);
            }
        }
        total += d::measure(t::type::kBody, run.text, run.face);
    }
    // A long draft scrolls under the caret rather than running off the field.
    const float visible = field_right - text_x;
    const float shift = std::max(0.0f, caret_offset - visible + 12.0f);

    d::push_clip(draft_x + 4.0f, draft_y, field_w - 8.0f, kDraftRow - 6.0f);

    if (has_selection()) {
        // The selected range, tinted. Both ends come from the same run widths
        // the caret does, so the highlight cannot drift from the text.
        float from_x = 0.0f;
        float to_x = 0.0f;
        float walk = 0.0f;
        for (const Run& run : runs) {
            const float run_w = d::measure(t::type::kBody, run.text, run.face);
            const auto edge = [&](std::size_t at) {
                if (at <= run.first_char) return walk;
                const std::size_t within =
                    std::min(at - run.first_char, run.chars);
                if (within >= run.chars) return walk + run_w;
                const std::size_t bytes = byte_offset(run.text, within);
                return walk + d::measure(t::type::kBody,
                                         run.text.substr(0, bytes), run.face);
            };
            from_x = edge(editor_.selection_start());
            to_x = edge(editor_.selection_end());
            walk += run_w;
        }
        d::rounded(text_x - shift + from_x - 2.0f, draft_y + 4.0f,
                   (to_x - from_x) + 4.0f, kDraftRow - 14.0f, 3.0f,
                   t::kOutgoing);
    }

    if (runs.empty()) {
        d::text(text_x, text_y, t::type::kBody, t::kOverlay0,
                placeholder_.empty() ? tr("Сообщение", "Message")
                                     : placeholder_.c_str());
    } else {
        // **Formatting is shown here, not only after sending.** The whole point
        // of this composer is that a message carries entities, so the line that
        // builds one has to look like what will arrive.
        float x = text_x - shift;
        for (const Run& run : runs) {
            if (run.spoiler) {
                // Not hidden: the writer is the one person who already knows.
                // Marked, so its extent is visible while it is being written.
                d::rounded(x - 1.0f, draft_y + 5.0f,
                           d::measure(t::type::kBody, run.text, run.face) + 2.0f,
                           kDraftRow - 16.0f, 3.0f, t::kSurface1);
            }
            const float advance =
                d::text(x, text_y, t::type::kBody, run.colour, run.text,
                        run.face);
            if (run.underline) {
                d::rect(x, text_y + t::type::kBody * 0.92f, advance, 1.0f,
                        run.colour);
            }
            if (run.strike) {
                d::rect(x, text_y + t::type::kBody * 0.5f, advance, 1.0f,
                        run.colour);
            }
            x += advance;
        }
    }

    // The caret, as a line rather than a character: a drawn "|" would shift
    // every glyph after it.
    d::rect(text_x - shift + caret_offset, draft_y + 4.0f, 2.0f,
            kDraftRow - 14.0f, t::kMauve);

    d::pop_clip();

    if (reply_to_ != 0) {
        const std::string mark = "Ответ";
        d::text(w - t::metric::kPadding - 10.0f -
                    d::measure(t::type::kMeta, mark),
                draft_y + 6.0f, t::type::kMeta, t::kMauve, mark);
    }

    if (emoji_open_ || sheet_open_) {
        draw_panel_tabs(draft_y + kDraftRow);
        if (emoji_open_) {
            draw_emoji_sheet(draft_y + kDraftRow + kTabStrip,
                             kEmojiSheetHeight);
        }
        // Otherwise the shell fills the rest of the panel with its own grid,
        // under the same strip.
        return;
    }

    // ── The candidate bar (AyuGram NX) ───────────────────────────────────────
    float y = draft_y + kDraftRow;
    if (ime_bar_visible()) {
        draw_candidate_bar(t::metric::kPadding, y,
                           w - t::metric::kPadding * 2.0f);
        y += kCandidateRow;
    }

    // ── The keys ────────────────────────────────────────────────────────────
    const float content_w = w - t::metric::kPadding * 2.0f;
    for (std::size_t row = 0; row < kRows; ++row) {
        const bool control = row >= DraftEditor::kTextRows;
        const std::size_t columns = row_columns(editor_, row);
        if (columns == 0) {
            y += kKeyHeight + kKeyGap;
            continue;
        }
        const auto cells = control_cells(editor_, language_label());
        // The control row is not evenly divided: the deck's space cell is three
        // cells wide, so widths come from weights rather than from a count.
        float weight_sum = 0.0f;
        for (std::size_t i = 0; i < columns; ++i) {
            weight_sum += control ? cells[i].weight : 1.0f;
        }
        const float unit =
            (content_w - kKeyGap * static_cast<float>(columns - 1)) /
            weight_sum;

        float x = t::metric::kPadding;
        for (std::size_t column = 0; column < columns; ++column) {
            const float key_w =
                unit * (control ? cells[column].weight : 1.0f);
            const bool focused =
                row == editor_.focus_row() && column == editor_.focus_column();
            // The mockups' focus rule again: an accent outline and a lifted
            // fill, the same one the conversation uses for a message.
            if (focused) {
                d::rounded(x - 2.0f, y - 2.0f, key_w + 4.0f, kKeyHeight + 4.0f,
                           7.0f, t::kMauve);
            }
            // The control cells sit a shade below the letters, as in the deck.
            d::rounded(x, y, key_w, kKeyHeight, 5.0f,
                       focused ? t::kSurface0
                               : (control ? t::kSurface1 : t::kSurface2));
            // Sixteen per row is above any layout's width, so the two indices
            // pack into one number without colliding.
            if (key_sink_) key_sink_(x, y, key_w, kKeyHeight, row * 16 + column);

            const std::string label =
                control ? cells[column].label
                        : std::string{editor_.key_label(row, column)};
            const float size = control ? t::type::kMeta : t::type::kName;
            const t::Color ink = focused ? t::kText : t::kSubtext1;
            const char* badge = control ? cells[column].badge : "";

            if (badge[0] != '\0') {
                // Badge and label centred together, so the pair reads as one
                // thing rather than as a label with a stray circle.
                const float side = 20.0f;
                const float text_w = d::measure(size, label);
                const float group = side + 8.0f + text_w;
                const float start = x + (key_w - group) / 2.0f;
                draw_badge(start, y + (kKeyHeight - side) / 2.0f, side, badge,
                           focused ? t::kMauve : t::kOverlay0);
                d::text(start + side + 8.0f,
                        y + (kKeyHeight - size) / 2.0f - 1.0f, size, ink,
                        label);
            } else {
                d::text(x + (key_w - d::measure(size, label)) / 2.0f,
                        y + (kKeyHeight - size) / 2.0f - 1.0f, size, ink,
                        label);
            }
            x += key_w + kKeyGap;
        }
        y += kKeyHeight + kKeyGap;
    }

    // The emoji category, which the bumpers change. Shown rather than guessed
    // at: nine categories with no label would be nine identical pages.
    if (editor_.emoji_picker_active()) {
        const std::string where =
            std::string{DraftEditor::emoji_category_label(
                editor_.emoji_category())} +
            "   " + std::to_string(editor_.emoji_page() + 1) + "/" +
            std::to_string(std::max<std::size_t>(1, editor_.emoji_page_count()));
        d::text(w - t::metric::kPadding - d::measure(t::type::kMeta, where),
                draft_y + kDraftRow - 18.0f, t::type::kMeta, t::kOverlay0,
                where);
    }

    if (format_open_) draw_format_menu(t::metric::kPadding, top);
}

}  // namespace sporegram::ui
