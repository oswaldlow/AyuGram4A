// Sporegram — the Switch interface shell.

#include "shell.hpp"

#include "tg3ds/app_identity.hpp"

#include <switch.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "draw.hpp"
#include "keyboard.hpp"
#include "ayu_views.hpp"
#include "ayu/ayu.hpp"
#include "album.hpp"
#include "tg3ds/app/upload.hpp"
#include "media.hpp"
#include "log.hpp"
#include "sound.hpp"
#include "video.hpp"
#include "strings.hpp"
#include "theme.hpp"
#include "tg3ds/ui/text_layout.hpp"
#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/platform/network.hpp"
#include "tg3ds/ui/avatar_cache.hpp"
#include "tg3ds/ui/qr_code.hpp"
#include "tg3ds/ui/unicode.hpp"
#include "tg3ds/app/voice_note.hpp"
#include "tg3ds/ui/voice_recorder.hpp"

namespace sporegram::ui {
namespace {

namespace d = sporegram::draw;
namespace t = sporegram::theme;
using tg3ds::ui::UiAction;
using tg3ds::ui::UiActionType;

// text_layout's wrapper takes measurement as a callback, which is what lets the
// engine be reused untouched: it never learns how text is drawn, only how wide
// a run comes out.
float measure_body(void*, float size, const std::string& text) {
    return d::measure(size, text);
}
const tg3ds::ui::TextMeasure kBodyMeasure{nullptr, measure_body};

// The project's own monotonic clock, in milliseconds. Not SDL's: that one
// runs at a fraction of wall time on this console.
std::uint64_t now_ms() {
    const std::int64_t micros = tg3ds::platform::monotonic_time_microseconds();
    return micros > 0 ? static_cast<std::uint64_t>(micros / 1000) : 0;
}

// Stable per-chat colour. Hashing the id rather than the index keeps a chat the
// same colour as the list reorders, which is what makes the discs useful at all.
t::Color avatar_color(std::int64_t id) {
    // Converted rather than negated: -id is undefined when id is INT64_MIN, and
    // a peer id comes off the wire without a promise that it is not.
    const auto hash = static_cast<std::uint64_t>(id);
    return t::kAvatar[hash % t::kAvatarCount];
}

// The same palette the avatar discs use, keyed on the name rather than an id:
// a group message can arrive before the local cache can resolve who sent it,
// and the name is the part that is always there.
t::Color author_color(const std::string& name) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char byte : name) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return t::kAvatar[hash % t::kAvatarCount];
}

std::string initials(const std::string& title) {
    // One grapheme is enough on a disc this size, and taking a whole one keeps
    // a Cyrillic or emoji title from rendering as a broken byte.
    //
    // Clamped rather than trusted: a grapheme scanner handed a malformed title
    // from the network can report an end past the string, and substr would then
    // throw from inside a draw call — the worst place to discover it.
    if (title.empty()) return "?";
    const std::size_t end =
        std::min(tg3ds::ui::utf8_grapheme_end(title, 0), title.size());
    return end > 0 ? title.substr(0, end) : std::string{"?"};
}

// The line under a chat's name in the conversation header. Frame 02 fills that
// slot with "248 участников, 12 в сети"; nothing in this tree knows a
// supergroup's member count, so the line carries what is actually known — what
// kind of chat this is, and whether it can be written in.
std::string dialog_kind_label(const tg3ds::Dialog& dialog, bool can_compose) {
    const char* kind = nullptr;
    switch (dialog.kind) {
        case tg3ds::DialogKind::Saved:
            return tr("Заметки только для вас", "Notes only you can see");
        case tg3ds::DialogKind::Direct: kind = tr("Личный чат", "Direct chat"); break;
        case tg3ds::DialogKind::Group: kind = tr("Группа", "Group"); break;
        case tg3ds::DialogKind::Channel: kind = tr("Канал", "Channel"); break;
        case tg3ds::DialogKind::Folder: return {};
    }
    std::string line = kind;
    if (!can_compose) {
        line += tr("  ·  только чтение", "  ·  read-only");
    }
    return line;
}

// The phase, by name. On screen rather than in a log, because the console has
// no console: when the interface sits on "connecting" there is otherwise no way
// to tell a stalled network from a phase the interface forgot to handle.
const char* phase_name_impl(tg3ds::AppPhase phase) {
    using P = tg3ds::AppPhase;
    switch (phase) {
        case P::Starting: return "Starting";
        case P::SessionUnavailable: return "SessionUnavailable";
        case P::SessionRevoked: return "SessionRevoked";
        case P::NetworkUnavailable: return "NetworkUnavailable";
        case P::Connecting: return "Connecting";
        case P::Connected: return "Connected";
        case P::SyncingDialogs: return "SyncingDialogs";
        case P::Ready: return "Ready";
        case P::AuthConnecting: return "AuthConnecting";
        case P::AuthQrConfig: return "AuthQrConfig";
        case P::AuthQrLoading: return "AuthQrLoading";
        case P::AuthQr: return "AuthQr";
        case P::AuthQrExpired: return "AuthQrExpired";
        case P::AuthQrImporting: return "AuthQrImporting";
        case P::AuthPhone: return "AuthPhone";
        case P::AuthSendingCode: return "AuthSendingCode";
        case P::AuthCode: return "AuthCode";
        case P::AuthPasswordLoading: return "AuthPasswordLoading";
        case P::AuthPassword: return "AuthPassword";
        case P::AuthSigningIn: return "AuthSigningIn";
        case P::Error: return "Error";
    }
    return "?";
}

bool is_auth_phase(tg3ds::AppPhase phase) {
    using P = tg3ds::AppPhase;
    return phase == P::AuthConnecting || phase == P::AuthQrConfig ||
           phase == P::AuthQrLoading || phase == P::AuthQr ||
           phase == P::AuthQrExpired || phase == P::AuthQrImporting ||
           phase == P::AuthPhone || phase == P::AuthSendingCode ||
           phase == P::AuthCode || phase == P::AuthPasswordLoading ||
           phase == P::AuthPassword || phase == P::AuthSigningIn;
}

// What the user is waiting for, in their own words. A login that only ever says
// "connecting" is indistinguishable from one that has stalled.
const char* auth_status(tg3ds::AppPhase phase) {
    using P = tg3ds::AppPhase;
    switch (phase) {
        case P::AuthConnecting:
            return tr("Соединение с Telegram…", "Connecting to Telegram…");
        case P::AuthQrConfig:
        case P::AuthQrLoading: return tr("Получение кода…", "Fetching the code…");
        case P::AuthQr:
            return tr("Отсканируйте код в Telegram на телефоне",
                      "Scan the code in Telegram on your phone");
        case P::AuthQrExpired:
            return tr("Обновляю код…", "Refreshing the code…");
        case P::AuthQrImporting: return tr("Вход…", "Signing in…");
        case P::AuthPasswordLoading:
            return tr("Проверка пароля…", "Checking the password…");
        case P::AuthPassword:
            return tr("Двухэтапная проверка — A, чтобы ввести пароль",
                      "Two-step verification — press A to enter the password");
        case P::AuthSigningIn: return tr("Вход…", "Signing in…");
        case P::SessionRevoked:
            return tr("Сессия закрыта на другом устройстве — входим заново…",
                      "Signed out from another device — signing in again…");
        default: return tr("Подготовка входа…", "Preparing the sign-in…");
    }
}


// ── Sticker picker geometry ──────────────────────────────────────────────────

// Columns in the picker grid, and the square cell each one sits in. Design
// units, so 56 is 56 handheld pixels and 84 docked.
// One cell for both grids: the sticker sheet and the emoji sheet sit in the
// same panel, and two different cell sizes would read as two different
// features.
constexpr float kPickerCell = 58.0f;

// ── Key caps ─────────────────────────────────────────────────────────────────
//
// One shape for every button this interface names, so that a reader learns it
// once. The mockups draw a face button as a circle with a 2px border and a pair
// or a modifier as a pill of the same height, and they carry the meaning in the
// border's colour: the accent for the binding that does the work on this
// screen, a neutral grey for the ones that navigate or go back.
//
// That distinction is the whole of "which button do I press" — with every cap
// the same grey, a bar of five reads as five equal choices and the eye has to
// read all five captions to find the one it wants.
//
// Hollow, through `ring`, rather than two filled rectangles: these sit over
// panels, photographs and the gradient ground, and a filled cap would carry a
// square of the wrong colour with it wherever it went.

// True for a cap that should be a circle: one character wide, as the four face
// buttons and the plus and minus are. Everything else — "L/R", "ZL/ZR", "↑↓" —
// is a pill.
bool cap_is_round(const std::string& key) {
    // Counted in characters, not bytes: "↑↓" is six bytes and two characters,
    // and a pill is right for it either way, but "−" is three bytes and one.
    std::size_t glyphs = 0;
    for (const char ch : key) {
        if ((static_cast<unsigned char>(ch) & 0xC0) != 0x80) ++glyphs;
    }
    return glyphs == 1;
}

float cap_width(const std::string& key, float size) {
    if (cap_is_round(key)) return t::metric::kKeyCapHeight;
    return std::max(t::metric::kKeyCapHeight,
                    d::measure(size, key, d::Face::Bold) +
                        t::metric::kKeyCapPadX * 2.0f);
}

// Draws one cap with its middle on `cy`, and answers with its width.
float draw_cap(float x, float cy, const std::string& key, bool accent,
               float size = t::type::kMeta,
               float height = t::metric::kKeyCapHeight) {
    const t::Color edge = accent ? t::kMauve : t::kOverlay0;
    const t::Color ink = accent ? t::kTeal : t::kCapText;
    const float w = cap_is_round(key)
                        ? height
                        : std::max(height, d::measure(size, key, d::Face::Bold) +
                                               t::metric::kKeyCapPadX * 2.0f);
    const float y = cy - height / 2.0f;
    d::ring(x, y, w, height, height / 2.0f, t::metric::kKeyCapBorder, edge);
    // An accent cap also gets the mockups' faint tint inside it, which is what
    // makes it read as lit rather than merely outlined.
    if (accent) {
        d::rounded(x + t::metric::kKeyCapBorder, y + t::metric::kKeyCapBorder,
                   w - t::metric::kKeyCapBorder * 2.0f,
                   height - t::metric::kKeyCapBorder * 2.0f,
                   height / 2.0f - t::metric::kKeyCapBorder,
                   t::Color{t::kMauve.r, t::kMauve.g, t::kMauve.b, 0x24});
    }
    d::text(x + (w - d::measure(size, key, d::Face::Bold)) / 2.0f,
            cy - size * 0.66f, size, ink, key, d::Face::Bold);
    return w;
}

// The small cap that rides on a control's shoulder — the album button, the
// message field, the microphone. Same language, a third of the size, and it is
// what turns a drawn icon into something a reader knows how to press.
void draw_shoulder_cap(float x, float y, const std::string& key) {
    const float side = 19.0f;
    const float w =
        cap_is_round(key)
            ? side
            : std::max(side, d::measure(t::type::kLabel, key, d::Face::Bold) +
                                 10.0f);
    d::rounded(x, y, w, side, side / 2.0f, t::kMauve);
    d::text(x + (w - d::measure(t::type::kLabel, key, d::Face::Bold)) / 2.0f,
            y + (side - t::type::kLabel) / 2.0f - 1.0f, t::type::kLabel,
            t::kCrust, key, d::Face::Bold);
}

// A filled button with the key that presses it drawn inside it. The mockups do
// this wherever a control is also a binding — the answer row of a dialog, the
// two answers to an incoming call — and it is the shortest possible way to say
// "this is a thing on screen **and** a button on the pad".
//
// The cap inside takes the button's own ink rather than the accent: on a
// coloured slab an accent ring is a second accent fighting the first.
void draw_key_button(float x, float y, float w, float h, const std::string& key,
                     const std::string& label, t::Color fill, t::Color ink,
                     bool outline = false) {
    d::rounded(x, y, w, h, 9.0f, fill);
    if (outline) d::ring(x, y, w, h, 9.0f, 1.0f, t::kSurface1);
    const float cap = std::min(28.0f, h - 10.0f);
    const float word_w = d::measure(t::type::kPreview, label);
    const float rx = x + (w - (cap + 12.0f + word_w)) / 2.0f;
    const float cy = y + h / 2.0f;
    d::ring_circle(rx + cap / 2.0f, cy, cap / 2.0f, 2.0f, ink);
    d::text(rx + (cap - d::measure(t::type::kLabel, key, d::Face::Bold)) / 2.0f,
            cy - t::type::kLabel * 0.66f, t::type::kLabel, ink, key,
            d::Face::Bold);
    d::text(rx + cap + 12.0f, cy - t::type::kPreview * 0.66f, t::type::kPreview,
            ink, label);
}

const char* picker_tab_label(tg3ds::StickerPickerTab tab) {
    switch (tab) {
        case tg3ds::StickerPickerTab::Recent: return tr("Недавние", "Recent");
        case tg3ds::StickerPickerTab::Favorites:
            return tr("Избранные", "Favourites");
        case tg3ds::StickerPickerTab::Packs: return tr("Наборы", "Packs");
        case tg3ds::StickerPickerTab::CustomEmoji:
            return tr("Премиум", "Premium");
    }
    return "?";
}

}  // namespace

// Exported so the entry point can name a phase in the log without a second
// copy of the table drifting out of step with this one.
const char* phase_label(tg3ds::AppPhase phase) {
    return phase_name_impl(phase);
}

Shell::Shell(const tg3ds::AppModel& model) : model_(model) {
    // The stored preferences, here rather than when the settings are first
    // opened: the language has to be right on the **login** screen, and the
    // settings cannot be reached without an account. Reading them twice is
    // harmless — `settings_open` checks the same flag.
    preferences_loaded_ = true;
    preferences_path_ = "sdmc:/switch/ayugram-nx/preferences.bin";
    // `UiPreferences` defaults its language to 0, which in its own numbering
    // is **English** — upstream exposes only English until a translation
    // exists. This client is Russian first, so the default is set before the
    // file is read and a console with no settings yet stays Russian rather
    // than switching itself over.
    preferences_.language = 1;
    (void)tg3ds::ui::load_preferences(preferences_path_, preferences_);
    set_language(preferences_.language == 1 ? Lang::Ru : Lang::En);
    sound::set_enabled(preferences_.notification_sound);

    load_muted();

    // A stored passcode locks the screen before anything is drawn. Read here
    // rather than lazily: the first frame must already be the lock, or the
    // conversation behind it flashes up for an instant.
    if (std::FILE* file = std::fopen("sdmc:/switch/ayugram-nx/passcode.bin",
                                     "rb")) {
        std::vector<std::uint8_t> stored(48);
        const std::size_t read =
            std::fread(stored.data(), 1, stored.size(), file);
        std::fclose(file);
        if (read == stored.size()) {
            passcode_salt_.assign(stored.begin(), stored.begin() + 16);
            passcode_hash_.assign(stored.begin() + 16, stored.end());
            locked_ = true;
            passcode_stage_ = 3;
        }
    }
}

// ── Input ────────────────────────────────────────────────────────────────────

void Shell::queue(UiActionType type) {
    UiAction action;
    action.type = type;
    pending_.push_back(std::move(action));
}

void Shell::move_cursor(int delta) {
    if (model_.dialogs.empty()) return;
    const auto count = static_cast<long>(model_.dialogs.size());
    const int step = delta > 0 ? 1 : -1;
    long at = static_cast<long>(cursor_);
    for (long moved = 0; moved < std::abs(delta); ++moved) {
        long next = at + step;
        // A row the list does not draw — the archive's, or one an open folder
        // leaves out — is stepped over rather than stopped on as a gap.
        while (next >= 0 && next < count &&
               dialog_hidden(model_.dialogs[static_cast<std::size_t>(next)])) {
            next += step;
        }
        if (next < 0 || next >= count) break;
        at = next;
    }
    cursor_ = static_cast<std::size_t>(at);
}

namespace {

// A reaction is a **premium emoji** as often as a plain one: it arrives as a
// document id, and the controller resolves it for the visible window — its
// `media_window_emoji_ids` walks `reaction.custom_emoji_id` alongside the text
// entities, so the picture is available without asking for anything.
bool reaction_is_custom(const tg3ds::MessageReaction& reaction) {
    return reaction.kind == tg3ds::MessageReactionKind::CustomEmoji &&
           reaction.custom_emoji_id != 0;
}

// What to draw when there is no picture: the alt Telegram supplied, which is a
// real emoji, and a mark rather than a blank when even that is missing.
std::string reaction_glyph(const tg3ds::MessageReaction& reaction) {
    if (!reaction.emoji.empty()) return reaction.emoji;
    switch (reaction.kind) {
        case tg3ds::MessageReactionKind::Paid: return "★";
        case tg3ds::MessageReactionKind::CustomEmoji: return "☆";
        case tg3ds::MessageReactionKind::Emoji: break;
    }
    return "•";
}

// One row of chips, or nothing. Both the measurement and the drawing read
// this, so they cannot disagree about whether the row is there.
constexpr float kReactionChipHeight = 24.0f;
// A custom-emoji reaction gets a fixed inline box rather than the width of its
// alt text — the same rule a premium emoji in a message body follows, and for
// the same reason: the chip must not change width when the picture arrives.
constexpr float kReactionEmojiSide = 17.0f;

float reaction_glyph_width(const tg3ds::MessageReaction& reaction) {
    return reaction_is_custom(reaction)
               ? kReactionEmojiSide
               : d::measure(t::type::kMeta, reaction_glyph(reaction));
}

// A day, as one comparable number. `tm_yday` alone repeats every year, so the
// year is folded in — 400 is comfortably above any yday.
int local_day(std::int32_t timestamp) {
    if (timestamp <= 0) return 0;
    const std::time_t when = timestamp;
    std::tm parts{};
    if (localtime_r(&when, &parts) == nullptr) return 0;
    return (parts.tm_year + 1900) * 400 + parts.tm_yday;
}

// "СЕГОДНЯ", "ВЧЕРА", or the date — which is what frame 02 puts between days.
std::string day_label(std::int32_t timestamp) {
    if (timestamp <= 0) return {};
    const std::time_t when = timestamp;
    std::tm parts{};
    if (localtime_r(&when, &parts) == nullptr) return {};

    const std::time_t now = std::time(nullptr);
    const int today = local_day(static_cast<std::int32_t>(now));
    const int day = local_day(timestamp);
    if (day == today) return "СЕГОДНЯ";
    // Yesterday by the clock rather than by arithmetic on the day number,
    // which would be wrong across a year boundary.
    const std::time_t yesterday = now - 24 * 60 * 60;
    if (day == local_day(static_cast<std::int32_t>(yesterday))) return "ВЧЕРА";

    static const char* kMonths[] = {
        "ЯНВАРЯ", "ФЕВРАЛЯ", "МАРТА",    "АПРЕЛЯ",  "МАЯ",    "ИЮНЯ",
        "ИЮЛЯ",   "АВГУСТА", "СЕНТЯБРЯ", "ОКТЯБРЯ", "НОЯБРЯ", "ДЕКАБРЯ"};
    std::string label = std::to_string(parts.tm_mday) + " ";
    if (parts.tm_mon >= 0 && parts.tm_mon < 12) label += kMonths[parts.tm_mon];
    // The year only when it is not this one: a date that says 2026 in 2026 is
    // twelve pixels of nothing.
    std::tm now_parts{};
    if (localtime_r(&now, &now_parts) != nullptr &&
        now_parts.tm_year != parts.tm_year) {
        label += " " + std::to_string(parts.tm_year + 1900);
    }
    return label;
}

// What an outgoing message has managed so far. U+2714 rather than U+2713: the
// first is an emoji the bundled twemoji pack carries, the second is a symbol
// the loaded faces may not have — and a missing glyph is a tofu box.
std::string delivery_mark(const tg3ds::Message& message) {
    if (!message.outgoing) return {};
    switch (message.state) {
        case tg3ds::MessageState::Queued:
        case tg3ds::MessageState::Sending: return "…";
        case tg3ds::MessageState::Failed: return "!";
        default: break;
    }
    return message.read ? "✔✔" : "✔";
}

// The line under a bubble's content: the time, whether it was edited, and for
// our own messages how far it got. Empty when the message carries no time at
// all, which is true of locally composed ones until the server answers.
// What went wrong with this message, if anything did. A send that fails sits
// in the conversation for ever with nothing but a "!" beside the clock — and a
// queue stuck behind it keeps growing out of sight.
std::string failure_text(const tg3ds::Message& message) {
    // Not only failures: an unsent message in any state is worth naming. A
    // queue stops on its head, and "queued" on the oldest message is the whole
    // explanation for every message behind it.
    std::string state;
    switch (message.state) {
        case tg3ds::MessageState::Failed:
            state = tr("не отправлено", "not sent");
            break;
        case tg3ds::MessageState::Unknown:
            state = tr("доставка не подтверждена", "delivery unconfirmed");
            break;
        case tg3ds::MessageState::Queued:
            state = tr("в очереди", "queued");
            break;
        case tg3ds::MessageState::Sending:
            state = tr("отправляется", "sending");
            break;
        case tg3ds::MessageState::Confirmed:
            return {};
    }
    if (message.error.empty()) return state;
    return state + " · " + message.error;
}

std::string stamp_text(const tg3ds::Message& message) {
    if (message.time.empty()) return {};
    std::string stamp = message.time;
    // AyuGram's marks: customisable words, from Settings → AyuGram.
    if (message.deleted) stamp += " · " + ayu::config().deleted_mark;
    if (message.edited || message.edit_count > 0) {
        stamp += " · " + ayu::config().edited_mark;
        if (message.edit_count > 0) stamp += " ×" + std::to_string(message.edit_count);
    }
    const std::string mark = delivery_mark(message);
    if (!mark.empty()) stamp += " " + mark;
    return stamp;
}

// How tall one inline-keyboard button is drawn. A row of them is the width of
// the bubble, split evenly.
constexpr float kBotButtonHeight = 26.0f;

float reaction_row_height(const tg3ds::Message& message) {
    return message.reactions.empty() ? 0.0f
                                     : kReactionChipHeight +
                                           t::metric::kBubbleGap;
}

}  // namespace

Shell::Layout Shell::layout() const {
    Layout l;
    const float w = d::width();
    const float list_w = std::round(w * t::metric::kListPaneFraction);
    l.pane_x = list_w;
    l.pane_w = w - list_w;
    l.inner_w = std::max(32.0f, l.pane_w * t::metric::kBubbleMaxFraction -
                                    t::metric::kBubblePaddingX * 2.0f);
    l.line_h = d::line_height(t::type::kBody);
    l.body_top = t::metric::kPaneHeaderHeight;
    // Above the compose row, which is itself above the hint bar. The mockups
    // put the button captions across the very bottom of the screen, so every
    // pane has to end before it.
    l.body_bottom = d::height() - t::metric::kComposeHeight -
                    t::metric::kFooterHeight;
    // A forum topic is always inside a supergroup, whatever the dialog row
    // says, so the two conditions are separate on purpose.
    l.group = model_.forum_open ||
              (model_.selected_dialog < model_.dialogs.size() &&
               model_.dialogs[model_.selected_dialog].kind ==
                   tg3ds::DialogKind::Group);
    return l;
}

// Who wrote it, and only where that is a question. In a private chat the
// answer is the chat's own title; in a group, repeating it under every line of
// one person's burst is noise. So: groups, other people, first of a run.
bool Shell::shows_author(std::size_t index, const Layout& l) const {
    if (!l.group || index >= model_.messages.size()) return false;
    const tg3ds::Message& message = model_.messages[index];
    if (message.outgoing || message.service || message.author.empty()) {
        return false;
    }
    // The projection falls back to the dialog's own title when it cannot
    // resolve who sent a message, so an author equal to the group's name is
    // "unknown" wearing a misleading label. Better to say nothing.
    if (model_.selected_dialog < model_.dialogs.size() &&
        message.author == model_.dialogs[model_.selected_dialog].title) {
        return false;
    }
    if (index == 0) return true;
    const tg3ds::Message& older = model_.messages[index - 1];
    return older.outgoing || older.author != message.author;
}

const std::vector<tg3ds::ui::RichTextLine>& Shell::rich_lines(
    std::size_t index, const Layout& l) const {
    // `custom_emoji_revision` moves when a document resolves, which is what
    // invalidates the cached rows so the picture replaces its alt glyph.
    return rich_.lines(index, model_.messages[index],
                       model_.custom_emoji_documents,
                       model_.custom_emoji_revision, kBodyMeasure,
                       t::type::kBody, l.inner_w);
}

// Whether a day begins at this message. Frame 02 puts a dated chip between
// days, and without it a conversation is one undifferentiated column.
bool Shell::starts_day(std::size_t index) const {
    if (index >= model_.messages.size()) return false;
    const int day = local_day(model_.messages[index].timestamp);
    if (day == 0) return false;
    if (index == 0) return true;
    return day != local_day(model_.messages[index - 1].timestamp);
}

float Shell::separator_height(std::size_t index) const {
    return starts_day(index) ? d::line_height(t::type::kMeta) + 16.0f : 0.0f;
}

// The first message of the run this one belongs to. Album parts arrive
// together and sit next to each other in history, so a run is what has to be
// found — not every message in the chat with that id.
std::size_t Shell::album_anchor(std::size_t index) const {
    if (index >= model_.messages.size()) return index;
    const std::int64_t group = model_.messages[index].grouped_id;
    if (group == 0) return index;
    while (index > 0 && model_.messages[index - 1].grouped_id == group) {
        --index;
    }
    return index;
}

std::size_t Shell::album_parts(std::size_t anchor) const {
    if (anchor >= model_.messages.size()) return 0;
    const std::int64_t group = model_.messages[anchor].grouped_id;
    if (group == 0) return 1;
    std::size_t count = 0;
    while (anchor + count < model_.messages.size() &&
           model_.messages[anchor + count].grouped_id == group &&
           count < kMaxAlbumParts) {
        ++count;
    }
    return count;
}

// Two across, as every other client draws an album. A single row of one is an
// ordinary photograph and never reaches here.
float Shell::album_height(std::size_t anchor, float inner_w) const {
    const std::size_t parts = album_parts(anchor);
    if (parts < 2) return 0.0f;
    const float cell = (inner_w - 4.0f) / 2.0f;
    const auto rows = static_cast<float>((parts + 1) / 2);
    return rows * cell + (rows - 1.0f) * 4.0f;
}

float Shell::bubble_height(std::size_t index, const Layout& l) const {
    if (index >= model_.messages.size()) return 0.0f;
    // Every part of an album but the first measures nothing: the first carries
    // the whole grid, and measuring them separately is how a conversation ends
    // up with the same pictures counted twice.
    if (album_anchor(index) != index) return 0.0f;
    const tg3ds::Message& message = model_.messages[index];
    const std::size_t lines =
        message.text.empty() ? 0 : rich_lines(index, l).size();
    // A clip is a picture with a play mark: same box, same measurement, so a
    // conversation of photographs and videos stays one column.
    const std::size_t parts = album_parts(index);
    const bool album = parts > 1;
    const bool photo = media::has_photo(message) || media::has_video(message);
    const float photo_h = album ? album_height(index, l.inner_w)
                                : (photo ? media::photo_height(message, l.inner_w)
                                         : 0.0f);
    const bool sticker = media::has_sticker(message);
    const float sticker_h =
        sticker ? media::sticker_side(message, l.inner_w) : 0.0f;
    // A voice message, an audio file and a call are rows with a shape rather
    // than a word — and the height they take has to be the same number here
    // and in the drawing, or the conversation overlaps itself.
    const bool row = !photo && !album && !sticker &&
                     (is_voice_row(message) || is_call_row(message));
    const bool label =
        !photo && !sticker && !row && !message.attachment.empty();
    const float label_h = label ? d::line_height(t::type::kMeta)
                                : (row ? voice_row_height() : 0.0f);
    const float author_h =
        shows_author(index, l) ? d::line_height(t::type::kMeta) : 0.0f;
    // The time sits on a line of its own under the content: putting it on the
    // last text line means measuring around it, and a wrapped line that the
    // stamp lands on top of is worse than a row.
    const float stamp_h = stamp_text(message).empty()
                              ? 0.0f
                              : d::line_height(t::type::kMeta);
    const float failure_h = failure_text(message).empty()
                                ? 0.0f
                                : d::line_height(t::type::kMeta);
    return separator_height(index) + bot_rows_height(message) +
           reaction_row_height(message) + author_h +
           photo_h + sticker_h + label_h +
           ((photo || album || sticker || label || row) ? (lines > 0
                                                     ? t::metric::kBubbleGap
                                                     : 0.0f)
                                              : 0.0f) +
           static_cast<float>(lines) * l.line_h + stamp_h + failure_h +
           t::metric::kBubblePaddingY * 2.0f;
}

void Shell::scroll_to_message(std::size_t target) {
    if (target >= model_.messages.size()) return;
    const Layout l = layout();
    const float band = l.body_bottom - l.body_top;

    // Everything newer than the target, which is what sits between it and the
    // compose bar at scroll zero.
    float below = 0.0f;
    for (std::size_t i = model_.messages.size(); i > target + 1; --i) {
        below += bubble_height(i - 1, l) + t::metric::kBubbleGap;
    }
    const float own = bubble_height(target, l);

    // Drawing places the target's bottom at `body_bottom - gap + scroll -
    // below`. Asking for its bottom at the compose bar gives the upper bound on
    // the scroll; asking for its top at the header gives the lower one.
    const float against_bottom = below + t::metric::kBubbleGap;
    const float against_top = against_bottom + own - band;

    // Taller than the band — a large photograph usually is — so show its top
    // and let the bottom run off; the alternative hides the subject.
    const float wanted =
        own > band ? against_top
                   : std::min(std::max(conversation_scroll_, against_top),
                              against_bottom);
    scroll_target_ = std::max(0.0f, wanted);
    scroll_pending_ = true;
}

// Where the focused message sits in the history as it stands this instant.
std::size_t Shell::focus_index() const {
    if (focus_id_ == 0) return kNoMessage;
    for (std::size_t i = 0; i < model_.messages.size(); ++i) {
        if (model_.messages[i].id == focus_id_) return i;
    }
    return kNoMessage;
}

// Left is older, right is newer — the same direction the conversation runs.
// Focus lands on any message with a server id: the mockups act on messages,
// and a service notice is not one of them.
// Whether this message hides any of its text. The entity list is the only
// place that says so — the laid-out runs are built while drawing.
bool Shell::message_has_spoiler(std::size_t index) const {
    if (index >= model_.messages.size()) return false;
    // A picture can be the spoiler, not just a run of the text. Telegram sends
    // it as a flag on the media itself, and the parser has always read it —
    // this interface simply never asked, so a hidden photograph was shown
    // outright while the same message's hidden **words** were covered.
    if (model_.messages[index].media.spoiler) return true;
    for (const tg3ds::MessageEntity& entity :
         model_.messages[index].entities) {
        if (entity.kind == tg3ds::MessageEntityKind::Spoiler) return true;
    }
    return false;
}

void Shell::jump_unread(int delta) {
    const std::size_t count = model_.dialogs.size();
    if (count == 0) return;
    for (std::size_t step = 1; step <= count; ++step) {
        const std::size_t at =
            delta > 0 ? (cursor_ + step) % count
                      : (cursor_ + count - step % count) % count;
        if (model_.dialogs[at].unread > 0) {
            cursor_ = at;
            return;
        }
    }
    // Nothing unread: behave as one step, so the press is never silent.
    move_cursor(delta);
}

void Shell::move_focus(int delta) {
    const std::size_t count = model_.messages.size();
    if (count == 0 || delta == 0) return;

    const auto selectable = [this](std::size_t index) {
        // **Not `id > 0`.** A message still in the outbox carries a negative
        // id — that is how the controller tells a local one from a server one
        // — and those are precisely the messages that need acting on when a
        // queue has stopped moving. Only a service notice is unselectable.
        return model_.messages[index].id != 0 &&
               !model_.messages[index].service;
    };
    const auto select = [this](std::size_t index) {
        focus_id_ = model_.messages[index].id;
        actions_open_ = false;
        scroll_to_message(index);
    };
    // Stepping past the oldest loaded message asks for the next page rather
    // than stopping at whatever happens to be cached.
    const auto want_older = [this] {
        if (model_.chat_open && !model_.history_loading &&
            !model_.history_complete) {
            queue(UiActionType::LoadOlderMessages);
        }
    };

    std::size_t index = focus_index();
    if (index == kNoMessage) {
        // Nothing focused yet: either direction starts at the newest message,
        // which is the one on screen and the one the user means.
        for (std::size_t i = count; i > 0; --i) {
            if (selectable(i - 1)) {
                select(i - 1);
                return;
            }
        }
        if (delta < 0) want_older();
        return;
    }
    while (true) {
        if (delta > 0) {
            if (index + 1 >= count) return;   // already at the newest
            ++index;
        } else {
            if (index == 0) {
                want_older();
                return;
            }
            --index;
        }
        if (selectable(index)) {
            select(index);
            return;
        }
    }
}

// Which actions this message actually admits. The application layer edits and
// deletes only our own messages (`confirmed_outgoing_message`), and reactions
// depend on the chat allowing them — so an entry that would be refused is not
// offered at all.
std::vector<const tg3ds::BotButton*> Shell::flat_bot_buttons(
    const tg3ds::Message& message) {
    std::vector<const tg3ds::BotButton*> buttons;
    // Rows flattened in order: `action.choices[0]` is an index into exactly
    // this sequence — message_tools.cpp builds the same list the same way, and
    // any other order would press the wrong button.
    for (const tg3ds::BotButtonRow& row : message.reply_markup.rows) {
        for (const tg3ds::BotButton& button : row.buttons) {
            buttons.push_back(&button);
        }
    }
    return buttons;
}

float Shell::bot_rows_height(const tg3ds::Message& message) const {
    if (message.reply_markup.rows.empty()) return 0.0f;
    const std::size_t rows = message.reply_markup.rows.size();
    return static_cast<float>(rows) * (kBotButtonHeight + 4.0f) + 4.0f;
}

// One row's words. Written against the enum itself, so a new action is a
// compiler error here rather than a row that reads "?" — or, worse, a row
// wearing the label of the action next to it.
const char* Shell::action_label(ActionKind kind) {
    switch (kind) {
        case ActionKind::OpenPhoto: return tr("Открыть", "Open");
        case ActionKind::Play: return tr("Слушать", "Play");
        case ActionKind::Transcribe:
            return tr("Расшифровать в текст", "Transcribe to text");
        case ActionKind::Reveal: return tr("Показать скрытое", "Reveal hidden");
        case ActionKind::Reply: return tr("Ответить", "Reply");
        case ActionKind::React: return tr("Реакция", "React");
        case ActionKind::Edit: return tr("Изменить", "Edit");
        case ActionKind::Delete: return tr("Удалить", "Delete");
        case ActionKind::Forward: return tr("Переслать", "Forward");
        case ActionKind::Retry: return tr("Отправить заново", "Send again");
        case ActionKind::Drop:
            return tr("Убрать из очереди", "Drop from the queue");
        // Both of these carry their own words — a link's text and a bot
        // button's label — which draw_actions_menu supplies instead.
        case ActionKind::EditHistory:
            return tr("История изменений", "Edit history");
        case ActionKind::Link:
        case ActionKind::BotButton: break;
    }
    return "?";
}

std::size_t Shell::available_actions(MenuItem* out) const {
    const std::size_t index = focus_index();
    if (index == kNoMessage || !model_.chat_open) return 0;
    const tg3ds::Message& message = model_.messages[index];

    // Saved Messages carries no `out` flag — both ends of that chat are this
    // account — so ownership there is the chat, not the flag. The controller
    // reads it the same way; the two have to agree or the menu offers an
    // action that is then refused.
    const bool ours =
        message.outgoing ||
        (model_.selected_dialog < model_.dialogs.size() &&
         model_.dialogs[model_.selected_dialog].kind ==
             tg3ds::DialogKind::Saved);

    std::size_t count = 0;
    const auto add = [&](ActionKind kind, std::size_t at = 0) {
        if (count < kMaxActions) out[count++] = MenuItem{kind, at};
    };

    // A message Telegram has never seen: the only things that can be done to
    // it are local. Offering "react" or "forward" on one would be offering
    // actions the controller discards without a word.
    if (message.id <= 0) {
        add(ActionKind::Retry);
        add(ActionKind::Drop);
        return count;
    }
    // AyuGram: a message deleted on Telegram exists only on this console.
    // Nothing can be done to it on the server; its history can be read.
    if (message.deleted) {
        if (!message.previous_versions.empty()) add(ActionKind::EditHistory);
        return count;
    }
    if (media::has_photo(message) || media::has_video(message)) {
        add(ActionKind::OpenPhoto);
    }
    // Speech and music: played rather than opened, because there is nothing to
    // look at. A round video note has a picture too, but it is speech first —
    // it gets both rows, in that order.
    if (message.media.kind == tg3ds::MediaKind::Voice ||
        message.media.kind == tg3ds::MediaKind::Audio ||
        message.media.kind == tg3ds::MediaKind::VideoNote) {
        add(ActionKind::Play);
        // Telegram transcribes speech for Premium accounts and answers a plain
        // refusal for everyone else. Offering the row and reporting that
        // refusal is honest; hiding the row would mean deciding on the
        // server's behalf whether this account is Premium, which the client
        // cannot know.
        if (message.media.kind != tg3ds::MediaKind::Audio) {
            add(ActionKind::Transcribe);
        }
    }
    if (message_has_spoiler(index)) add(ActionKind::Reveal);
    if (model_.can_compose) add(ActionKind::Reply);
    if (model_.can_react) add(ActionKind::React);
    // Frame 02's menu has forwarding between reacting and editing, and the
    // application layer refuses a message Telegram marks as unforwardable.
    if (!message.no_forwards) add(ActionKind::Forward);
    if (ours) add(ActionKind::Edit);
    if (!message.previous_versions.empty()) add(ActionKind::EditHistory);
    // Deleting is offered for **any** message, not only our own. Telegram
    // allows the other side's message to be removed in a private chat, and an
    // admin's to remove anyone's in a group — and it is the server that knows
    // which, not this client. A row that is sometimes refused in words beats a
    // row that is never there.
    add(ActionKind::Delete);
    // The links the message carries. A t.me address or an @name is something
    // to follow, and there is nowhere else in this interface to follow one
    // from — there is no pointer to click with.
    const std::vector<MessageLink> links = message_links(message);
    for (std::size_t i = 0; i < links.size(); ++i) {
        add(ActionKind::Link, i);
    }

    // The bot's own buttons, last: they belong to this message and Y is the
    // menu of whatever has focus.
    const std::vector<const tg3ds::BotButton*> buttons =
        flat_bot_buttons(message);
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        add(ActionKind::BotButton, i);
    }
    return count;
}

namespace {

// (action_label is a member now — see below. It used to match on the enum's
// **number**, which meant inserting an action in the middle silently shifted
// every label after it onto the wrong row.)

}  // namespace

void Shell::perform_action(MenuItem item, std::size_t on_message) {
    const ActionKind kind = item.kind;
    const std::size_t index =
        on_message != kNoMessage && on_message < model_.messages.size()
            ? on_message
            : focus_index();
    if (index == kNoMessage || model_.selected_dialog >= model_.dialogs.size()) {
        return;
    }
    const tg3ds::Message& message = model_.messages[index];

    // The menu can be opened over an open picture now, so choosing from it has
    // to put the picture away — unless the action has somewhere of its own to
    // draw over it. The reaction strip does, and revealing a spoiler changes
    // the picture rather than leaving it.
    if (viewer_open_ && kind != ActionKind::React &&
        kind != ActionKind::Reveal && kind != ActionKind::OpenPhoto) {
        viewer_open_ = false;
        video::close();
        video_started_ = 0;
    }

    // The outbox actions come first, and deliberately **before** the server-id
    // guard below: a queued message has a negative id, so that guard used to
    // discard them — the two entries that exist to unjam a queue could never
    // run on the only messages they apply to.
    if (kind == ActionKind::Retry || kind == ActionKind::Drop) {
        actions_open_ = false;
        UiAction local;
        local.type = kind == ActionKind::Retry ? UiActionType::RetryMessage
                                               : UiActionType::DeleteMessage;
        // A **message** index: the controller matches it against the queue by
        // the local id derived from random_id.
        local.dialog_index = index;
        pending_.push_back(std::move(local));
        return;
    }

    // Everything past here names a message to Telegram, and Telegram's own ids
    // fit a positive 32-bit field. A local one has nothing to name.
    if (message.id <= 0 || message.id > 0x7FFFFFFF) return;
    const auto message_id = static_cast<std::int32_t>(message.id);

    // The contract `history_action_matches` checks, in full. Every one of these
    // four fields has to be right or the action is dropped in silence —
    // `dialog_index` is the **dialog**, and the message travels in `value`,
    // which is the opposite way round from DownloadMedia.
    UiAction action;
    action.dialog_index = model_.selected_dialog;
    action.dialog_id = model_.dialogs[model_.selected_dialog].id;
    action.topic_id = model_.forum_open ? model_.active_topic_id : 0;
    action.value = message_id;

    switch (kind) {
        case ActionKind::BotButton: {
            // `value` is the message and `choices[0]` the flat button index —
            // the controller re-flattens the same rows and indexes into them,
            // so the two orders have to be the same one.
            actions_open_ = false;
            const std::vector<const tg3ds::BotButton*> buttons =
                flat_bot_buttons(message);
            if (item.index >= buttons.size()) return;
            {
                // A website, a mini-app, a game, a payment: all of them are a
                // web page, and the controller answers "open this in Telegram
                // on your phone". It is right — so this hands the phone the
                // address rather than repeating the refusal.
                const tg3ds::BotButton& button = *buttons[item.index];
                const bool web = button.kind == tg3ds::BotButtonKind::Url ||
                                 button.kind == tg3ds::BotButtonKind::WebView ||
                                 button.kind == tg3ds::BotButtonKind::Game ||
                                 button.kind == tg3ds::BotButtonKind::Buy;
                if (web && !button.url.empty()) {
                    link_open(button.url, button.text);
                    return;
                }
                if (button.kind == tg3ds::BotButtonKind::Copy &&
                    !button.value.empty()) {
                    // Nothing to copy *to* on this console, so it is shown —
                    // which is the useful half of copying anyway.
                    link_open(button.value, button.text);
                    return;
                }
            }
            action.type = UiActionType::ActivateBotButton;
            action.choices.assign(1, item.index);
            break;
        }
        case ActionKind::OpenPhoto:
            actions_open_ = false;
            // A hidden picture is uncovered by the first press and opened by
            // the next, which is what the other clients do — opening a spoiler
            // straight into full screen defeats the point of hiding it.
            if (message.media.spoiler && !show_spoilers_) {
                show_spoilers_ = true;
                return;
            }
            viewer_open_ = true;
            // A clip opens playing: the viewer for a video that shows a still
            // frame and waits for another button is a viewer that looks
            // broken.
            if (media::has_video(message)) video_start(index);
            return;
        case ActionKind::Play:
            actions_open_ = false;
            // Pressing it again on the same message stops it, which is what
            // the row is for while it is playing.
            if (audio_play_id_ == message.id) {
                stop_playback();
                return;
            }
            audio_play_id_ = message.id;
            audio_download_id_ = 0;
            audio_error_.clear();
            return;
        case ActionKind::Transcribe:
            actions_open_ = false;
            action.type = UiActionType::TranscribeAudio;
            // The controller answers in words when the account is not Premium,
            // and that sentence is the whole point of the row.
            notice_listen_until_ms_ = now_ms() + 4000;
            break;
        case ActionKind::Reveal:
            actions_open_ = false;
            show_spoilers_ = !show_spoilers_;
            return;
        case ActionKind::Link: {
            actions_open_ = false;
            const std::vector<MessageLink> message_urls = message_links(message);
            if (item.index < message_urls.size()) {
                follow_link(message_urls[item.index]);
            }
            return;
        }
        case ActionKind::Forward:
            // A destination is needed first, so this opens a screen rather
            // than sending anything.
            forward_open();
            return;
        // Retry and Drop are handled above, before the server-id guard.
        case ActionKind::Drop:
        case ActionKind::Retry:
            return;
        case ActionKind::Reply: {
            // A reply is an ordinary send that remembers what it answers.
            actions_open_ = false;
            compose_text(message_id);
            return;
        }
        case ActionKind::React:
            // A choice, not a fixed thumbs-up. The set comes from the server;
            // asked for the first time the picker opens, because until then
            // nobody needs it. The common ten stand in until the answer lands.
            actions_open_ = false;
            reaction_pick_ = true;
            reaction_cursor_ = 0;
            reaction_message_ = message_id;
            // Asked again on a later opening if the answer never came — the
            // controller refuses the request while offline or under a flood
            // wait, and it refuses in silence. Never more than once every
            // fifteen seconds, so a refusal cannot turn into a spin.
            if (model_.available_reactions.empty() &&
                now_ms() >= reactions_asked_ms_) {
                reactions_asked_ms_ = now_ms() + 15000;
                queue(UiActionType::LoadAvailableReactions);
            }
            return;
        case ActionKind::EditHistory:
            actions_open_ = false;
            ayu_views::show_versions(message, keep_alive_);
            return;
        case ActionKind::Edit:
            // Through this client's own keyboard, not `swkbd`. The system one
            // returns a string, and an edit carries `message_entities` — bold,
            // a spoiler, a premium emoji — so correcting a typo through it
            // would silently strip every one of them.
            actions_open_ = false;
            compose_edit(index);
            return;
        case ActionKind::Delete:
            action.type = UiActionType::DeleteConfirmedMessage;
            // "This message can no longer be deleted" is Telegram's answer for
            // someone else's message outside the window, and that sentence is
            // the whole of what the reader needs.
            notice_listen_until_ms_ = now_ms() + 3000;
            break;
    }

    pending_.push_back(std::move(action));
    actions_open_ = false;
    // The message may be about to disappear; nothing should keep pointing at it.
    if (kind == ActionKind::Delete) focus_id_ = 0;
}

// The action list owns the pad while it is open, and it can now be open over
// two different screens — the conversation and the media viewer — so its
// handling lives in one place rather than being written twice.
//
// Answers false when there is nothing to own: no menu, or a menu whose message
// has no actions left (a message deleted under it, say), which also closes it.
bool Shell::actions_menu_input(std::uint64_t down) {
    if (!actions_open_) return false;
    MenuItem kinds[kMaxActions];
    const std::size_t count = available_actions(kinds);
    if (count == 0) {
        actions_open_ = false;
        return false;
    }
    if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        action_cursor_ = (action_cursor_ + 1) % count;
    }
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        action_cursor_ = (action_cursor_ + count - 1) % count;
    }
    if (down & HidNpadButton_A) {
        perform_action(kinds[std::min(action_cursor_, count - 1)]);
    }
    if (down & (HidNpadButton_B | HidNpadButton_Y)) actions_open_ = false;
    return true;
}

void Shell::draw_actions_menu() const {
    const std::size_t index = focus_index();
    if (index == kNoMessage) return;

    MenuItem kinds[kMaxActions];
    const std::size_t count = available_actions(kinds);
    if (count == 0) return;

    const tg3ds::Message& message = model_.messages[index];
    const std::vector<const tg3ds::BotButton*> buttons =
        flat_bot_buttons(message);
    // A bot button's label is its own text, not a name this file chose.
    const std::vector<MessageLink> links = message_links(message);
    const auto label = [&](const MenuItem& item) {
        if (item.kind == ActionKind::BotButton) {
            return item.index < buttons.size() ? buttons[item.index]->text
                                               : std::string{"?"};
        }
        if (item.kind == ActionKind::Link) {
            return item.index < links.size() ? links[item.index].label
                                             : std::string{"?"};
        }
        return std::string{action_label(item.kind)};
    };

    const Layout lay = layout();
    const float row_h = 36.0f;
    const float pad = 8.0f;
    // Frame 02 heads this panel with the button that opened it. A menu that
    // appears out of nowhere is a menu nobody knows how to summon again.
    const std::string heading = tr("Y  ·  ДЕЙСТВИЯ", "Y  ·  ACTIONS");
    const float head_h = 30.0f;
    float widest = d::measure(t::type::kLabel, heading, d::Face::Bold);
    for (std::size_t i = 0; i < count; ++i) {
        widest = std::max(widest, d::measure(t::type::kPreview, label(kinds[i])));
    }
    widest = std::min(widest, lay.pane_w * 0.62f);
    const float panel_w = widest + t::metric::kPadding * 2.0f + 24.0f;
    const float panel_h =
        static_cast<float>(count) * row_h + pad * 2.0f + head_h;
    // Against the right edge of the conversation, where the focused message is
    // and where the thumb already is.
    const float panel_x =
        lay.pane_x + lay.pane_w - panel_w - t::metric::kPadding;
    const float panel_y =
        std::max(lay.body_top, lay.body_bottom - panel_h - t::metric::kPadding);

    // The mockups' top elevation: an ambient shadow, a hairline, then the
    // panel. On this ground elevation is an edge plus darkness, never a stack.
    d::rounded(panel_x - 3.0f, panel_y - 1.0f, panel_w + 6.0f, panel_h + 8.0f,
               11.0f, t::Color{0x00, 0x00, 0x00, 0x55});
    d::rounded(panel_x, panel_y, panel_w, panel_h, 8.0f, t::kCrust);
    d::ring(panel_x, panel_y, panel_w, panel_h, 8.0f, 1.0f, t::kSurface1);

    d::text(panel_x + t::metric::kPadding + 8.0f,
            panel_y + (head_h - t::type::kLabel) / 2.0f, t::type::kLabel,
            t::kOverlay0, heading, d::Face::Bold);

    for (std::size_t i = 0; i < count; ++i) {
        const float row_y =
            panel_y + head_h + pad + static_cast<float>(i) * row_h;
        touch_region(panel_x, row_y, panel_w, row_h, Touch::ActionRow, i);
        const bool chosen = i == action_cursor_;
        if (chosen) {
            d::rounded(panel_x + 5.0f, row_y + 2.0f, panel_w - 10.0f,
                       row_h - 4.0f, 6.0f, t::kOutgoing);
            d::ring(panel_x + 5.0f, row_y + 2.0f, panel_w - 10.0f, row_h - 4.0f,
                    6.0f, 2.0f, t::kMauve);
        }
        d::text(panel_x + t::metric::kPadding + 8.0f,
                row_y + (row_h - t::type::kPreview) / 2.0f - 1.0f,
                t::type::kPreview, chosen ? t::kText : t::kSubtext1,
                d::elide(t::type::kPreview, label(kinds[i]), widest));
    }
}

void Shell::handle_input(std::uint64_t down, std::uint64_t) {
    // The lock comes before the exit question only in the sense that it is
    // checked second: a locked console must still be quittable.
    if (locked_ || passcode_stage_ != 0) {
        if (!exit_confirm_) {
            (void)passcode_input(down);
            return;
        }
    }

    // The button overlay sits over everything and answers B or minus.
    if (help_open_) {
        if (down & (HidNpadButton_B | HidNpadButton_Minus | HidNpadButton_A)) {
            help_open_ = false;
        }
        return;
    }
    if ((down & HidNpadButton_Minus) && help_available()) {
        help_open_ = true;
        return;
    }

    // A call is the whole screen and the whole pad while it is up.
    if (showing_call() && !exit_confirm_) {
        (void)call_input(down);
        return;
    }
    // Recording owns the pad: a press anywhere else while a microphone is
    // running would be a message sent by accident.
    if (voice_open_ && !exit_confirm_) {
        (void)voice_input(down);
        return;
    }
    if (transcript_open_ && !exit_confirm_) {
        (void)transcript_input(down);
        return;
    }
    if (reaction_pick_ && !exit_confirm_) {
        (void)reaction_input(down);
        return;
    }
    if (link_open_ && !exit_confirm_) {
        (void)link_input(down);
        return;
    }
    if (forward_open_ && !exit_confirm_) {
        (void)forward_input(down);
        return;
    }
    if (profile_open_ && !exit_confirm_) {
        (void)profile_input(down);
        return;
    }
    if (chat_menu_open_ && !exit_confirm_) {
        (void)chat_menu_input(down);
        return;
    }

    // Asked before anything else on this screen, and answered before the chat
    // menu underneath can see the press.
    if (delete_chat_confirm_) {
        if (down & HidNpadButton_A) {
            delete_chat_confirm_ = false;
            chat_menu_open_ = false;
            std::size_t index = model_.dialogs.size();
            for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
                if (model_.dialogs[i].id != delete_chat_id_) continue;
                index = i;
                break;
            }
            if (index < model_.dialogs.size()) {
                UiAction action;
                action.type = UiActionType::DeleteChat;
                // Both, because the list reorders under a delete that cannot
                // be taken back.
                action.dialog_index = index;
                action.dialog_id = delete_chat_id_;
                action.value = delete_chat_both_ ? 1 : 0;
                pending_.push_back(std::move(action));
                notice_listen_until_ms_ = now_ms() + 3000;
            }
            delete_chat_id_ = 0;
        }
        if (down & (HidNpadButton_B | HidNpadButton_Plus)) {
            delete_chat_confirm_ = false;
            delete_chat_id_ = 0;
        }
        return;
    }

    if (logout_confirm_) {
        if (down & HidNpadButton_A) {
            logout_confirm_ = false;
            settings_open_ = false;
            queue(UiActionType::Logout);
            // The controller refuses while anything is still in the outbox —
            // "Message still sending · Wait for delivery before logging out" —
            // and that sentence is the whole explanation, so it is shown.
            notice_listen_until_ms_ = now_ms() + 2500;
        }
        if (down & (HidNpadButton_B | HidNpadButton_Plus)) {
            logout_confirm_ = false;
        }
        return;
    }

    if (exit_confirm_) {
        if (down & HidNpadButton_A) exit_requested_ = true;
        if (down & (HidNpadButton_B | HidNpadButton_Plus)) exit_confirm_ = false;
        return;
    }

    // The standalone proxy editor, reached from the login. It owns the pad
    // until B takes it back to the sign-in.
    if (proxy_screen_open_) {
        (void)proxy_input(down);
        return;
    }

    // Before anything else on the login screen: there is no chat list to press
    // B on, and the settings behind `+` need an account. Without this the only
    // way out of a QR wait or a cloud-password prompt was the home button.
    if (showing_login() || showing_startup()) {
        if (down & (HidNpadButton_Plus | HidNpadButton_Minus)) {
            exit_confirm_ = true;
            return;
        }
    }

    // "+ — настройки и профиль", frame 00. Quitting used to be here; it is a
    // row of the settings now, which is where the deck puts it.
    if ((down & HidNpadButton_Plus) && !composer_.open() && !album_open_) {
        if (settings_open_) {
            settings_open_ = false;
        } else {
            settings_open();
        }
        return;
    }

    if (settings_open_) {
        (void)settings_input(down);
        return;
    }

    // The album takes the whole screen, and every button on it means what
    // frame 03c says rather than what the panes would make of it.
    if (album_open_) {
        (void)album_input(down);
        return;
    }

    // The viewer takes the whole screen, so it takes the whole pad with it.
    // Left and right stay bound to the neighbouring pictures: leafing through
    // an album is what the viewer is for.
    if (viewer_open_) {
        const std::size_t viewing = focus_index();
        const bool playing =
            viewing != kNoMessage && media::has_video(model_.messages[viewing]);

        // The whole menu, over the picture: answering, reacting and forwarding
        // are what anyone wants from a photograph they are looking at, and
        // going back to the conversation to find the same message again was
        // the long way round to all three. It is the conversation's own menu —
        // the same rows, on the same message.
        if (actions_menu_input(down)) return;

        if (down & HidNpadButton_B) {
            viewer_open_ = false;
            video::close();
            return;
        }
        // One meaning for Y everywhere: the menu of whatever has focus.
        if (down & HidNpadButton_Y) {
            MenuItem kinds[kMaxActions];
            if (available_actions(kinds) > 0) {
                actions_open_ = true;
                action_cursor_ = 0;
            }
            return;
        }
        if (playing) {
            // A clip has its own controls, and they take the buttons a
            // photograph uses for nothing: A plays, the bumpers seek, and
            // stepping to another picture is still left and right.
            if (down & HidNpadButton_A) {
                if (video::active()) {
                    video::toggle_pause();
                } else {
                    // A press is a deliberate retry, so it ignores the guard
                    // that stops the automatic attempt from repeating.
                    video_started_ = model_.messages[viewing].id;
                    video_start(viewing);
                }
            }
            if (down & HidNpadButton_R) video::seek(10.0);
            if (down & HidNpadButton_L) video::seek(-10.0);
        } else if (down & HidNpadButton_A) {
            viewer_open_ = false;
            return;
        }
        if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
            // Leaving a clip closes it: the next message is not this file, and
            // a decoder left open would keep its threads and its memory.
            video::close();
            video_started_ = 0;
            move_focus(1);
        }
        if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
            video::close();
            video_started_ = 0;
            move_focus(-1);
        }
        return;
    }

    // The composer owns the pad while it is open, and answers what the press
    // amounted to rather than acting on the conversation itself.
    // A sheet with nobody drawing it is a dead pad: the composer answers None
    // and the picker block below is not entered. It cannot happen through any
    // path here, and it costs one comparison to make sure it never can.
    if (composer_.sheet() && !picker_open_) composer_.show_sheet(false, 0);

    // The composer owns the pad **unless** the shell is drawing a sheet in its
    // panel. While the sticker or premium grid is up, the composer's own
    // handler answers None to everything — so letting it run first swallowed
    // every button and left no way out of the tab at all.
    if (composer_.open() && !composer_.sheet()) {
        apply_composer_result(composer_.handle_input(down));
        return;
    }

    // The picker also takes the whole screen and the whole pad.
    if (picker_open_) {
        if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
            move_picker_cursor(1);
        }
        if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
            move_picker_cursor(-1);
        }
        if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
            move_picker_cursor(static_cast<int>(picker_columns()));
        }
        if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
            move_picker_cursor(-static_cast<int>(picker_columns()));
        }
        // Erase, because the draft is still under this sheet and X means the
        // same thing on every screen.
        if ((down & HidNpadButton_X) && composer_.open()) composer_.backspace();

        using Tab = tg3ds::StickerPickerTab;
        // Frame 03b's strip, on L and R: letters, emoji, stickers, premium.
        if (down & HidNpadButton_L) {
            if (picker_tab_ == Tab::CustomEmoji) {
                composer_.show_sheet(true, 2);
                set_picker_tab(Tab::Recent);
            } else {
                picker_open_ = false;
                composer_.open_emoji();
            }
        }
        if ((down & HidNpadButton_R) && picker_tab_ != Tab::CustomEmoji) {
            composer_.show_sheet(true, 3);
            set_picker_tab(Tab::CustomEmoji);
        }
        // "ZL / ZR — наборы внутри вкладки": the sets, not the tabs. Premium
        // has one list of packs, so the bumpers only move inside stickers.
        if ((down & (HidNpadButton_ZR | HidNpadButton_ZL)) &&
            picker_tab_ != Tab::CustomEmoji) {
            static constexpr Tab kSets[] = {Tab::Recent, Tab::Favorites,
                                            Tab::Packs};
            int at = 0;
            for (int i = 0; i < 3; ++i) {
                if (kSets[i] == picker_tab_) at = i;
            }
            at += (down & HidNpadButton_ZR) ? 1 : 2;   // +1 or -1, modulo 3
            set_picker_tab(kSets[at % 3]);
        }
        if (down & HidNpadButton_A) {
            const bool listing_packs = picker_listing_packs();
            if (listing_packs) {
                if (picker_pack_cursor_ < picker_packs().size()) {
                    UiAction action;
                    action.type = UiActionType::OpenStickerPack;
                    // A **pack** index here, and the tab in `value` — the
                    // controller picks the list from it, so a premium-emoji
                    // pack opened under the sticker tab would be the wrong one.
                    action.dialog_index = picker_pack_cursor_;
                    action.value = static_cast<std::int32_t>(picker_tab_);
                    pending_.push_back(std::move(action));
                    picker_in_pack_ = true;
                    picker_cursor_ = 0;
                    // Another list again — the pack's own documents.
                    picker_asked_previews_.clear();
                }
            } else if (picker_cursor_ < picker_stickers().size() &&
                       picker_tab_ == tg3ds::StickerPickerTab::CustomEmoji) {
                // A premium emoji is an **entity in the text**, not a message.
                // `alt` has to be exactly what the document declares or
                // Telegram drops the entity and only the alt text arrives.
                const tg3ds::MessageMedia& chosen =
                    picker_stickers()[picker_cursor_];
                if (composer_.open() && !chosen.alt.empty()) {
                    (void)composer_.insert_custom_emoji(chosen.alt, chosen.id);
                    picker_open_ = false;
                }
            } else if (picker_cursor_ < picker_stickers().size() &&
                       !submission_pending_) {
                UiAction action;
                action.type = UiActionType::ComposeSticker;
                // A **sticker** index into the list the tab names, which is
                // why the tab travels in `value` — the controller picks the
                // list from it and would otherwise index the wrong one.
                action.dialog_index = picker_cursor_;
                action.value = static_cast<std::int32_t>(picker_tab_);
                action.topic_id = model_.active_topic_id;
                pending_.push_back(std::move(action));
                submission_pending_ = true;
                picker_open_ = false;
            }
        }
        if (down & HidNpadButton_Y) {
            if (picker_cursor_ < picker_stickers().size()) {
                UiAction action;
                action.type = UiActionType::ToggleStickerFavorite;
                action.dialog_index = picker_cursor_;
                action.value = static_cast<std::int32_t>(picker_tab_);
                pending_.push_back(std::move(action));
            }
        }
        if (down & HidNpadButton_B) {
            // Out of the pack first, then out of the sheet — which hands the
            // panel back to the keys rather than closing the composer.
            if (picker_in_pack_) {
                picker_in_pack_ = false;
                picker_cursor_ = 0;
            } else {
                // "B — вернуться к буквам", frame 03b.
                picker_open_ = false;
                composer_.show_sheet(false, 0);
            }
        }
        return;
    }

    if (showing_login() || showing_startup()) {
        const bool wants_password =
            model_.phase == tg3ds::AppPhase::AuthPassword ||
            model_.phase == tg3ds::AppPhase::AuthPasswordLoading;

        // Y is the proxy, on every sign-in screen: in a network where
        // Telegram is blocked nothing else here can work without it.
        if (down & HidNpadButton_Y) {
            proxy_load_draft();
            proxy_screen_open_ = true;
            proxy_cursor_ = 0;
            return;
        }
        if (wants_password && (down & HidNpadButton_A)) {
            // Two-step verification. The password never reaches the model or
            // this object: it goes straight into the action and is dispatched.
            std::string password;
            const keyboard::Prompt prompt{
                "Облачный пароль", "Пароль двухэтапной проверки", {}, true, 256};
            if (keyboard::show(prompt, password, keep_alive_) &&
                !password.empty()) {
                // The login can move on while the keyboard is up (a dropped
                // connection, a fresh code). A password typed for a form that
                // is no longer there must not be submitted to whatever form
                // replaced it — that is how it once arrived as a "phone".
                if (model_.phase == tg3ds::AppPhase::AuthPassword) {
                    pending_.push_back(
                        UiAction(UiActionType::SubmitLogin, 0, password));
                } else {
                    notice_ = tr("Соединение обновилось — введите пароль ещё раз",
                                 "The connection was renewed — enter the password again");
                    notice_until_ms_ = now_ms() + 5000;
                }
            }
            std::fill(password.begin(), password.end(), '\0');
            return;
        }

        // The language. Nothing else uses the bumpers on this screen, and
        // somebody who cannot read the screen cannot reach the settings to
        // change it — the account they would need is on the other side of it.
        if (down & HidNpadButton_L) choose_language(true);
        if (down & HidNpadButton_R) choose_language(false);
        // Another account. The settings — where switching lives otherwise —
        // are behind a signed-in account, so a slot whose session was closed
        // from the phone used to be a dead end: every launch reopened it.
        if ((down & (HidNpadButton_ZL | HidNpadButton_ZR)) &&
            account_slots_ > 1) {
            const int step = (down & HidNpadButton_ZR) ? 1 : -1;
            int target = -1;
            for (int i = 1; i < account_slots_; ++i) {
                const int slot =
                    ((account_ + step * i) % account_slots_ + account_slots_) %
                    account_slots_;
                if (static_cast<std::size_t>(slot) < account_list_.size() &&
                    account_list_[static_cast<std::size_t>(slot)].used) {
                    target = slot;
                    break;
                }
            }
            if (target >= 0) {
                requested_account_ = target;
                exit_requested_ = true;
            } else {
                notice_ = tr("Других аккаунтов нет", "There are no other accounts");
                notice_until_ms_ = now_ms() + 3000;
            }
            return;
        }
        // A QR login code expires on a timer, and the flow stops dead when it
        // does. One button to ask for another is the whole interaction.
        if (down & HidNpadButton_X) queue(UiActionType::RefreshLoginQr);
        // Starting the flow by hand, for every state that is not already in it.
        if ((down & HidNpadButton_A) && !is_auth_phase(model_.phase) &&
            api_configured_) {
            queue(UiActionType::StartLogin);
        }
        return;
    }

    // The columns are one grid, so the d-pad crosses between them — frame 00's
    // "Фокус по сетке". The bumpers are left for the jumps the deck gives them:
    // a page of the conversation, the next unread chat.
    if (focus_ == Focus::Conversation && !actions_open_ && !picker_open_ &&
        (down & HidNpadButton_Left)) {
        focus_ = Focus::List;
    } else if (focus_ == Focus::List && (down & HidNpadButton_Right)) {
        focus_ = Focus::Conversation;
    }

    // Minus is the "Кнопки" overlay now (see the top of this function); the
    // bar itself is switched off from the gamepad settings.

    // L and R are the chat sections, everywhere. One button, one meaning.
    if (down & HidNpadButton_R) cycle_section(1);
    if (down & HidNpadButton_L) cycle_section(-1);

    if (focus_ == Focus::List) {
        if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) move_cursor(1);
        if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) move_cursor(-1);
        // "ZL / ZR — прыжок к следующему непрочитанному", frame 01.
        if (down & HidNpadButton_ZR) jump_unread(1);
        if (down & HidNpadButton_ZL) jump_unread(-1);
        // B is "назад" everywhere, and the chat list is where back runs out of
        // screens — so here it means leaving, once confirmed.
        if (down & HidNpadButton_B) exit_confirm_ = true;
        // "Y — Прочитать · Закрепить · Архив" in frame 01; the two of those
        // this client can honour are info and mute.
        if ((down & HidNpadButton_Y) && cursor_ < model_.dialogs.size()) {
            chat_menu_open_ = true;
            chat_menu_cursor_ = 0;
        }
        if (down & HidNpadButton_A) {
            // OpenDialogAt does not clear `forum_open` when the new dialog is
            // an ordinary chat — on the 3DS it could not happen, because the
            // list and the conversation shared one screen and the topic list
            // covered it. Here the list is always live, so leaving the forum
            // has to be said out loud, or the next chat would still be treated
            // as a forum: B would go "back to topics" and every message would
            // wear a sender's name.
            if (model_.forum_open && cursor_ != model_.selected_dialog) {
                queue(UiActionType::BackToDialogs);
            }
            UiAction action;
            action.type = UiActionType::OpenDialogAt;
            action.dialog_index = cursor_;
            if (cursor_ < model_.dialogs.size()) {
                action.dialog_id = model_.dialogs[cursor_].id;
            }
            pending_.push_back(std::move(action));
            focus_ = Focus::Conversation;
            conversation_scroll_ = 0.0f;
            focus_id_ = 0;
        }
    } else if (showing_topics()) {
        // The topic cursor is the controller's, not ours: SelectForumTopicNext
        // is also what tells it to fetch the next page of topics, so a second
        // copy here would mean the list quietly stopped growing.
        if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
            queue(UiActionType::SelectForumTopicNext);
        }
        if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
            queue(UiActionType::SelectForumTopicPrevious);
        }
        if (down & HidNpadButton_A) {
            queue(UiActionType::OpenForumTopic);
            conversation_scroll_ = 0.0f;
            focus_id_ = 0;
        }
        if (down & HidNpadButton_B) {
            // Leaves the forum entirely: the controller's BackToDialogs does
            // exactly that while a forum is open.
            queue(UiActionType::BackToDialogs);
            focus_ = Focus::List;
        }
    } else {
        // Frame 02: "фокус стоит на сообщении". The d-pad walks the messages
        // and the view follows the focus; the bumpers turn whole pages, which
        // is what the deck binds them to in a conversation.
        const Layout pane = layout();
        const float page =
            std::max(t::type::kBody * 4.0f,
                     pane.body_bottom - pane.body_top - t::type::kBody * 2.0f);
        if (!actions_open_) {
            if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
                move_focus(1);
            }
            if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
                move_focus(-1);
            }
            if (down & HidNpadButton_ZL) {
                conversation_scroll_ += page;
            }
            if (down & HidNpadButton_ZR) {
                conversation_scroll_ = std::max(0.0f, conversation_scroll_ - page);
            }
        }
        // The action list owns the pad while it is open.
        if (actions_menu_input(down)) return;

        // "Сообщение — нажмите A", frame 02. One meaning: A writes. Opening a
        // photograph and uncovering a spoiler are rows of the Y menu, which is
        // what Y means everywhere — the menu of whatever has focus.
        if ((down & HidNpadButton_A) && model_.can_compose) compose_text(0);
        // Stickers have no shortcut here on purpose: frame 03b puts them in
        // the keyboard's own third tab. A opens the keyboard, ☺ opens the
        // panel, R reaches the stickers — the deck's own three steps.
        //
        // X is the album, which is what frame 02 draws on it: the
        // "⊕ Альбом консоли · X" chip beside the message line. A channel
        // nobody may post in says so rather than swallowing the press.
        if (down & HidNpadButton_X) {
            if (model_.can_compose) {
                album_open();
            } else {
                notice_ = tr("Сюда нельзя отправлять", "You cannot post here");
                notice_until_ms_ = now_ms() + 5000;
            }
        }
        // The right stick's click, which nothing else uses. Every face button
        // and both shoulders already mean something on this screen and mean it
        // on every other one, so a new action either takes one of the two free
        // clicks or breaks the contract frame 00 sets out.
        if (down & HidNpadButton_StickR) {
            voice_start();
            return;
        }
        // One meaning for Y, on every screen: the menu of whatever has focus.
        // It no longer doubles as "write" when nothing is focused — that is A,
        // and a button that means two things depending on invisible state is
        // exactly what frame 00 forbids.
        if (down & HidNpadButton_Y) {
            MenuItem kinds[kMaxActions];
            if (available_actions(kinds) > 0) {
                actions_open_ = true;
                action_cursor_ = 0;
            }
        }
        if (down & HidNpadButton_B) {
            focus_id_ = 0;
            actions_open_ = false;
            if (model_.forum_open) {
                // One step out, to the topic list — not out of the group. Two
                // presses still reach the chat list, which is the behaviour the
                // breadcrumb implies.
                queue(UiActionType::BackToForumTopics);
                conversation_scroll_ = 0.0f;
            } else {
                queue(UiActionType::BackToDialogs);
                focus_ = Focus::List;
            }
        }
    }
}

// What a composer key amounted to, whether it was pressed on the pad or tapped
// on the screen. One place, so the two can never drift apart.
void Shell::apply_composer_result(Composer::Result result) {
    switch (result) {
        case Composer::Result::Send: submit_composer(); break;
        case Composer::Result::Close:
            composer_.close();
            editing_message_id_ = 0;
            break;
        case Composer::Result::Stickers:
            composer_.show_sheet(true, 2);
            picker_open_ = true;
            // The strip's third cell always opens on its first set; the sets
            // inside it are the bumpers' job, as frame 03b says.
            set_picker_tab(tg3ds::StickerPickerTab::Recent);
            break;
        case Composer::Result::PremiumEmoji:
            composer_.show_sheet(true, 3);
            picker_open_ = true;
            set_picker_tab(tg3ds::StickerPickerTab::CustomEmoji);
            break;
        case Composer::Result::None: break;
    }
}

void Shell::compose_text(std::int32_t reply_to) {
    if (!model_.chat_open || !model_.can_compose) return;
    // One send in flight at a time. The controller would reject the second
    // anyway, but a second composer over the first is the confusing part.
    if (submission_pending_) return;
    composer_.begin(reply_to);
}

void Shell::compose_edit(std::size_t message_index) {
    if (message_index >= model_.messages.size()) return;
    if (submission_pending_) return;
    const tg3ds::Message& message = model_.messages[message_index];
    if (message.id <= 0 || message.id > 0x7FFFFFFF) return;

    // The message's own formatting, carried into the editor. `MessageEntity`
    // and `DraftEntity` are the same record under two names — both in UTF-16,
    // which is the coordinate system Telegram counts in — so this is a rename,
    // not a conversion, and nothing can drift.
    std::vector<tg3ds::ui::DraftEntity> entities;
    entities.reserve(message.entities.size());
    for (const tg3ds::MessageEntity& entity : message.entities) {
        tg3ds::ui::DraftEntity draft;
        draft.kind = entity.kind;
        draft.offset = entity.offset;
        draft.length = entity.length;
        draft.alt = entity.data;
        draft.document_id = entity.related_id;
        draft.collapsed = entity.collapsed;
        entities.push_back(std::move(draft));
    }

    editing_message_id_ = static_cast<std::int32_t>(message.id);
    composer_.begin_edit(message.text, entities);
}

void Shell::submit_composer() {
    if (composer_.text().empty()) return;

    // An edit and a send are the same panel and the same text; only the action
    // differs — and which field the entities travel in, which is the trap the
    // application layer warns about.
    if (editing_message_id_ != 0) {
        if (model_.selected_dialog >= model_.dialogs.size()) return;
        UiAction edit;
        edit.type = UiActionType::EditConfirmedMessage;
        // `history_action_matches` in full: the dialog **index**, its id, the
        // live topic, and the message in `value`.
        edit.dialog_index = model_.selected_dialog;
        edit.dialog_id = model_.dialogs[model_.selected_dialog].id;
        edit.topic_id = model_.forum_open ? model_.active_topic_id : 0;
        edit.value = editing_message_id_;
        edit.draft = composer_.text();
        // `message_entities`, not `entities`: the first is what an edit
        // carries and the second is for a new send. The wrong one drops every
        // bit of formatting the message had.
        edit.message_entities.reserve(composer_.entities().size());
        for (const tg3ds::ui::DraftEntity& draft : composer_.entities()) {
            tg3ds::MessageEntity entity;
            entity.kind = draft.kind;
            entity.offset = draft.offset;
            entity.length = draft.length;
            entity.data = draft.alt;
            entity.related_id = draft.document_id;
            entity.collapsed = draft.collapsed;
            edit.message_entities.push_back(std::move(entity));
        }
        pending_.push_back(std::move(edit));
        editing_message_id_ = 0;
        composer_.close();
        return;
    }

    UiAction action;
    action.type = UiActionType::Compose;
    action.draft = composer_.text();
    // **The entities travel with the text.** This is the whole reason the
    // composer exists: bold, italic, monospace, a spoiler and a premium emoji
    // are `DraftEntity` records with UTF-16 offsets, and dropping them here
    // would send the message as flat characters.
    action.entities = composer_.entities();
    action.reply_to_message_id = composer_.reply_to();
    // Compose ignores dialog_index entirely — the controller sends into the
    // dialog it already has open, so only the topic has to travel.
    action.topic_id = model_.active_topic_id;
    pending_.push_back(std::move(action));
    submission_pending_ = true;
    composer_.close();
}

// Every action that takes the "one send in flight" latch. Setting and clearing
// go through this same predicate on purpose: they used to be two lists, they
// drifted the moment forwarding was added, and a single forward then latched
// the client shut — no message, no sticker, no album, no second forward, until
// a restart. The contract's own warning is "двойная отправка или вечная
// блокировка", and this is the second half of it.
namespace {

bool submits(UiActionType type) {
    return type == UiActionType::Compose ||
           type == UiActionType::ComposeAttachment ||
           type == UiActionType::ComposeVoice ||
           type == UiActionType::ComposeSticker ||
           type == UiActionType::ForwardConfirmedMessage;
}

}  // namespace

void Shell::complete_action(const UiAction& action, bool accepted) {
    if (action.type == UiActionType::ForwardConfirmedMessage) {
        // `accepted` is `durable_submission_serial` having moved, which is the
        // only acknowledgement a send gets. False means the controller
        // discarded it — including the two paths that discard it in silence.
        sporegram::log::line(accepted ? "forward: accepted"
                                      : "forward: REFUSED");
    }
    if (!submits(action.type)) return;

    submission_pending_ = false;
    if (!accepted) return;   // keep the draft; the user can retry or edit it

    draft_.clear();
    // …and the composer's own text, which is the copy that actually comes back
    // when the keyboard is opened again. Clearing only the shell's copy left
    // the sent message sitting in the panel, to be deleted by hand before the
    // next one could be written. Not in `close()`: a refused send must keep
    // its text, and close happens before the answer is known.
    if (action.type == UiActionType::Compose) composer_.clear_draft();
    // A send that lands below the fold is a send the user cannot see. Return to
    // the newest message, which is what sending one means.
    conversation_scroll_ = 0.0f;

    // One attachment at a time, so the next of a multi-shot send goes out only
    // now that this one is accepted.
    if (action.type == UiActionType::ComposeAttachment) album_send_next();
}

void Shell::pump() {
    // Decoding progresses here rather than during drawing: one job per call,
    // and the cache declines to queue work while the worker is busy.
    tg3ds::ui::pump_avatar_cache();

    // Earlier history, when the view has reached the top of what is loaded.
    // Gated on the model's own flags: the controller fetches one page at a time
    // and says so, and asking again while a page is in flight queues duplicates.
    // The reached-top condition holds for every frame of a page request, so
    // only the request itself is worth recording — the condition was noisy
    // enough to bury everything else in the log.
    if (reached_history_top_ && model_.chat_open && !model_.history_loading &&
        !model_.history_complete) {
        note("requesting older messages");
        queue(UiActionType::LoadOlderMessages);
        reached_history_top_ = false;
    }

    // What is on screen, so the controller knows which thumbnails to fetch.
    // Unlike the scroll clamp, this one *wants* the previous frame's list:
    // pump() runs before drawing, and what was visible a frame ago is exactly
    // what is worth prefetching for the frame about to be drawn.
    //
    // Sent only when it changes. The action is dropped in silence unless the
    // dialog and topic match the open conversation, so both are read from the
    // model here rather than remembered from when the chat was opened.
    if (model_.chat_open && model_.selected_dialog < model_.dialogs.size() &&
        visible_dialog_ == model_.dialogs[model_.selected_dialog].id) {
        if (visible_ != published_visible_) {
            published_visible_ = visible_;
            UiAction action;
            action.type = UiActionType::SetMediaViewport;
            action.account_id = model_.account_id;
            action.dialog_id = model_.dialogs[model_.selected_dialog].id;
            action.topic_id = model_.active_topic_id;
            action.message_ids = visible_;
            pending_.push_back(std::move(action));
        }
    } else if (!published_visible_.empty()) {
        published_visible_.clear();
    }

    // The viewer opens on the thumbnail it already has and asks for the full
    // picture behind it. `dialog_index` carries a *message* index for this
    // action, which is why it is resolved here and not when the button was
    // pressed: a page of older history arriving shifts every index along.
    const std::size_t viewing = focus_index();
    if (viewer_open_ && viewing == kNoMessage) {
        viewer_open_ = false;
        video::close();
    }
    // The decoder holds threads, a scaler and a texture; nothing but the
    // viewer has any use for them.
    // …unless speech is being listened to, which uses the same player with no
    // picture and no viewer. Closing it here is what would stop a voice
    // message a frame after it started.
    if (!viewer_open_ && audio_play_id_ == 0 && video::active()) {
        video::close();
    }
    if (!viewer_open_) {
        // Cleared on close so reopening a picture that failed tries again.
        download_requested_ = 0;
        video_started_ = 0;
    } else {
        const tg3ds::Message& message = model_.messages[viewing];
        using S = tg3ds::MediaTransferState;
        const bool in_hand = message.media.transfer_state == S::Ready ||
                             message.media.transfer_state == S::Downloading ||
                             message.media.transfer_state == S::Queued;
        if (!in_hand && download_requested_ != message.id) {
            download_requested_ = message.id;
            UiAction action;
            action.type = UiActionType::DownloadMedia;
            action.dialog_index = viewing;
            pending_.push_back(std::move(action));
            note("full photo requested");
        }

        // A clip whose file has just landed starts playing by itself. Without
        // this the download reached a hundred percent and stopped there: the
        // only thing that opened the player was a button press, and by the
        // time the file existed nobody was pressing anything.
        if (media::has_video(message) && !video::active() &&
            video_started_ != message.id && media::video_ready(message)) {
            video_started_ = message.id;
            video_start(viewing);
        }
    }

    // Diagnostic. Written only when the answer changes, which is a handful of
    // lines per run — a note per frame was what buried the log last time.
    // It answers, in order, the three questions a missing picture raises: are
    // the photographs in the model at all, did a thumbnail arrive, and did it
    // decode.
    if (trace_) {
        std::string report;
        if (model_.chat_open) {
            std::size_t photos = 0;
            const tg3ds::Message* newest = nullptr;
            for (const tg3ds::Message& message : model_.messages) {
                if (message.media.kind != tg3ds::MediaKind::Photo) continue;
                ++photos;
                newest = &message;
            }
            report = "media: " + std::to_string(model_.messages.size()) +
                     " messages, " + std::to_string(photos) + " photos, " +
                     std::to_string(visible_.size()) + " visible ids";
            if (newest != nullptr) {
                report += " | newest id " + std::to_string(newest->id) +
                          " thumb " +
                          std::to_string(newest->media.thumbnail.size()) +
                          "B " + std::to_string(newest->media.width) + "x" +
                          std::to_string(newest->media.height) + " state " +
                          std::to_string(static_cast<int>(
                              newest->media.transfer_state)) +
                          " ttl " + std::to_string(newest->media.ttl_seconds) +
                          " size " + std::to_string(newest->media.size);
            }
            // Stickers, which are three formats behind one name and whose
            // failures all look the same on screen.
            std::size_t stickers = 0;
            const tg3ds::Message* newest_sticker = nullptr;
            for (const tg3ds::Message& message : model_.messages) {
                if (message.media.kind != tg3ds::MediaKind::Sticker) continue;
                ++stickers;
                newest_sticker = &message;
            }
            if (stickers > 0) {
                report += " | " + std::to_string(stickers) + " stickers";
                if (newest_sticker != nullptr) {
                    report += ", newest " +
                              media::sticker_note(newest_sticker->media);
                }
            }
            if (picker_open_) {
                const std::vector<tg3ds::MessageMedia>& list =
                    picker_stickers();
                report += " | picker tab " +
                          std::to_string(static_cast<int>(picker_tab_)) + " " +
                          std::to_string(list.size()) + " entries";
                if (picker_cursor_ < list.size()) {
                    report += ", chosen " +
                              media::sticker_note(list[picker_cursor_]);
                }
            }
            if (!media::last_decode_note().empty()) {
                report += " | decode: " + media::last_decode_note();
            }
        }
        if (report != media_report_) {
            media_report_ = report;
            if (!report.empty()) note(report);
        }

        // The animation state goes on a timer, not on change: the frame number
        // inside it moves every frame, so change-detection would put a line on
        // the card sixty times a second — each one flushed — and the logging
        // would become the very stall it was meant to explain.
        if (model_.chat_open && ++report_tick_ % 30 == 0) {
            note("anim: " + media::animation_note());
        }
    }

    // A static sticker on screen with no image of any kind. One request at a
    // time, and each message asked at most once: `request_media_download` is an
    // explicit request, and repeating it would preempt the automatic scan on
    // every frame.
    if (model_.chat_open && !viewer_open_ && sticker_download_ == 0) {
        for (const std::int64_t id : visible_) {
            const auto found = std::find_if(
                model_.messages.begin(), model_.messages.end(),
                [id](const tg3ds::Message& message) { return message.id == id; });
            if (found == model_.messages.end()) continue;
            if (!media::needs_sticker_download(*found)) continue;
            if (std::find(sticker_asked_.begin(), sticker_asked_.end(), id) !=
                sticker_asked_.end()) {
                continue;
            }
            // Bounded: a long session should not grow this without limit, and
            // forgetting the oldest entry only risks one repeated request.
            if (sticker_asked_.size() >= 128) sticker_asked_.erase(
                sticker_asked_.begin());
            sticker_asked_.push_back(id);
            sticker_download_ = id;

            UiAction action;
            action.type = UiActionType::DownloadMedia;
            action.dialog_index = static_cast<std::size_t>(
                found - model_.messages.begin());
            pending_.push_back(std::move(action));
            note("static sticker requested");
            break;
        }
    }
    if (sticker_download_ != 0) {
        // Released when that message stops waiting, either way.
        const auto found = std::find_if(
            model_.messages.begin(), model_.messages.end(),
            [this](const tg3ds::Message& message) {
                return message.id == sticker_download_;
            });
        if (found == model_.messages.end() ||
            !media::needs_sticker_download(*found) ||
            found->media.transfer_state == tg3ds::MediaTransferState::Failed) {
            sticker_download_ = 0;
        }
    }

    // The picker's selection is the one document the application layer will
    // fetch: maybe_request_sticker_preview looks at exactly one id and only
    // downloads animated stickers. So the request follows the cursor, once per
    // move rather than once per frame.
    if (picker_open_) {
        // One document at a time is all `maybe_request_sticker_preview` will
        // take, so the request walks the cells on screen: the cursor's first,
        // then whichever visible one still has no file. The grid fills in
        // instead of showing a single picture under the finger.
        const std::vector<tg3ds::MessageMedia>& stickers = picker_stickers();
        // Two seconds is long enough for a round trip and short enough that a
        // grid fills while it is being looked at.
        const std::uint64_t retry_after = now_ms() - 2000;
        const auto already_asked = [this, retry_after](std::int64_t id) {
            for (const auto& asked : picker_asked_previews_) {
                if (asked.first == id) return asked.second > retry_after;
            }
            return false;
        };
        std::int64_t wanted = 0;
        if (picker_cursor_ < stickers.size() &&
            !media::has_sticker_picture(stickers[picker_cursor_]) &&
            !already_asked(stickers[picker_cursor_].id)) {
            wanted = stickers[picker_cursor_].id;
        }
        if (wanted == 0) {
            for (const std::int64_t id : picker_visible_) {
                const auto found = std::find_if(
                    stickers.begin(), stickers.end(),
                    [id](const tg3ds::MessageMedia& media) {
                        return media.id == id;
                    });
                if (found != stickers.end() &&
                    !media::has_sticker_picture(*found) && !already_asked(id)) {
                    wanted = id;
                    break;
                }
            }
        }
        if (wanted != 0) {
            picker_previewed_ = wanted;
            // Asked once. A document the controller cannot fetch — no file
            // reference, over the size limit, a format it refuses — would
            // otherwise be asked for again on the very next frame, and being
            // first in the list it would keep its turn for ever.
            bool refreshed = false;
            for (auto& asked : picker_asked_previews_) {
                if (asked.first != wanted) continue;
                asked.second = now_ms();
                refreshed = true;
                break;
            }
            if (!refreshed) {
                picker_asked_previews_.emplace_back(wanted, now_ms());
                if (picker_asked_previews_.size() > 512) {
                    picker_asked_previews_.erase(
                        picker_asked_previews_.begin());
                }
            }
            UiAction action;
            action.type = UiActionType::PreviewSticker;
            action.account_id = model_.account_id;
            action.document_id = wanted;
            pending_.push_back(std::move(action));
        }
    } else if (picker_previewed_ != 0) {
        picker_previewed_ = 0;
        // Cleared with the picker: reopening it is a deliberate retry, and a
        // pack that failed once because the connection was down should not
        // stay blank for the rest of the run.
        picker_asked_previews_.clear();
    }

    // What the controller has to say. This line exists because "This message
    // cannot be reacted to now" used to be thrown away, which made every
    // rejection look like a dead button — but it was then announcing the
    // ordinary run of things too: a chat that loaded, a reaction that worked.
    // Success needs no caption; the chat is on screen and the reaction is
    // under the message.
    //
    // A refusal does not change the phase, so the filter cannot be the phase.
    // It is **time**: only a sentence that arrives right after a button that
    // can be refused is an answer to that button. Everything else is the
    // controller narrating its own housekeeping.
    const bool listening =
        notice_listen_until_ms_ != 0 && now_ms() < notice_listen_until_ms_;
    const bool failing = model_.phase == tg3ds::AppPhase::Error ||
                         model_.phase == tg3ds::AppPhase::NetworkUnavailable;
    if ((listening || failing) && !model_.status.empty()) {
        const std::string sentence = model_.detail.empty()
                                         ? model_.status
                                         : model_.status + " · " + model_.detail;
        if (sentence != notice_) {
            notice_ = sentence;
            notice_until_ms_ = now_ms() + 5000;
        }
    }

    // The notification sound. The model has no "a message arrived" event, but
    // it has the unread ledger, and that is exactly what a notification is:
    // something arrived that has not been read. Counted across every chat
    // except the one on screen, whose messages are being read as they land.
    int unread_now = 0;
    for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
        if (model_.chat_open && i == model_.selected_dialog) continue;
        if (dialog_muted(model_.dialogs[i].id)) continue;
        unread_now += model_.dialogs[i].unread;
    }
    if (unread_seen_ >= 0 && unread_now > unread_seen_) sound::notify();
    unread_seen_ = unread_now;

    // Reading a chat has to be *reported*, or the unread badge stays up for
    // ever — which is exactly what it did, because nothing here ever sent
    // MarkVisibleRead. The id is the newest **incoming** message actually on
    // screen: an outgoing one is not something to be read, and the controller
    // checks that too.
    if (model_.chat_open && model_.selected_dialog < model_.dialogs.size()) {
        const std::int64_t dialog_id = model_.dialogs[model_.selected_dialog].id;
        if (read_reported_dialog_ != dialog_id) {
            read_reported_dialog_ = dialog_id;
            read_reported_ = 0;
        }
        std::int64_t newest = 0;
        for (const std::int64_t id : visible_) {
            const auto found = std::find_if(
                model_.messages.begin(), model_.messages.end(),
                [id](const tg3ds::Message& message) {
                    return message.id == id;
                });
            if (found != model_.messages.end() && !found->outgoing &&
                found->id > newest) {
                newest = found->id;
            }
        }
        // Telegram's message ids fit a 32-bit field, which is what the action
        // carries.
        if (newest > read_reported_ && newest > 0 && newest <= 0x7FFFFFFF) {
            read_reported_ = newest;
            UiAction action;
            action.type = UiActionType::MarkVisibleRead;
            action.dialog_index = model_.selected_dialog;
            action.dialog_id = dialog_id;
            action.topic_id = model_.forum_open ? model_.active_topic_id : 0;
            action.value = static_cast<std::int32_t>(newest);
            pending_.push_back(std::move(action));
        }
    }

    // The profile request waits here until the chat it belongs to is the open
    // one. Sent once: the model keeps the answer.
    if (profile_open_ && profile_dialog_ != 0 &&
        profile_requested_ != profile_dialog_ && model_.chat_open &&
        model_.selected_dialog < model_.dialogs.size() &&
        model_.dialogs[model_.selected_dialog].id == profile_dialog_) {
        profile_requested_ = profile_dialog_;
        UiAction profile;
        profile.type = UiActionType::LoadPeerProfile;
        // Every field `history_action_matches` reads, in full. The topic was
        // the one that was missing, and a missing topic is a dropped action.
        profile.dialog_index = model_.selected_dialog;
        profile.dialog_id = profile_dialog_;
        profile.topic_id = model_.forum_open ? model_.active_topic_id : 0;
        pending_.push_back(std::move(profile));
    }

    tg3ds::ui::AvatarDownloadRequest request;
    while (tg3ds::ui::take_avatar_download_request(request)) {
        UiAction action;
        action.type = UiActionType::LoadAvatar;
        action.account_id = request.key.account;
        action.dialog_id = request.key.dialog;
        action.document_id = request.key.photo;
        action.avatar_ticket = request.ticket;
        pending_.push_back(std::move(action));
    }

    // Only when the controller says there is no session — never on a timer and
    // never from account_id alone.
    //
    // account_id is 0 for the first frames of *every* run, including one that
    // has a perfectly good session still loading off the card. Starting the
    // login flow on that basis raced the session load and won, so a signed-in
    // client was sent back to the QR screen on every launch. SessionUnavailable
    // is the controller's verdict after it has actually looked.
    // Never without credentials: the controller would refuse and flip the
    // status line to "Login unavailable" over the setup screen, which explains
    // nothing and covers the text that does.
    // A session closed from another device is the same situation: there is
    // nothing to wait for but a new sign-in, and leaving the screen on
    // "Preparing…" until somebody happened to press X read as a hang.
    if ((model_.phase == tg3ds::AppPhase::SessionUnavailable ||
         model_.phase == tg3ds::AppPhase::SessionRevoked) &&
        !login_requested_ && api_configured_ && !proxy_screen_open_) {
        login_requested_ = true;
        queue(UiActionType::StartLogin);
    }
    if (model_.phase != tg3ds::AppPhase::SessionUnavailable &&
        model_.phase != tg3ds::AppPhase::SessionRevoked && !showing_login()) {
        login_requested_ = false;
    }

    // The folders, once. They change rarely and the model keeps the answer;
    // asking needs a connection, so this waits for one rather than firing at
    // startup and being refused in silence.
    if (model_.dialog_folders.empty() && model_.connected &&
        model_.account_id != 0 && now_ms() >= folders_asked_ms_) {
        // Same discipline as the reaction set: a refusal is silent, so the
        // question is put again later rather than once and never again. An
        // account with no folders at all costs one request a minute, which is
        // nothing next to the connection it is already keeping alive.
        folders_asked_ms_ = now_ms() + 60000;
        queue(UiActionType::LoadDialogFilters);
    }

    // The other half of a @username lookup: the reply, and the row it names.
    resolve_pump();
    // Speech being listened to: the file arriving, and the end of it.
    playback_pump();
    // And the answer to "what does it say".
    transcript_pump();

    // A call that changed while it was put away: an incoming one comes back to
    // the front, because a ringing telephone nobody can see is a missed call.
    if (model_.call.revision != call_revision_seen_) {
        call_revision_seen_ = model_.call.revision;
        if (model_.call.phase == tg3ds::calls::CallPhase::Incoming) {
            call_minimised_ = false;
            call_cursor_ = 0;
        }
        if (!model_.call.visible()) call_minimised_ = false;
    }

    // The recorder reports a failure through its own pump — the worker is what
    // notices a full card or a microphone unplugged mid-sentence — and the
    // controller refuses anything past ten minutes, so the screen stops there
    // by itself rather than recording into a refusal.
    if (voice_open_) {
        std::string error;
        if (!tg3ds::ui::pump_voice_recorder(error)) {
            voice_open_ = false;
            tg3ds::ui::discard_voice_recording(voice_path_);
            voice_path_.clear();
            notice_ = error.empty() ? tr("Запись прервалась",
                                         "The recording stopped")
                                    : error;
            notice_until_ms_ = now_ms() + 6000;
        } else if (tg3ds::ui::voice_recorder_elapsed_ms() >= 600000U) {
            voice_send();
        }
    }

    // Keep the cursor on a real row when the model shrinks under it, and on a
    // **drawn** one when a folder hides the row it was sitting on.
    if (!model_.dialogs.empty()) {
        if (cursor_ >= model_.dialogs.size()) {
            cursor_ = model_.dialogs.size() - 1;
        }
        if (dialog_hidden(model_.dialogs[cursor_])) {
            const std::size_t count = model_.dialogs.size();
            std::size_t landing = count;
            for (std::size_t i = cursor_; i < count; ++i) {
                if (dialog_hidden(model_.dialogs[i])) continue;
                landing = i;
                break;
            }
            for (std::size_t i = cursor_; landing == count && i > 0; --i) {
                if (dialog_hidden(model_.dialogs[i - 1])) continue;
                landing = i - 1;
            }
            if (landing < count) cursor_ = landing;
        }
    }
}

// ── The console's album, frame 03c ──────────────────────────────────────────
//
// What the frame shows and this does not, said out loud rather than quietly
// dropped: "Обрезать" needs a cropper, and "Другой чат" needs a chat picker.
// Both are their own screens. The target here is the chat that is open, which
// is how the frame is reached in the first place.

std::size_t Shell::album_columns() const {
    return 4;
}

std::vector<std::size_t> Shell::album_visible() const {
    std::vector<std::size_t> out;
    const std::vector<album::Shot>& all = album::shots();
    for (std::size_t i = 0; i < all.size(); ++i) {
        if (album_game_ != 0 && all[i].game != album_game_) continue;
        if (album_kind_ == 0 && all[i].video) continue;
        if (album_kind_ == 1 && !all[i].video) continue;
        out.push_back(i);
    }
    return out;
}

void Shell::album_open() {
    album_open_ = true;
    album_cursor_ = 0;
    album_top_ = 0;
    album_chosen_.clear();
    if (!album::scanned()) {
        // The walk reads a few thousand directory entries, so it happens once
        // and its outcome is said on screen rather than guessed at.
        (void)album::scan();
        note(album::note());
        notice_ = album::note();
        notice_until_ms_ = tg3ds::platform::monotonic_time_microseconds() / 1000 + 5000;
    }
}

void Shell::album_send() {
    if (album_chosen_.empty() || submission_pending_) return;
    album_queue_.clear();
    for (const std::string& path : album_chosen_) album_queue_.push_back(path);
    album_chosen_.clear();
    album_open_ = false;
    album::release_textures();
    // The first goes now; complete_action sends the next when this one lands.
    album_send_next();
}

void Shell::album_send_next() {
    if (album_queue_.empty() || submission_pending_) return;
    const std::string path = album_queue_.front();
    album_queue_.pop_front();

    tg3ds::app::upload::SourceFile source;
    std::string error;
    if (!tg3ds::app::upload::inspect(path, source, error)) {
        // Size and type are the app layer's rules — 64 MiB, and a real regular
        // file — so its refusal is the one worth showing.
        notice_ = "Не отправить: " + error;
        notice_until_ms_ = tg3ds::platform::monotonic_time_microseconds() / 1000 + 5000;
        album_send_next();
        return;
    }

    UiAction action;
    action.type = UiActionType::ComposeAttachment;
    action.path = path;
    // A screenshot goes as a photograph unless the frame's own switch says
    // otherwise; a clip is never a photograph.
    action.value = static_cast<std::int32_t>(
        (!album_as_file_ && source.photo) ? tg3ds::MediaKind::Photo
                                          : tg3ds::MediaKind::File);
    if (album_caption_game_) {
        // "Название игры в подписи". Only the game's name: the file name is
        // a timestamp and a digest, which says nothing to the person reading.
        for (const album::Shot& shot : album::shots()) {
            if (shot.path != path) continue;
            if (shot.game < album::games().size()) {
                action.draft = album::games()[shot.game].name;
            }
            break;
        }
    }
    action.topic_id = model_.active_topic_id;
    pending_.push_back(std::move(action));
    submission_pending_ = true;
}

bool Shell::album_input(std::uint64_t down) {
    const std::vector<std::size_t> visible = album_visible();
    const std::size_t columns = album_columns();

    if (down & HidNpadButton_B) {
        album_open_ = false;
        // Several megabytes of thumbnails, handed back the moment the screen
        // is gone — see album::release_textures for why that matters to the
        // conversation behind it.
        album::release_textures();
        return true;
    }
    // "L / R — Игра", frame 03c's own binding, in place of the sections.
    if (down & HidNpadButton_R) {
        if (!album::games().empty()) {
            album_game_ = (album_game_ + 1) % album::games().size();
            album_cursor_ = 0;
            album_top_ = 0;
        }
    }
    if (down & HidNpadButton_L) {
        if (!album::games().empty()) {
            album_game_ =
                (album_game_ + album::games().size() - 1) % album::games().size();
            album_cursor_ = 0;
            album_top_ = 0;
        }
    }
    // The kind tabs at the head of the frame.
    if (down & HidNpadButton_ZR) {
        album_kind_ = (album_kind_ + 1) % 3;
        album_cursor_ = 0;
        album_top_ = 0;
    }
    if (down & HidNpadButton_ZL) {
        album_kind_ = (album_kind_ + 2) % 3;
        album_cursor_ = 0;
        album_top_ = 0;
    }

    if (!visible.empty()) {
        const auto step = [&](int delta) {
            const int at = static_cast<int>(album_cursor_) + delta;
            if (at < 0 || at >= static_cast<int>(visible.size())) return;
            album_cursor_ = static_cast<std::size_t>(at);
        };
        if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) step(1);
        if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) step(-1);
        if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
            step(static_cast<int>(columns));
        }
        if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
            step(-static_cast<int>(columns));
        }

        // "X — выбрать несколько": the selection is a set, and A on a single
        // shot sends that one, which is the common case.
        const album::Shot& focused = album::shots()[visible[album_cursor_]];
        if (down & HidNpadButton_X) {
            const auto at = std::find(album_chosen_.begin(),
                                      album_chosen_.end(), focused.path);
            if (at != album_chosen_.end()) {
                album_chosen_.erase(at);
            } else {
                album_chosen_.push_back(focused.path);
            }
        }
        if (down & HidNpadButton_A) {
            if (album_chosen_.empty()) album_chosen_.push_back(focused.path);
            album_send();
            return true;
        }
        if (down & HidNpadButton_Y) {
            // The frame's two switches, which are what Y can honestly offer
            // here: cropping and another chat are screens of their own.
            album_as_file_ = !album_as_file_;
        }
        if (down & HidNpadButton_Minus) {
            album_caption_game_ = !album_caption_game_;
        }
    }
    if ((down & HidNpadButton_R) && !album_chosen_.empty()) album_send();
    return true;
}

void Shell::draw_album() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    // ── The head: where this is and where it is going ───────────────────────
    const float head = t::metric::kTopBarHeight + 14.0f;
    d::rect(0, 0, w, head, t::kCrust);
    d::rect(0, head - 1.0f, w, 1.0f, t::kSurface1);
    float head_x = t::metric::kPadding;
    head_x += draw_cap(head_x, head / 2.0f, "B", false, t::type::kLabel, 24.0f) +
              12.0f;
    d::text(head_x, head / 2.0f - t::type::kName * 0.66f, t::type::kName,
            t::kText, tr("Альбом консоли", "Console album"));
    head_x += d::measure(t::type::kName, tr("Альбом консоли", "Console album")) +
              14.0f;
    const std::string target =
        model_.selected_dialog < model_.dialogs.size()
            ? "→ " + model_.dialogs[model_.selected_dialog].title
            : std::string{tr("→ чат не выбран", "→ no chat chosen")};
    d::text(head_x, head / 2.0f - t::type::kPreview * 0.66f, t::type::kPreview,
            t::kMauve, d::elide(t::type::kPreview, target, w * 0.35f));

    const char* const kKinds[] = {tr("Скриншоты", "Screenshots"), tr("Видеоклипы", "Clips"),
                                             tr("Всё подряд", "Everything")};
    float chip_x = w - t::metric::kPadding;
    for (int i = 2; i >= 0; --i) {
        const float label_w = d::measure(t::type::kPreview, kKinds[i]);
        chip_x -= label_w + t::metric::kChipPadX * 2.0f + 6.0f;
        const bool active = i == album_kind_;
        if (active) {
            d::rounded(chip_x, 10.0f, label_w + t::metric::kChipPadX * 2.0f,
                       t::metric::kChipHeight, 6.0f, t::kSectionGlow);
            d::rounded(chip_x + 1.0f, 11.0f,
                       label_w + t::metric::kChipPadX * 2.0f - 2.0f,
                       t::metric::kChipHeight - 2.0f, 5.0f, t::kSection);
        }
        d::text(chip_x + t::metric::kChipPadX,
                10.0f + (t::metric::kChipHeight - t::type::kPreview) / 2.0f,
                t::type::kPreview, active ? t::kText : t::kSubtext0, kKinds[i]);
    }

    // ── Left: the games, by number of shots ─────────────────────────────────
    const float games_w = std::round(w * 0.22f);
    const float right_w = std::round(w * 0.24f);
    const float grid_x = games_w;
    const float grid_w = w - games_w - right_w;

    d::rect(0, head, games_w, h - head, t::kMantle);
    d::text(t::metric::kPadding, head + 10.0f, t::type::kMeta, t::kOverlay0,
            tr("L / R — ИГРА", "L / R — GAME"));
    float row_y = head + 34.0f;
    const std::vector<album::Game>& games = album::games();
    for (std::size_t i = 0; i < games.size() && row_y < h - 24.0f; ++i) {
        const bool active = i == album_game_;
        if (active) {
            d::rounded(6.0f, row_y - 2.0f, games_w - 12.0f, 28.0f, 6.0f,
                       t::kMauve);
            d::rounded(9.0f, row_y + 1.0f, games_w - 18.0f, 22.0f, 5.0f,
                       t::kSurface0);
        }
        const std::string count = std::to_string(games[i].count);
        const float count_w = d::measure(t::type::kMeta, count);
        d::text(14.0f, row_y + 3.0f, t::type::kPreview,
                active ? t::kText : t::kSubtext1,
                d::elide(t::type::kPreview, games[i].name,
                         games_w - 34.0f - count_w));
        d::text(games_w - 14.0f - count_w, row_y + 4.0f, t::type::kMeta,
                t::kOverlay0, count);
        touch_region(0.0f, row_y - 2.0f, games_w, 30.0f, Touch::AlbumGame, i);
        row_y += 30.0f;
    }
    d::text(10.0f, h - 20.0f, t::type::kMeta, t::kOverlay0,
            tr("по числу снимков", "by number of shots"));

    // ── Middle: the grid ────────────────────────────────────────────────────
    const std::vector<std::size_t> visible = album_visible();
    const std::vector<album::Shot>& all = album::shots();
    const std::size_t columns = album_columns();
    const float gap = 8.0f;
    const float cell_w =
        (grid_w - t::metric::kPadding * 2.0f - gap * (columns - 1)) /
        static_cast<float>(columns);
    const float cell_h = cell_w * 9.0f / 16.0f + 18.0f;
    const float grid_top = head + 34.0f;
    const auto rows_visible =
        static_cast<std::size_t>(std::max(1.0f, (h - grid_top - 10.0f) / (cell_h + gap)));

    d::text(grid_x + t::metric::kPadding, head + 10.0f, t::type::kMeta,
            t::kOverlay0,
            album_chosen_.empty()
                ? tr("Снимки хранятся на консоли, в чат уйдут копии", "The shots stay on the console; copies are sent")
                : ("Выбрано " + std::to_string(album_chosen_.size())));

    if (visible.empty()) {
        d::text(grid_x + t::metric::kPadding, grid_top + 20.0f,
                t::type::kPreview, t::kSubtext0,
                album::scanned() ? album::note()
                                 : std::string{"Альбом не прочитан"});
    }

    // The cursor's row has to stay on screen; the scroll follows it and
    // nothing else.
    const std::size_t cursor_row = columns > 0 ? album_cursor_ / columns : 0;
    std::size_t top = album_top_;
    if (cursor_row < top) top = cursor_row;
    if (cursor_row >= top + rows_visible) top = cursor_row - rows_visible + 1;
    album_top_ = top;

    for (std::size_t i = 0; i < visible.size(); ++i) {
        const std::size_t row = i / columns;
        if (row < top || row >= top + rows_visible) continue;
        const std::size_t column = i % columns;
        const float x = grid_x + t::metric::kPadding +
                        static_cast<float>(column) * (cell_w + gap);
        const float y = grid_top + static_cast<float>(row - top) * (cell_h + gap);
        const album::Shot& shot = all[visible[i]];

        const bool focused = i == album_cursor_;
        if (focused) {
            d::rounded(x - 3.0f, y - 3.0f, cell_w + 6.0f, cell_h + 6.0f, 8.0f,
                       t::kMauve);
        }
        d::rounded(x, y, cell_w, cell_h, 6.0f,
                   focused ? t::kSurface0 : t::kSurface2);
        touch_region(x, y, cell_w, cell_h, Touch::AlbumCell, i);

        const float picture_h = cell_h - 18.0f;
        if (!album::draw_thumbnail(shot, x + 2.0f, y + 2.0f, cell_w - 4.0f,
                                   picture_h)) {
            // Words again rather than U+25B6: whether a geometric-shapes
            // glyph is in the loaded faces is not worth a tofu box in a grid.
            const char* mark = shot.video ? tr("Клип", "Clip") : "…";
            d::text(x + (cell_w - d::measure(t::type::kName, mark)) / 2.0f,
                    y + (picture_h - t::type::kName) / 2.0f, t::type::kName,
                    t::kOverlay0, mark);
        }

        // The time and what it is, as the frame captions every cell.
        const std::string when = shot.name.size() >= 12
                                     ? shot.name.substr(8, 2) + ":" +
                                           shot.name.substr(10, 2)
                                     : std::string{"--:--"};
        const std::string kind = shot.video ? " · клип" : " · снимок";
        d::text(x + 6.0f, y + cell_h - 15.0f, t::type::kMeta, t::kSubtext0,
                d::elide(t::type::kMeta, when + kind, cell_w - 30.0f));

        // Its place in the selection, which is what the frame numbers.
        const auto at =
            std::find(album_chosen_.begin(), album_chosen_.end(), shot.path);
        if (at != album_chosen_.end()) {
            const std::string number =
                std::to_string(at - album_chosen_.begin() + 1);
            d::circle(x + cell_w - 14.0f, y + 14.0f, 10.0f, t::kMauve);
            d::text(x + cell_w - 14.0f - d::measure(t::type::kMeta, number) / 2.0f,
                    y + 14.0f - t::type::kMeta / 2.0f, t::type::kMeta, t::kCrust,
                    number);
        }
    }

    // ── Right: what will be sent ────────────────────────────────────────────
    const float panel_x = w - right_w;
    d::rect(panel_x, head, right_w, h - head, t::kMantle);
    d::text(panel_x + 14.0f, head + 10.0f, t::type::kMeta, t::kOverlay0,
            tr("ОТПРАВИТЬ В ЧАТ", "SEND TO CHAT"));
    d::text(panel_x + 14.0f, head + 32.0f, t::type::kPreview, t::kText,
            d::elide(t::type::kPreview,
                     model_.selected_dialog < model_.dialogs.size()
                         ? model_.dialogs[model_.selected_dialog].title
                         : std::string{"—"},
                     right_w - 28.0f));

    const auto toggle = [&](float y, const char* label, bool on) {
        d::text(panel_x + 14.0f, y, t::type::kPreview, t::kSubtext1,
                d::elide(t::type::kPreview, label, right_w - 76.0f));
        const float track_x = panel_x + right_w - 58.0f;
        d::rounded(track_x, y - 1.0f, 40.0f, 20.0f, 10.0f,
                   on ? t::kMauve : t::kSurface2);
        d::circle(track_x + (on ? 29.0f : 11.0f), y + 9.0f, 7.0f,
                  on ? t::kCrust : t::kSubtext0);
    };
    toggle(head + 70.0f, "Отправить как файл  (Y)", album_as_file_);
    toggle(head + 104.0f, "Название игры в подписи  (-)", album_caption_game_);

    const std::string send =
        album_chosen_.empty()
            ? std::string{"A — отправить снимок"}
            : ("R — отправить " + std::to_string(album_chosen_.size()));
    d::rounded(panel_x + 14.0f, h - 54.0f, right_w - 28.0f, 34.0f, 8.0f,
               album_chosen_.empty() ? t::kSurface2 : t::kMauve);
    d::text(panel_x + 14.0f +
                (right_w - 28.0f - d::measure(t::type::kPreview, send)) / 2.0f,
            h - 54.0f + (34.0f - t::type::kPreview) / 2.0f, t::type::kPreview,
            album_chosen_.empty() ? t::kSubtext0 : t::kCrust, send);

    if (!album_queue_.empty()) {
        const std::string left =
            "Осталось отправить: " + std::to_string(album_queue_.size());
        d::text(panel_x + 14.0f, h - 78.0f, t::type::kMeta, t::kOverlay0, left);
    }
}

// ── Settings, frames 06-13 ──────────────────────────────────────────────────
//
// The deck has eight sections. Four of them have nothing under the interface:
// privacy needs `account.setPrivacy`, devices need `account.getAuthorizations`,
// chat folders need Telegram's dialog filters and notifications need a Switch
// backend for `platform/notifications.hpp` — none of which exists in this tree.
// Rather than draw switches that would do nothing, this keeps the sections the
// application layer can actually serve and says as much at the foot of the
// list.

namespace {

constexpr std::size_t kSettingsSectionCount = 10;

// A settings row carries a label and a line under it. At 46 units those
// two touched — the accounts list showed it first, where a name drawn as
// an emoji stands taller than a letter does.
constexpr float kSettingsRowHeight = 60.0f;
constexpr float kSettingsRowGap = 6.0f;

const char* const kProxyFile = "sdmc:/switch/ayugram-nx/proxy.txt";

// The About page's three codes. Kept here rather than spelled into the drawing
// so the address a scanner reads and the address a person copies by hand are
// literally the same string.
struct AboutCode {
    const char* ru;          // what the code is for
    const char* en;
    const char* payload;     // what the symbol encodes, and what is printed
    const char* note_ru;     // the one thing worth saying underneath
    const char* note_en;
};
constexpr AboutCode kAboutCodes[] = {
    {"Поддержать на Boosty", "Support on Boosty", "https://boosty.to/fspores",
     "Подписка и разовый донат", "Subscription or a one-off"},
    {"USDT · сеть TRON", "USDT · TRON network",
     "TZ5kQSx4HSe8GWr9SfVunYJDofcGLtPWZ7",
     // Worth the line: USDT sent over the wrong chain to this address is gone,
     // and the address alone does not say which chain it belongs to.
     "Только TRC-20 — другая сеть потеряет перевод",
     "TRC-20 only — another network loses the transfer"},
    {"Канал автора", "The author's channel", "https://t.me/fspores",
     "Новости сборок", "Build news"},
};
constexpr std::size_t kAboutCodeCount =
    sizeof(kAboutCodes) / sizeof(kAboutCodes[0]);

// A function, not a table. A `tr()` in a namespace-scope table is evaluated
// once, during static initialisation — long before the stored preference is
// read — so the whole settings screen stayed Russian however the language was
// set. Everything here that names something now resolves when it is drawn.
const char* settings_section_label(std::size_t index) {
    switch (index) {
        case 0: return tr("Аккаунты", "Accounts");
        case 1: return tr("Прокси", "Proxy");
        case 2: return tr("Уведомления", "Notifications");
        case 3: return tr("Управление геймпадом", "Gamepad");
        case 4: return tr("Данные и память", "Data and storage");
        case 5: return tr("Оформление", "Appearance");
        case 6: return tr("Язык", "Language");
        case 7: return tr("Аккаунт", "Account");
        case 8: return "AyuGram";
        default: return tr("О программе", "About");
    }
}

using Row = Shell::SettingsRow;

const Row kSoundRows[] = {
    {"Звук уведомления", "Notification sound",
     "Короткий сигнал на системной громкости", "A short tone at the system volume",
     Row::Kind::Toggle},
};

// One row, and it is the one that works. "Курсор от левого стика" and
// "Вибрация при смене фокуса" were here too: both flipped a variable that
// nothing else ever read — `padGetStickPos` is not called anywhere and neither
// is `hidSendVibrationValues` — so they were two switches that reported a state
// they did not have. A missing setting is honest; a dead one is not.
const Row kGamepadRows[] = {
    {"Подсказки кнопок внизу экрана", "Button hints along the bottom",
     "Список всех кнопок всегда открывается «минусом»",
     "Minus always opens the list of every button",
     Row::Kind::Toggle},
};
const Row kDataRows[] = {
    {"Хранить медиа", "Keep media",
     "Скачанные файлы старше срока удаляются",
     "Downloaded files older than this are removed", Row::Kind::Choice},
    {"Очистить кэш", "Clear the cache",
     "Сообщения останутся — удалятся только скачанные файлы",
     "Messages stay — only downloaded files are removed", Row::Kind::Action},
};
// The theme row is gone with it. It offered a choice of one — the handler only
// ever looked at row 0 — and its own caption said why there is no second theme,
// which is a sentence, not a control.
const Row kLookRows[] = {
    {"Анимация стикеров и эмодзи", "Animate stickers and emoji",
     "Выключите, чтобы беречь батарею в портативе",
     "Turn off to save battery in handheld", Row::Kind::Toggle},
};
// One row, and it has to say both things it does. It was called "Раскладка
// клавиатуры", so somebody opening the section called "Язык" found only a
// keyboard setting there and concluded the language could not be changed at
// all — which is what frame 13 warns about: "Язык интерфейса и раскладка
// экранной клавиатуры меняются вместе."
const Row kLanguageRows[] = {
    {"Язык интерфейса", "Interface language",
     "Меняется вместе с раскладкой экранной клавиатуры",
     "Changes together with the on-screen keyboard layout", Row::Kind::Choice},
};
// One row per slot. Named by number rather than by who is signed in: the
// other account's name lives in its own state file and this run never opens
// it, so claiming to know it would be an invention.
const Row kAccountSlotRows[] = {
    {"Аккаунт 1", "Account 1", "", "", Row::Kind::Action},
    {"Аккаунт 2", "Account 2", "", "", Row::Kind::Action},
    {"Аккаунт 3", "Account 3", "", "", Row::Kind::Action},
    {"Аккаунт 4", "Account 4", "", "", Row::Kind::Action},
};

// AyuGram's own settings, the same switches AyuGram4A's preferences screen
// has (AyuGramPreferencesActivity), within what fits on one screen.
const Row kAyuRows[] = {
    {"Режим призрака", "Ghost mode",
     "Не отправлять прочтение, «в сети» и «печатает»",
     "Send no read receipts, no online status, no typing", Row::Kind::Toggle},
    {"Отправлять прочтение", "Send read receipts",
     "Выкл — сообщения читаются только здесь",
     "Off — messages are read on this console only", Row::Kind::Toggle},
    {"Отправлять «в сети»", "Send online status",
     "Выкл — аккаунт всегда «не в сети»",
     "Off — the account always shows as offline", Row::Kind::Toggle},
    {"Отправлять «печатает»", "Send typing status",
     "Выкл — никто не видит, что вы пишете",
     "Off — nobody sees that you are typing", Row::Kind::Toggle},
    {"Читать чат после отправки", "Read chat after sending",
     "Ответ без прочтения выдал бы вас", "Replying without reading would give you away",
     Row::Kind::Toggle},
    {"Сохранять удалённые и правки", "Keep deleted and edited messages", "", "",
     Row::Kind::Toggle},
    {"Фильтры сообщений", "Message filters", "", "", Row::Kind::Choice},
    {"Добавить фильтр", "Add a filter", "", "", Row::Kind::Action},
};

const Row kAccountRows[] = {
    {"Защита файла сессии", "Session file protection", "", "",
     Row::Kind::Action},
    {"Код-пароль при входе", "Passcode on start",
     "Четыре кнопки в любом порядке вместо цифр",
     "Four buttons in any order instead of digits", Row::Kind::Action},
    {"Выйти из аккаунта", "Sign out", "Сессия на консоли будет закрыта",
     "The session on this console will be closed", Row::Kind::Action},
};

// 0/1/2/3 = 7/30/90 days/forever, the numbering `UiPreferences` already uses.
const char* retention_label(std::uint32_t value) {
    switch (value) {
        case 0: return tr("7 дней", "7 days");
        case 1: return tr("30 дней", "30 days");
        case 2: return tr("90 дней", "90 days");
        default: return tr("Навсегда", "Forever");
    }
}

std::string bytes_label(std::int64_t bytes) {
    char buffer[32];
    if (bytes >= 1024LL * 1024LL * 1024LL) {
        std::snprintf(buffer, sizeof(buffer), "%.1f ГБ",
                      static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024LL * 1024LL) {
        std::snprintf(buffer, sizeof(buffer), "%.0f МБ",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.0f КБ",
                      static_cast<double>(bytes) / 1024.0);
    }
    return buffer;
}

}  // namespace

std::size_t Shell::settings_rows(const SettingsRow*& rows) const {
    switch (settings_section_) {
        case 1:
            // The proxy section has rows of its own, built per frame from the
            // draft (see proxy_rows); the generic table has none for it.
            rows = nullptr;
            return 0;
        case 0:
            // Built per call rather than declared: how many slots there are is
            // the entry point's business, not this file's.
            rows = kAccountSlotRows;
            return static_cast<std::size_t>(
                std::min(account_slots_,
                         static_cast<int>(sizeof(kAccountSlotRows) /
                                          sizeof(kAccountSlotRows[0]))));
        case 2:
            rows = kSoundRows;
            return sizeof(kSoundRows) / sizeof(kSoundRows[0]);
        case 3:
            rows = kGamepadRows;
            return sizeof(kGamepadRows) / sizeof(kGamepadRows[0]);
        case 4:
            rows = kDataRows;
            return sizeof(kDataRows) / sizeof(kDataRows[0]);
        case 5:
            rows = kLookRows;
            return sizeof(kLookRows) / sizeof(kLookRows[0]);
        case 6:
            rows = kLanguageRows;
            return sizeof(kLanguageRows) / sizeof(kLanguageRows[0]);
        case 7:
            rows = kAccountRows;
            return sizeof(kAccountRows) / sizeof(kAccountRows[0]);
        case 8:
            rows = kAyuRows;
            return sizeof(kAyuRows) / sizeof(kAyuRows[0]);
        default:
            // About has no rows: it is three codes and the addresses under
            // them, and `settings_input` already treats an empty section as
            // one with nothing to move a cursor through.
            rows = nullptr;
            return 0;
    }
}

// The account rows used to read "Аккаунт 2 … переключиться", which says
// neither who is in the slot nor how many slots have anybody in them. The name
// is the row now; the slot number moved to the line underneath, where it still
// answers "which of the four is this".
std::string Shell::settings_label(std::size_t row) const {
    const SettingsRow* rows = nullptr;
    const std::size_t count = settings_rows(rows);
    if (settings_section_ != 0 || rows == nullptr || row >= count) {
        return row < count && rows != nullptr ? std::string{rows[row].label()}
                                              : std::string{};
    }
    // The live model for the slot this run is in — it is more current than the
    // card on the card, which is only rewritten when the name changes.
    if (static_cast<int>(row) == account_ && !model_.account_name.empty()) {
        return model_.account_name;
    }
    if (row < account_list_.size() && account_list_[row].used &&
        !account_list_[row].name.empty()) {
        return account_list_[row].name;
    }
    if (row < account_list_.size() && account_list_[row].used) {
        // A session is there but its name was never written down — an account
        // added before the name started being recorded. Saying "empty" would
        // be worse than saying nothing about who it is.
        return tr("Аккаунт без имени", "Account, name unknown");
    }
    return tr("Пустой слот", "Empty slot");
}

std::string Shell::settings_caption(std::size_t row) const {
    const SettingsRow* rows = nullptr;
    const std::size_t count = settings_rows(rows);
    if (settings_section_ == 8 && row == 5) {
        const auto& h = ayu::history();
        return std::to_string(h.deleted_total()) + tr(" удалённых, ", " deleted, ") +
               std::to_string(h.edits_total()) + tr(" правок сохранено  ·  Y — стереть",
                                                    " edits kept  ·  Y erases them");
    }
    if (settings_section_ == 8 && row == 6) {
        return std::to_string(ayu::config().regex_filters.size()) +
               tr(" рег. выражений  ·  ←→ где действуют", " regexes  ·  left/right: where");
    }
    if (settings_section_ == 8 && row == 7) {
        const auto& filters = ayu::config().regex_filters;
        return filters.empty() ? std::string{tr("Регулярное выражение, например «реклама|#ad»",
                                                "A regular expression, e.g. \"promo|#ad\"")}
                               : std::string{tr("Последний: ", "Last: ")} + filters.back() +
                                     tr("  ·  Y — убрать его", "  ·  Y removes it");
    }
    if (settings_section_ != 0 || rows == nullptr || row >= count) {
        return row < count && rows != nullptr ? std::string{rows[row].caption()}
                                              : std::string{};
    }
    std::string line = std::string{tr("Слот ", "Slot ")} +
                       std::to_string(row + 1);
    if (static_cast<int>(row) == account_) {
        line += tr("  ·  открыт сейчас", "  ·  open now");
    } else if (row < account_list_.size() && account_list_[row].used) {
        line += tr("  ·  вход сохранён  ·  Y — удалить",
                   "  ·  signed in  ·  Y removes");
    } else {
        line += tr("  ·  здесь никого нет", "  ·  nobody here");
    }
    return line;
}

std::string Shell::settings_value(std::size_t row) const {
    switch (settings_section_) {
        case 0:
            if (static_cast<int>(row) == account_) {
                return tr("здесь", "here");
            }
            // An empty slot is an invitation to sign in, not a switch to an
            // account that is not there — and the two need different words or
            // the row promises something it cannot do.
            return row < account_list_.size() && account_list_[row].used
                       ? std::string{tr("переключиться", "switch")}
                       : std::string{tr("войти", "sign in")};
        case 2:
            return sound::enabled() ? tr("Вкл", "On") : tr("Выкл", "Off");
        case 3:
            return hints_visible_ ? tr("Вкл", "On") : tr("Выкл", "Off");
        case 4:
            if (row == 0) return retention_label(preferences_.history_retention);
            return bytes_label(model_.dialog_cache_bytes +
                               model_.media_cache_bytes);
        case 5:
            return animate_stickers_ ? tr("Вкл", "On") : tr("Выкл", "Off");
        case 6:
            return preferences_.language == 1 ? "Русский  ·  ЙЦУКЕН"
                                              : "English  ·  QWERTY";
        case 8: {
            const ayu::Config& c = ayu::config();
            const auto onoff = [](bool v) { return v ? tr("Вкл", "On") : tr("Выкл", "Off"); };
            switch (row) {
                case 0: return onoff(ayu::ghost_mode_active());
                case 1: return onoff(c.send_read_packets);
                case 2: return onoff(c.send_online_packets);
                case 3: return onoff(c.send_typing_packets);
                case 4: return onoff(c.mark_read_after_send);
                case 5: return onoff(c.save_deleted_messages && c.save_messages_history);
                case 6:
                    if (!c.regex_filters_enabled) return tr("Выкл", "Off");
                    return c.regex_filters_in_chats ? tr("Везде", "Everywhere")
                                                    : tr("Группы и каналы", "Groups & channels");
                default: return "+";
            }
        }
        default:
            if (row == 0) {
                return session_encrypted_
                           ? std::string{tr("Зашифрован", "Encrypted")}
                           : std::string{tr("Открыт", "Plain")};
            }
            if (row == 1) return passcode_hash_.empty() ? tr("Выкл", "Off") : tr("Вкл", "On");
            return model_.account_name.empty() ? std::string{"—"}
                                               : model_.account_name;
    }
}

void Shell::settings_apply_retention() {
    UiAction action;
    action.type = UiActionType::SetHistoryRetention;
    action.value = static_cast<std::int32_t>(preferences_.history_retention);
    pending_.push_back(std::move(action));
    if (!preferences_path_.empty()) {
        (void)tg3ds::ui::save_preferences(preferences_path_, preferences_);
    }
}

void Shell::settings_activate(std::size_t row, int delta) {
    switch (settings_section_) {
        case 0:
            // Asking is all this can do: the controller belongs to the entry
            // point, and only it can close one session and open another.
            if (static_cast<int>(row) != account_) {
                requested_account_ = static_cast<int>(row);
                exit_requested_ = false;
                settings_open_ = false;
                // Ending the frame loop is what starts the switch; the entry
                // point reads requested_account() when it does.
                exit_requested_ = true;
            }
            break;
        case 2:
            sound::set_enabled(!sound::enabled());
            preferences_.notification_sound = sound::enabled();
            if (!preferences_path_.empty()) {
                (void)tg3ds::ui::save_preferences(preferences_path_,
                                                  preferences_);
            }
            break;
        case 3:
            hints_visible_ = !hints_visible_;
            break;
        case 4:
            if (row == 0) {
                // Four values, cycled in the direction asked for — the deck's
                // "A берёт строку, влево-вправо перебирают значение".
                const int step = delta == 0 ? 1 : delta;
                preferences_.history_retention =
                    static_cast<std::uint32_t>(
                        (static_cast<int>(preferences_.history_retention) + 4 +
                         step) % 4);
                settings_apply_retention();
            } else {
                queue(UiActionType::ClearCachedHistory);
                notice_ = tr("Кэш очищен", "Cache cleared");
                notice_until_ms_ =
                    tg3ds::platform::monotonic_time_microseconds() / 1000 + 5000;
            }
            break;
        case 5:
            if (row == 0) {
                animate_stickers_ = !animate_stickers_;
                media::set_animation_enabled(animate_stickers_);
            }
            break;
        case 6:
            preferences_.language = preferences_.language == 1 ? 0u : 1u;
            // Frame 13: "Язык интерфейса и раскладка экранной клавиатуры
            // меняются вместе." 1 is Russian in `UiPreferences`' own
            // numbering, and 0 is English.
            set_language(preferences_.language == 1 ? Lang::Ru : Lang::En);
            if (!preferences_path_.empty()) {
                (void)tg3ds::ui::save_preferences(preferences_path_,
                                                  preferences_);
            }
            break;
        case 8: {
            ayu::Config& c = ayu::config();
            switch (row) {
                case 0: ayu::set_ghost_mode(!ayu::ghost_mode_active()); break;
                case 1: c.send_read_packets = !c.send_read_packets; break;
                case 2: c.send_online_packets = !c.send_online_packets; break;
                case 3: c.send_typing_packets = !c.send_typing_packets; break;
                case 4: c.mark_read_after_send = !c.mark_read_after_send; break;
                case 5: {
                    const bool on = !(c.save_deleted_messages && c.save_messages_history);
                    c.save_deleted_messages = on;
                    c.save_messages_history = on;
                    break;
                }
                case 6: {
                    // Off → groups & channels → everywhere, either direction.
                    int state = !c.regex_filters_enabled ? 0 : (c.regex_filters_in_chats ? 2 : 1);
                    state = (state + 3 + (delta == 0 ? 1 : delta)) % 3;
                    c.regex_filters_enabled = state != 0;
                    c.regex_filters_in_chats = state == 2;
                    break;
                }
                default: {
                    std::string pattern;
                    const keyboard::Prompt prompt{
                        tr("Новый фильтр", "New filter"),
                        tr("Регулярное выражение (ECMAScript)", "Regular expression (ECMAScript)"),
                        {}, false, 256};
                    if (keyboard::show(prompt, pattern, keep_alive_) && !pattern.empty()) {
                        const std::string error = ayu::check_pattern(pattern);
                        if (error.empty()) {
                            c.regex_filters.push_back(pattern);
                            c.regex_filters_enabled = true;
                            notice_ = tr("Фильтр добавлен", "Filter added");
                        } else {
                            notice_ = std::string{tr("Ошибка в выражении: ", "Bad expression: ")} + error;
                        }
                        notice_until_ms_ = now_ms() + 5000;
                    }
                    break;
                }
            }
            (void)ayu::save_config();
            // The open chat is rebuilt with the new filters and marks.
            queue(UiActionType::AyuSettingsChanged);
            break;
        }
        case 7:
            if (row == 0) {
                // Nothing to change here — the binding is the console's, not
                // a setting. Pressing it says why, which is the one useful
                // thing it can do.
                notice_ =
                    session_encrypted_
                        ? std::string{tr("Файл сессии зашифрован и привязан к консоли",
                                         "The session file is encrypted and bound to this console")}
                        : (std::string{tr("Файл сессии не зашифрован: ",
                                          "The session file is not encrypted: ")} +
                           (session_key_note_.empty()
                                ? std::string{tr("нет идентификатора консоли",
                                                 "no console identifier")}
                                : session_key_note_));
                notice_until_ms_ = now_ms() + 6000;
                break;
            }
            if (row == 1) {
                if (passcode_hash_.empty()) {
                    // Setting one: ask for it twice, exactly as the screen
                    // that later demands it will ask.
                    passcode_stage_ = 1;
                    passcode_entry_.clear();
                    passcode_first_.clear();
                    passcode_message_ = tr("Придумайте код", "Choose a code");
                    settings_open_ = false;
                } else {
                    // Clearing it needs the console unlocked, which it is —
                    // the settings are behind the lock.
                    passcode_salt_.clear();
                    passcode_hash_.clear();
                    (void)std::remove("sdmc:/switch/ayugram-nx/passcode.bin");
                    notice_ = tr("Код-пароль снят", "Passcode removed");
                    notice_until_ms_ = now_ms() + 5000;
                }
                break;
            }
            // Asked about, because it closes the session on Telegram's side
            // and deletes every local trace of it — the session file, the
            // runtime state, the dialog cache, the cloud drafts.
            logout_confirm_ = true;
            break;
        default:
            // About. Nothing to activate — it is read, not operated.
            break;
    }
}

void Shell::settings_open() {
    settings_open_ = true;
    settings_cursor_ = 0;
    // The proxy draft starts from what is live every time the screen opens,
    // so an abandoned edit does not linger as if it had been saved.
    proxy_load_draft();
    proxy_cursor_ = 0;
    if (!retention_sent_) {
        retention_sent_ = true;
        // "SetHistoryRetention надо отправить на старте, иначе сохранённая
        // настройка игнорируется" — the constructor reads the file, but only
        // a live controller can be told about it.
        settings_apply_retention();
        media::set_animation_enabled(animate_stickers_);
    }
}

bool Shell::settings_input(std::uint64_t down) {
    const SettingsRow* rows = nullptr;
    const std::size_t count = settings_rows(rows);

    if (down & HidNpadButton_B) {
        settings_open_ = false;
        return true;
    }
    // "L / R — соседний раздел", every settings frame's own binding.
    if (down & HidNpadButton_R) {
        settings_section_ = (settings_section_ + 1) % kSettingsSectionCount;
        settings_cursor_ = 0;
    }
    if (down & HidNpadButton_L) {
        settings_section_ =
            (settings_section_ + kSettingsSectionCount - 1) %
            kSettingsSectionCount;
        settings_cursor_ = 0;
    }
    if (settings_section_ == 1) return proxy_input(down);
    if (settings_section_ == kSettingsSectionCount - 1) {
        // About: the arrows step between the three codes rather than through
        // rows it does not have.
        if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
            about_cursor_ = (about_cursor_ + 1) % kAboutCodeCount;
        }
        if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
            about_cursor_ =
                (about_cursor_ + kAboutCodeCount - 1) % kAboutCodeCount;
        }
        return true;
    }
    if (count == 0) return true;

    if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        settings_cursor_ = (settings_cursor_ + 1) % count;
    }
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        settings_cursor_ = (settings_cursor_ + count - 1) % count;
    }
    const std::size_t row = std::min(settings_cursor_, count - 1);
    // Y on another account's row takes it off this console: its session,
    // its name card. Asked twice, because it cannot be undone from here.
    if (settings_section_ == 0 && (down & HidNpadButton_Y) &&
        static_cast<int>(row) != account_ && forget_slot_ &&
        row < account_list_.size() &&
        (account_list_[row].used || !account_list_[row].name.empty())) {
        const std::int64_t now = now_ms();
        if (forget_armed_row_ == static_cast<int>(row) &&
            now < forget_armed_until_ms_) {
            forget_slot_(static_cast<int>(row));
            account_list_[row] = AccountSlot{};
            forget_armed_row_ = -1;
            notice_ = tr("Аккаунт удалён с консоли", "Account removed from this console");
            notice_until_ms_ = now + 4000;
        } else {
            forget_armed_row_ = static_cast<int>(row);
            forget_armed_until_ms_ = now + 4000;
            notice_ = tr("Y ещё раз — удалить аккаунт с консоли",
                         "Y again to remove the account from this console");
            notice_until_ms_ = now + 4000;
        }
        return true;
    }
    // AyuGram: Y erases what a row has accumulated — the saved history, or
    // the last filter.
    if (settings_section_ == 8 && (down & HidNpadButton_Y)) {
        if (row == 5) {
            ayu::history().clear();
            notice_ = tr("Сохранённая история стёрта", "Saved history erased");
            notice_until_ms_ = now_ms() + 4000;
        } else if (row == 7 && !ayu::config().regex_filters.empty()) {
            ayu::config().regex_filters.pop_back();
            (void)ayu::save_config();
            notice_ = tr("Фильтр убран", "Filter removed");
            notice_until_ms_ = now_ms() + 4000;
        }
        return true;
    }
    if (down & HidNpadButton_A) settings_activate(row, 0);
    if (rows[row].kind == SettingsRow::Kind::Choice) {
        if (down & HidNpadButton_Right) settings_activate(row, 1);
        if (down & HidNpadButton_Left) settings_activate(row, -1);
    }
    return true;
}

// ── Proxy ────────────────────────────────────────────────────────────────────
//
// In much of the world Telegram is reachable only through a proxy, and the
// login is the first thing that needs it — so the editor is a settings section
// and, before there is any account, a screen of its own behind the login's Y.
// Everything is edited on a draft; only "Сохранить и переподключиться" writes
// the file, hands the route to the transport and restarts the connection.

namespace {

const char* proxy_type_label(tg3ds::platform::ProxyType type) {
    switch (type) {
        case tg3ds::platform::ProxyType::Socks5: return "SOCKS5";
        case tg3ds::platform::ProxyType::Http: return "HTTP";
        case tg3ds::platform::ProxyType::MtProto: return "MTProto";
        case tg3ds::platform::ProxyType::None: break;
    }
    return "—";
}

// A secret on screen is the proxy's password: the first few characters say
// which one it is, and the rest stays off a television.
std::string masked_secret(const std::string& secret) {
    if (secret.empty()) return {};
    if (secret.size() <= 6) return secret.substr(0, 2) + "…";
    return secret.substr(0, 6) + "…";
}

}  // namespace

std::string Shell::proxy_status_line() const {
    const tg3ds::platform::ProxyConfig live = tg3ds::platform::current_proxy();
    if (!live.enabled()) return tr("Без прокси", "No proxy");
    return std::string{tr("Прокси: ", "Proxy: ")} +
           tg3ds::platform::proxy_summary(live);
}

void Shell::proxy_load_draft() {
    const tg3ds::platform::ProxyConfig live = tg3ds::platform::current_proxy();
    proxy_draft_ = live;
    proxy_draft_on_ = live.enabled();
    proxy_draft_type_ = live.type != tg3ds::platform::ProxyType::None
                            ? live.type
                            : tg3ds::platform::ProxyType::MtProto;
    proxy_draft_loaded_ = true;
    proxy_dirty_ = false;
}

std::size_t Shell::proxy_rows(ProxyRowId* out) const {
    std::size_t n = 0;
    out[n++] = ProxyRowId::Enabled;
    if (proxy_draft_on_) {
        out[n++] = ProxyRowId::Type;
        out[n++] = ProxyRowId::Host;
        out[n++] = ProxyRowId::Port;
        if (proxy_draft_type_ == tg3ds::platform::ProxyType::MtProto) {
            out[n++] = ProxyRowId::Secret;
        } else {
            out[n++] = ProxyRowId::Username;
            out[n++] = ProxyRowId::Password;
        }
    }
    out[n++] = ProxyRowId::PasteLink;
    out[n++] = ProxyRowId::LoadFile;
    out[n++] = ProxyRowId::Save;
    return n;
}

std::string Shell::proxy_row_label(ProxyRowId id) const {
    switch (id) {
        case ProxyRowId::Enabled: return tr("Использовать прокси", "Use a proxy");
        case ProxyRowId::Type: return tr("Тип", "Type");
        case ProxyRowId::Host: return tr("Сервер", "Server");
        case ProxyRowId::Port: return tr("Порт", "Port");
        case ProxyRowId::Username: return tr("Логин", "Username");
        case ProxyRowId::Password: return tr("Пароль", "Password");
        case ProxyRowId::Secret: return tr("Секрет", "Secret");
        case ProxyRowId::PasteLink: return tr("Вставить ссылку", "Paste a link");
        case ProxyRowId::LoadFile: return tr("Загрузить из файла", "Load from file");
        case ProxyRowId::Save:
            return tr("Сохранить и переподключиться", "Save and reconnect");
    }
    return {};
}

std::string Shell::proxy_row_caption(ProxyRowId id) const {
    switch (id) {
        case ProxyRowId::Enabled:
            return tr("Для всех аккаунтов на этой консоли",
                      "For every account on this console");
        case ProxyRowId::Type:
            return tr("MTProto — прокси Telegram; SOCKS5 и HTTP — обычные",
                      "MTProto is Telegram's own; SOCKS5 and HTTP are generic");
        case ProxyRowId::Host:
            return tr("Адрес или имя хоста", "Address or host name");
        case ProxyRowId::Port: return tr("1–65535", "1–65535");
        case ProxyRowId::Username:
            return tr("Необязательно", "Optional");
        case ProxyRowId::Password:
            return tr("Необязательно · скрыт", "Optional · hidden");
        case ProxyRowId::Secret:
            return tr("Hex или base64 из ссылки, ee… для Fake TLS",
                      "Hex or base64 from the link, ee… for Fake TLS");
        case ProxyRowId::PasteLink:
            return tr("tg://proxy?…, t.me/socks?…, socks5://… или http://…",
                      "tg://proxy?…, t.me/socks?…, socks5://… or http://…");
        case ProxyRowId::LoadFile:
            return tr("/switch/ayugram-nx/proxy.txt — ссылка tg:// или строки key=value",
                      "/switch/ayugram-nx/proxy.txt — a tg:// link or key=value lines");
        case ProxyRowId::Save:
            return proxy_dirty_
                       ? tr("Есть несохранённые изменения",
                            "There are unsaved changes")
                       : tr("Запишет proxy.txt и переподключит Telegram · X",
                            "Writes proxy.txt and reconnects to Telegram · X");
    }
    return {};
}

std::string Shell::proxy_row_value(ProxyRowId id) const {
    const auto or_dash = [](const std::string& v) {
        return v.empty() ? std::string{tr("не задан", "not set")} : v;
    };
    switch (id) {
        case ProxyRowId::Enabled:
            return proxy_draft_on_ ? tr("Вкл", "On") : tr("Выкл", "Off");
        case ProxyRowId::Type: return proxy_type_label(proxy_draft_type_);
        case ProxyRowId::Host: return or_dash(proxy_draft_.host);
        case ProxyRowId::Port:
            return proxy_draft_.port == 0 ? std::string{tr("не задан", "not set")}
                                          : std::to_string(proxy_draft_.port);
        case ProxyRowId::Username:
            return proxy_draft_.username.empty() ? std::string{"—"}
                                                 : proxy_draft_.username;
        case ProxyRowId::Password:
            return proxy_draft_.password.empty() ? std::string{"—"}
                                                 : std::string{"••••••"};
        case ProxyRowId::Secret:
            return or_dash(masked_secret(proxy_draft_.secret));
        case ProxyRowId::PasteLink: return tr("Ввести", "Enter");
        case ProxyRowId::LoadFile: return "proxy.txt";
        case ProxyRowId::Save:
            return proxy_dirty_ ? tr("Сохранить", "Save") : tr("Применить", "Apply");
    }
    return {};
}

Shell::SettingsRow::Kind Shell::proxy_row_kind(ProxyRowId id) const {
    switch (id) {
        case ProxyRowId::Enabled: return SettingsRow::Kind::Toggle;
        case ProxyRowId::Type: return SettingsRow::Kind::Choice;
        default: return SettingsRow::Kind::Action;
    }
}

void Shell::proxy_save() {
    tg3ds::platform::ProxyConfig config = proxy_draft_;
    config.type = proxy_draft_on_ ? proxy_draft_type_
                                  : tg3ds::platform::ProxyType::None;
    if (proxy_draft_on_) {
        const char* missing = nullptr;
        if (config.host.empty()) {
            missing = tr("Укажите сервер", "Enter the server");
        } else if (config.port == 0) {
            missing = tr("Укажите порт", "Enter the port");
        } else if (config.type == tg3ds::platform::ProxyType::MtProto &&
                   config.secret.empty()) {
            missing = tr("Для MTProto нужен секрет", "MTProto needs a secret");
        }
        if (missing != nullptr) {
            notice_ = missing;
            notice_until_ms_ = now_ms() + 5000;
            return;
        }
    }
    const bool written = tg3ds::platform::save_proxy_file(kProxyFile, config);
    tg3ds::platform::set_proxy(config);
    proxy_dirty_ = false;
    notice_ = written ? (config.enabled()
                             ? tr("Прокси сохранён — переподключение…",
                                  "Proxy saved — reconnecting…")
                             : tr("Прокси выключен — переподключение…",
                                  "Proxy off — reconnecting…"))
                      : tr("Не удалось записать proxy.txt — прокси только до перезапуска",
                           "Could not write proxy.txt — the proxy lasts until restart");
    notice_until_ms_ = now_ms() + 5000;

    // A live session reconnects in place. During sign-in there may be no
    // connection worth keeping, so the controller is rebuilt instead — the
    // same route an account switch takes, on the same account.
    if (showing_login() || showing_startup()) {
        restart_requested_ = true;
        exit_requested_ = true;
        proxy_screen_open_ = false;
    } else {
        queue(UiActionType::Reconnect);
    }
}

void Shell::proxy_activate(std::size_t row, int delta) {
    if (!proxy_draft_loaded_) proxy_load_draft();
    ProxyRowId ids[12];
    const std::size_t count = proxy_rows(ids);
    if (row >= count) return;
    const ProxyRowId id = ids[row];
    using PT = tg3ds::platform::ProxyType;

    const auto edit = [&](const char* header, const char* guide,
                          std::string& field, bool secret, std::uint32_t max) {
        std::string text = field;
        const keyboard::Prompt prompt{header, guide, field, secret, max};
        if (keyboard::show(prompt, text, keep_alive_)) {
            // Trimmed: a pasted value often carries a trailing space.
            while (!text.empty() && (text.back() == ' ' || text.back() == '\n')) {
                text.pop_back();
            }
            while (!text.empty() && text.front() == ' ') text.erase(0, 1);
            if (text != field) {
                field = text;
                proxy_dirty_ = true;
            }
            return true;
        }
        return false;
    };

    switch (id) {
        case ProxyRowId::Enabled:
            proxy_draft_on_ = !proxy_draft_on_;
            proxy_dirty_ = true;
            break;
        case ProxyRowId::Type: {
            static constexpr PT kOrder[] = {PT::MtProto, PT::Socks5, PT::Http};
            int at = 0;
            for (int i = 0; i < 3; ++i) {
                if (kOrder[i] == proxy_draft_type_) at = i;
            }
            const int step = delta == 0 ? 1 : delta;
            proxy_draft_type_ = kOrder[(at + 3 + step) % 3];
            proxy_dirty_ = true;
            break;
        }
        case ProxyRowId::Host:
            (void)edit(tr("Сервер прокси", "Proxy server"), "proxy.example.com",
                       proxy_draft_.host, false, 255);
            break;
        case ProxyRowId::Port: {
            std::string text = proxy_draft_.port == 0
                                   ? std::string{}
                                   : std::to_string(proxy_draft_.port);
            if (!edit(tr("Порт прокси", "Proxy port"), "443", text, false, 5)) {
                break;
            }
            char* end = nullptr;
            const long value = std::strtol(text.c_str(), &end, 10);
            if (text.empty() || end == nullptr || *end != '\0' || value < 1 ||
                value > 65535) {
                notice_ = tr("Порт — число от 1 до 65535",
                             "The port is a number from 1 to 65535");
                notice_until_ms_ = now_ms() + 5000;
                break;
            }
            proxy_draft_.port = static_cast<std::uint16_t>(value);
            proxy_dirty_ = true;
            break;
        }
        case ProxyRowId::Username:
            (void)edit(tr("Логин прокси", "Proxy username"), "", proxy_draft_.username,
                       false, 255);
            break;
        case ProxyRowId::Password:
            (void)edit(tr("Пароль прокси", "Proxy password"), "",
                       proxy_draft_.password, true, 255);
            break;
        case ProxyRowId::Secret:
            (void)edit(tr("Секрет MTProto", "MTProto secret"), "ee…",
                       proxy_draft_.secret, true, 512);
            break;
        case ProxyRowId::PasteLink: {
            std::string link;
            const keyboard::Prompt prompt{tr("Ссылка на прокси", "Proxy link"),
                                          "tg://proxy?server=…&port=…&secret=…",
                                          {}, false, 1024};
            if (!keyboard::show(prompt, link, keep_alive_) || link.empty()) break;
            tg3ds::platform::ProxyConfig parsed;
            std::string error;
            if (tg3ds::platform::parse_proxy_link(link, parsed, error)) {
                proxy_draft_ = parsed;
                proxy_draft_on_ = true;
                proxy_draft_type_ = parsed.type;
                proxy_dirty_ = true;
                notice_ = tr("Ссылка принята — сохраните, чтобы применить",
                             "Link accepted — save to apply");
            } else {
                notice_ = std::string{tr("Ссылка не распознана: ",
                                         "Link not recognised: ")} +
                          error;
            }
            notice_until_ms_ = now_ms() + 6000;
            break;
        }
        case ProxyRowId::LoadFile: {
            tg3ds::platform::ProxyConfig loaded;
            if (tg3ds::platform::load_proxy_file(kProxyFile, loaded)) {
                proxy_draft_ = loaded;
                proxy_draft_on_ = loaded.enabled();
                if (loaded.type != PT::None) proxy_draft_type_ = loaded.type;
                proxy_dirty_ = true;
                notice_ = loaded.enabled()
                              ? std::string{tr("Загружено: ", "Loaded: ")} +
                                    tg3ds::platform::proxy_summary(loaded)
                              : std::string{tr("В файле прокси выключен",
                                               "The file turns the proxy off")};
            } else {
                notice_ = tr("Нет файла /switch/ayugram-nx/proxy.txt",
                             "No /switch/ayugram-nx/proxy.txt on the card");
            }
            notice_until_ms_ = now_ms() + 6000;
            break;
        }
        case ProxyRowId::Save:
            proxy_save();
            break;
    }
}

bool Shell::proxy_input(std::uint64_t down) {
    if (!proxy_draft_loaded_) proxy_load_draft();
    ProxyRowId ids[12];
    const std::size_t count = proxy_rows(ids);
    if (proxy_screen_open_ && (down & HidNpadButton_B)) {
        proxy_screen_open_ = false;
        return true;
    }
    if (count == 0) return true;
    if (proxy_cursor_ >= count) proxy_cursor_ = count - 1;
    if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        proxy_cursor_ = (proxy_cursor_ + 1) % count;
    }
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        proxy_cursor_ = (proxy_cursor_ + count - 1) % count;
    }
    const std::size_t row = proxy_cursor_;
    // X saves from any row: the save row is the last one, often below the
    // fold, and it is the one press every edit ends with.
    if (down & HidNpadButton_X) {
        proxy_save();
        return true;
    }
    if (down & HidNpadButton_A) {
        proxy_activate(row, 0);
    } else if (proxy_row_kind(ids[row]) != SettingsRow::Kind::Action) {
        if (down & HidNpadButton_Right) proxy_activate(row, 1);
        if (down & HidNpadButton_Left) proxy_activate(row, -1);
    }
    // The rows change with the toggle and the type; keep the cursor inside.
    const std::size_t now_count = proxy_rows(ids);
    if (proxy_cursor_ >= now_count) proxy_cursor_ = now_count - 1;
    return true;
}

void Shell::draw_row_card(float x, float y, float w, float h,
                          const std::string& label, const std::string& caption,
                          const std::string& value, SettingsRow::Kind kind,
                          bool focused) const {
    d::rounded(x, y, w, h, 10.0f,
               focused ? t::kOutgoing : t::Color{0x23, 0x25, 0x34, 0xFF});
    d::ring(x, y, w, h, 10.0f, focused ? 2.0f : 1.0f,
            focused ? t::kMauve : t::Color{0x30, 0x33, 0x42, 0xFF});

    // ── The right-hand control ──────────────────────────────────────────────
    const float cy = y + h / 2.0f;
    float control_x = x + w - 16.0f;
    if (kind == SettingsRow::Kind::Toggle) {
        const bool on = value == tr("Вкл", "On");
        const float tw = 46.0f;
        const float th = 24.0f;
        control_x -= tw;
        d::rounded(control_x, cy - th / 2.0f, tw, th, th / 2.0f,
                   on ? t::kMauve : t::kSurface1);
        d::circle(control_x + (on ? tw - th / 2.0f : th / 2.0f), cy, 8.5f,
                  on ? t::kCrust : t::kSubtext0);
    } else {
        const float size = t::type::kMeta;
        const bool choice = kind == SettingsRow::Kind::Choice;
        const std::string shown = d::elide(size, value, w * 0.36f);
        const float value_w = d::measure(size, shown);
        const float arrow_w = choice ? 16.0f : 0.0f;
        const float chevron_w = choice ? 0.0f : 14.0f;
        const float pill_w = value.empty() ? 0.0f
                                           : value_w + 24.0f + arrow_w * 2.0f;
        const float pill_h = 28.0f;
        if (!choice) {
            // A chevron: this row is a door, not a value.
            const float vx = control_x - 6.0f;
            const t::Color ink = focused ? t::kTeal : t::kOverlay0;
            for (int i = 0; i < 5; ++i) {
                d::rect(vx - 4.0f + static_cast<float>(i), cy - 5.0f +
                        static_cast<float>(i), 2.0f, 2.0f, ink);
                d::rect(vx - 4.0f + static_cast<float>(i), cy + 3.0f -
                        static_cast<float>(i), 2.0f, 2.0f, ink);
            }
            control_x -= chevron_w;
        }
        if (pill_w > 0.0f) {
            control_x -= pill_w;
            d::rounded(control_x, cy - pill_h / 2.0f, pill_w, pill_h,
                       pill_h / 2.0f, focused ? t::Color{0x3A, 0x33, 0x63, 0xFF}
                                              : t::kSurface0);
            float vx = control_x + 12.0f;
            if (choice) {
                // "‹ value ›", drawn: the arrows are what left and right do.
                const t::Color ink = focused ? t::kTeal : t::kOverlay0;
                for (int i = 0; i < 4; ++i) {
                    d::rect(vx + 3.0f - static_cast<float>(i),
                            cy - 4.0f + static_cast<float>(i), 2.0f, 2.0f, ink);
                    d::rect(vx + 3.0f - static_cast<float>(i),
                            cy + 2.0f - static_cast<float>(i), 2.0f, 2.0f, ink);
                }
                vx += arrow_w;
                const float rx = control_x + pill_w - 12.0f - 6.0f;
                for (int i = 0; i < 4; ++i) {
                    d::rect(rx + static_cast<float>(i),
                            cy - 4.0f + static_cast<float>(i), 2.0f, 2.0f, ink);
                    d::rect(rx + static_cast<float>(i),
                            cy + 2.0f - static_cast<float>(i), 2.0f, 2.0f, ink);
                }
            }
            d::text(vx, cy - size * 0.68f, size,
                    focused ? t::kText : t::kSubtext1, shown);
        }
    }

    // ── Label and caption, each with room of its own ────────────────────────
    const float text_x = x + 16.0f;
    const float text_w = std::max(40.0f, control_x - 16.0f - text_x);
    if (caption.empty()) {
        d::text(text_x, cy - t::type::kPreview * 0.68f, t::type::kPreview,
                t::kText, d::elide(t::type::kPreview, label, text_w));
    } else {
        d::text(text_x, y + 9.0f, t::type::kPreview, t::kText,
                d::elide(t::type::kPreview, label, text_w));
        d::text(text_x, y + 34.0f, t::type::kLabel,
                focused ? t::kSubtext1 : t::kOverlay0,
                d::elide(t::type::kLabel, caption, text_w));
    }
}

void Shell::draw_proxy_panel(float x, float y, float w, float h) const {
    if (!proxy_draft_loaded_) const_cast<Shell*>(this)->proxy_load_draft();

    // ── The state, as a card ────────────────────────────────────────────────
    const tg3ds::platform::ProxyConfig live = tg3ds::platform::current_proxy();
    const float card_h = 58.0f;
    d::rounded(x, y, w, card_h, 12.0f,
               live.enabled() ? t::Color{0x22, 0x2A, 0x2A, 0xFF}
                              : t::Color{0x22, 0x24, 0x33, 0xFF});
    d::ring(x, y, w, card_h, 12.0f, 1.0f,
            live.enabled() ? t::Color{0x3C, 0x5C, 0x4C, 0xFF} : t::kSurface1);
    const float dot_cx = x + 26.0f;
    d::circle(dot_cx, y + card_h / 2.0f, 9.0f,
              live.enabled() ? t::kGreen : t::kOverlay0);
    d::circle(dot_cx, y + card_h / 2.0f, 4.0f, t::kCrust);
    const std::string title =
        live.enabled()
            ? std::string{tr("Прокси включён", "Proxy on")} + "  ·  " +
                  tg3ds::platform::proxy_summary(live)
            : std::string{tr("Прокси выключен", "Proxy off")};
    d::text(x + 48.0f, y + 8.0f, t::type::kName, t::kText,
            d::elide(t::type::kName, title, w - 64.0f));
    const std::string sub =
        proxy_dirty_
            ? tr("Изменения ещё не применены — «Сохранить и переподключиться»",
                 "Changes not applied yet — use «Save and reconnect»")
            : (live.enabled()
                   ? tr("Telegram подключается через этот сервер",
                        "Telegram connects through this server")
                   : tr("Прямое подключение к Telegram",
                        "Direct connection to Telegram"));
    d::text(x + 48.0f, y + 33.0f, t::type::kLabel,
            proxy_dirty_ ? t::kYellow : t::kSubtext0,
            d::elide(t::type::kLabel, sub, w - 64.0f));

    // ── The rows, scrolled to keep the cursor in view ───────────────────────
    ProxyRowId ids[12];
    const std::size_t count = proxy_rows(ids);
    const float rows_top = y + card_h + 12.0f;
    const float step = kSettingsRowHeight + kSettingsRowGap;
    const auto visible = static_cast<std::size_t>(
        std::max(1.0f, (y + h - rows_top + kSettingsRowGap) / step));
    std::size_t top = std::min(proxy_top_, count > 0 ? count - 1 : 0);
    const std::size_t cursor = std::min(proxy_cursor_, count - 1);
    if (cursor < top) top = cursor;
    if (cursor >= top + visible) top = cursor - visible + 1;
    if (count > visible && top > count - visible) top = count - visible;
    if (count <= visible) top = 0;
    proxy_top_ = top;

    float row_y = rows_top;
    for (std::size_t i = top; i < count && i < top + visible; ++i) {
        const ProxyRowId id = ids[i];
        draw_row_card(x, row_y, w, kSettingsRowHeight, proxy_row_label(id),
                      proxy_row_caption(id), proxy_row_value(id),
                      proxy_row_kind(id), i == cursor);
        touch_region(x, row_y, w, kSettingsRowHeight, Touch::ProxyRow, i);
        row_y += step;
    }
    // More above or below: a small accent tick on the edge.
    if (top > 0) {
        d::rounded(x + w / 2.0f - 16.0f, rows_top - 9.0f, 32.0f, 4.0f, 2.0f,
                   t::kMauve);
    }
    if (top + visible < count) {
        d::rounded(x + w / 2.0f - 16.0f, row_y - kSettingsRowGap + 3.0f, 32.0f,
                   4.0f, 2.0f, t::kMauve);
    }
}

void Shell::draw_proxy_screen() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    const float head = t::metric::kTopBarHeight + 14.0f;
    d::rect(0, 0, w, head, t::kCrust);
    d::rect(0, head - 1.0f, w, 1.0f, t::kSurface1);
    float hx = t::metric::kPadding;
    const float cap_w =
        draw_cap(hx, head / 2.0f, "B", false, t::type::kLabel, 24.0f);
    touch_region(0, 0, hx + cap_w + 8.0f, head, Touch::ProxyBack);
    hx += cap_w + 12.0f;
    d::text(hx, head / 2.0f - t::type::kName * 0.66f, t::type::kName, t::kText,
            tr("Прокси для входа", "Proxy for sign-in"), d::Face::Bold);
    const std::string why = tr("Если Telegram недоступен напрямую",
                               "When Telegram cannot be reached directly");
    d::text(w - t::metric::kPadding - d::measure(t::type::kMeta, why),
            head / 2.0f - t::type::kMeta * 0.66f, t::type::kMeta,
            t::kSubtext0, why);

    const float panel_w = std::min(820.0f, w - 120.0f);
    draw_proxy_panel((w - panel_w) / 2.0f, head + 22.0f, panel_w,
                     h - head - 22.0f - 16.0f);
}

void Shell::draw_about(float x, float y, float w, float h) const {
    if (!about_encoded_) {
        about_encoded_ = true;
        for (std::size_t i = 0; i < kAboutCodeCount && i < 3; ++i) {
            std::string error;
            about_qr_ok_[i] = tg3ds::ui::encode_qr_payload(
                kAboutCodes[i].payload, about_qr_[i], error);
        }
    }

    const std::string about =
        std::string{tr("Sporegram ", "Sporegram ")} +
        tg3ds::app::kVersionNumber +
        tr(" — Telegram для Nintendo Switch. Транспорт и прикладной "
           "слой — AAhead, GPL-3.0.",
           " — Telegram for the Nintendo Switch. Transport and app "
           "layer from AAhead, GPL-3.0.");
    d::text(x, y, t::type::kPreview, t::kSubtext0,
            d::elide(t::type::kPreview, about, w));
    const std::string thanks =
        tr("Клиент бесплатный. Если он вам пригодился — наведите камеру.",
           "The client is free. If it is useful to you, point a camera.");
    d::text(x, y + 26.0f, t::type::kLabel, t::kOverlay0,
            d::elide(t::type::kLabel, thanks, w));

    // Three codes side by side meant three small symbols, a title pushed under
    // the one above it and a wallet address wrapped onto a second line that
    // ran out of the card. One is chosen and drawn large; the other two are
    // chips waiting to be chosen. A code is scanned one at a time anyway.
    const float chip_h = 34.0f;
    const float chip_y = y + 54.0f;
    const float gap = 10.0f;
    float chip_x = x;
    for (std::size_t i = 0; i < kAboutCodeCount; ++i) {
        const std::string title = tr(kAboutCodes[i].ru, kAboutCodes[i].en);
        const float chip_w = d::measure(t::type::kPreview, title) + 32.0f;
        const bool chosen = i == about_cursor_;
        d::rounded(chip_x, chip_y, chip_w, chip_h, 8.0f,
                   chosen ? t::kOutgoing : t::kSurface2);
        d::ring(chip_x, chip_y, chip_w, chip_h, 8.0f, chosen ? 2.0f : 1.0f,
                chosen ? t::kMauve : t::kSurface1);
        d::text(chip_x + 16.0f, chip_y + chip_h / 2.0f - t::type::kPreview * 0.66f,
                t::type::kPreview, chosen ? t::kText : t::kSubtext0, title);
        touch_region(chip_x, chip_y, chip_w, chip_h, Touch::AboutCode, i);
        chip_x += chip_w + gap;
    }
    // The bumper pair that moves between them, after the last chip, so the
    // strip says how it is operated without a caption elsewhere.
    draw_cap(chip_x + 6.0f, chip_y + chip_h / 2.0f, "< >", false,
             t::type::kLabel, 26.0f);

    const std::size_t at = std::min(about_cursor_, kAboutCodeCount - 1);
    const AboutCode& code = kAboutCodes[at];

    // What is left under the chips decides the symbol. Big: this is a code
    // read by a phone held at arm's length, across a room from a television.
    const float top = chip_y + chip_h + 20.0f;
    const float room = h - (top - y) - 64.0f;
    const float side = std::max(140.0f, std::min(std::min(320.0f, w * 0.42f),
                                                 room));
    const float qx = x + (w - side) / 2.0f;
    const float qy = top;

    if (at < 3 && about_qr_ok_[at]) {
        // The quiet zone is part of the specification, not decoration: without
        // a light margin many scanners never find the symbol.
        const float quiet = side * 0.06f;
        d::rounded(qx - quiet, qy - quiet, side + quiet * 2.0f,
                   side + quiet * 2.0f, 6.0f, t::Color{0xFF, 0xFF, 0xFF, 0xFF});
        const float module = side / static_cast<float>(tg3ds::ui::QrCode::kSize);
        for (int my = 0; my < tg3ds::ui::QrCode::kSize; ++my) {
            for (int mx = 0; mx < tg3ds::ui::QrCode::kSize; ++mx) {
                if (!about_qr_[at].dark(mx, my)) continue;
                // Ceil the module so neighbouring dark cells meet; a
                // fractional gap between them reads as noise to a scanner.
                d::rect(qx + static_cast<float>(mx) * module,
                        qy + static_cast<float>(my) * module, std::ceil(module),
                        std::ceil(module), t::Color{0x11, 0x11, 0x1B, 0xFF});
            }
        }
    } else {
        d::rounded(qx, qy, side, side, 8.0f, t::kSurface1);
        const std::string why =
            tr("Код не построился", "The code could not be built");
        d::text(qx + (side - d::measure(t::type::kPreview, why)) / 2.0f,
                qy + side / 2.0f, t::type::kPreview, t::kSubtext0, why);
    }

    // The payload in full under its own symbol — it is what somebody copies by
    // hand when there is no camera to point, and the whole width of the column
    // is now available to it, so a wallet address fits on one line.
    const std::string payload = code.payload;
    const float payload_w = d::measure(t::type::kPreview, payload, d::Face::Mono);
    d::text(x + (w - std::min(payload_w, w)) / 2.0f, qy + side + 18.0f,
            t::type::kPreview, t::kTeal,
            d::elide(t::type::kPreview, payload, w, d::Face::Mono),
            d::Face::Mono);

    const std::string note = tr(code.note_ru, code.note_en);
    d::text(x + (w - std::min(d::measure(t::type::kLabel, note), w)) / 2.0f,
            qy + side + 44.0f, t::type::kLabel, t::kOverlay0,
            d::elide(t::type::kLabel, note, w));
}

void Shell::draw_settings() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    const float head = t::metric::kTopBarHeight + 14.0f;
    d::rect(0, 0, w, head, t::kCrust);
    d::rect(0, head - 1.0f, w, 1.0f, t::kSurface1);
    {
        float hx = t::metric::kPadding;
        hx += draw_cap(hx, head / 2.0f, "B", false, t::type::kLabel, 24.0f) +
              12.0f;
        d::text(hx, head / 2.0f - t::type::kName * 0.66f, t::type::kName,
                t::kText, tr("Настройки", "Settings"));
    }
    const std::string who = model_.account_name.empty()
                                ? std::string{"—"}
                                : model_.account_name;
    d::text(w - t::metric::kPadding - d::measure(t::type::kPreview, who),
            head / 2.0f - t::type::kPreview * 0.66f, t::type::kPreview,
            t::kSubtext1, who);

    // ── Left: the sections ──────────────────────────────────────────────────
    const float left_w = std::round(w * 0.30f);
    d::vgradient(0, head, left_w, h - head, t::kMantle,
                 t::Color{0x15, 0x17, 0x23, 0xFF});
    d::rect(left_w - 1.0f, head, 1.0f, h - head, t::kSurface1);
    float y = head + 14.0f;
    const float section_h = 40.0f;
    const float section_step = std::min(46.0f, (h - head - 28.0f) /
                                                   static_cast<float>(kSettingsSectionCount));
    for (std::size_t i = 0; i < kSettingsSectionCount; ++i) {
        const bool active = i == settings_section_;
        if (active) {
            d::rounded(8.0f, y, left_w - 16.0f, section_h, 10.0f,
                       t::kOutgoing);
            d::ring(8.0f, y, left_w - 16.0f, section_h, 10.0f, 2.0f,
                    t::kMauve);
        }
        // The proxy section wears its state, because it is the one a reader
        // in a blocked network comes looking for.
        if (i == 1) {
            const bool on = tg3ds::platform::current_proxy().enabled();
            d::circle(left_w - 42.0f, y + section_h / 2.0f, 4.5f,
                      on ? t::kGreen : t::kSurface1);
        }
        d::text(22.0f, y + section_h / 2.0f - t::type::kPreview * 0.68f,
                t::type::kPreview, active ? t::kText : t::kSubtext1,
                settings_section_label(i));
        touch_region(0.0f, y, left_w, section_h, Touch::SettingsSection, i);
        if (active) {
            const float vx = left_w - 22.0f;
            const float cy = y + section_h / 2.0f;
            for (int k = 0; k < 5; ++k) {
                d::rect(vx - 4.0f + static_cast<float>(k),
                        cy - 5.0f + static_cast<float>(k), 2.0f, 2.0f, t::kTeal);
                d::rect(vx - 4.0f + static_cast<float>(k),
                        cy + 3.0f - static_cast<float>(k), 2.0f, 2.0f, t::kTeal);
            }
        }
        y += section_step;
    }

    // ── Right: the rows of the open section ─────────────────────────────────
    const SettingsRow* rows = nullptr;
    const std::size_t count = settings_rows(rows);
    d::text(left_w + t::metric::kPadding, head + 14.0f, t::type::kName,
            t::kText, settings_section_label(settings_section_), d::Face::Bold);

    if (settings_section_ == 1) {
        draw_proxy_panel(left_w + t::metric::kPadding, head + 52.0f,
                         w - left_w - t::metric::kPadding * 2.0f,
                         h - head - 52.0f - 14.0f);
        return;
    }

    // About is not a list of rows: three codes and what they encode.
    if (settings_section_ == kSettingsSectionCount - 1) {
        draw_about(left_w + t::metric::kPadding, head + 56.0f,
                   w - left_w - t::metric::kPadding * 2.0f,
                   h - head - 56.0f - 30.0f);
        d::text(left_w + t::metric::kPadding, h - 26.0f, t::type::kMeta,
                t::kOverlay0,
                tr("Sporegram · Telegram для Nintendo Switch  ·  приватность, "
                   "устройства и папки пока не реализованы",
                   "Sporegram · Telegram for Nintendo Switch  ·  privacy, "
                   "devices and folders are not implemented yet"));
        return;
    }

    // The cache bar, which is the one thing frame 09 draws rather than lists.
    float row_y = head + 56.0f;

    // How many of the slots have somebody in them — the question the list of
    // four identical rows could not answer at a glance.
    if (settings_section_ == 0) {
        std::size_t taken = 0;
        for (const AccountSlot& slot : account_list_) {
            if (slot.used) ++taken;
        }
        if (taken == 0) taken = 1;  // this one, at least: it is running
        // Assembled rather than printed: the format string would come from
        // `tr`, and a format the compiler cannot see is a format it cannot
        // check.
        const std::string line =
            std::string{tr("Добавлено ", "In use: ")} + std::to_string(taken) +
            tr(" из ", " of ") + std::to_string(account_slots_);
        d::text(left_w + t::metric::kPadding, row_y, t::type::kMeta,
                t::kSubtext0, line);
        row_y += 26.0f;
    }
    if (settings_section_ == 4) {
        const std::int64_t media = model_.media_cache_bytes;
        const std::int64_t dialogs = model_.dialog_cache_bytes;
        const std::int64_t total = std::max<std::int64_t>(1, media + dialogs);
        const float bar_w = w - left_w - t::metric::kPadding * 2.0f;
        d::rounded(left_w + t::metric::kPadding, row_y, bar_w, 14.0f, 7.0f,
                   t::kSurface2);
        const float media_w =
            bar_w * static_cast<float>(media) / static_cast<float>(total);
        d::rounded(left_w + t::metric::kPadding, row_y, media_w, 14.0f, 7.0f,
                   t::kMauve);
        d::text(left_w + t::metric::kPadding, row_y + 22.0f, t::type::kMeta,
                t::kSubtext0,
                "Файлы " + bytes_label(media) + " · переписка " +
                    bytes_label(dialogs));
        row_y += 52.0f;
    }

    for (std::size_t i = 0; i < count; ++i) {
        const bool focused = i == settings_cursor_;
        const float row_w = w - left_w - t::metric::kPadding * 2.0f;
        const float row_x = left_w + t::metric::kPadding;
        draw_row_card(row_x, row_y, row_w, kSettingsRowHeight,
                      settings_label(i), settings_caption(i),
                      settings_value(i), rows[i].kind, focused);
        touch_region(row_x, row_y, row_w, kSettingsRowHeight,
                     Touch::SettingsRow, i);
        row_y += kSettingsRowHeight + kSettingsRowGap;
    }

    // Frame 00 itself, under the gamepad section's own switches: "одна кнопка —
    // одно значение во всех экранах", written out where someone who cannot
    // find a button will go looking. The bar along the bottom says what the
    // screen in front of you does; this says what the machine does everywhere.
    //
    // Where this client departs from the deck, the row says so rather than
    // repeating a binding the deck drew and nothing here implements.
    if (settings_section_ == 3) {
        struct Binding {
            const char* key;
            const char* what;
            const char* detail;
        };
        const Binding kScheme[] = {
            {"A", tr("Подтвердить", "Confirm"),
             tr("открыть чат, нажать клавишу, выбрать пункт",
                "open a chat, press a key, choose a row")},
            {"B", tr("Назад", "Back"),
             tr("закрыть панель, свернуть клавиатуру, выйти к списку",
                "close a panel, hide the keyboard, go back to the list")},
            {"X", tr("Альбом консоли", "Console album"),
             tr("в переписке; глобального поиска в этом клиенте нет",
                "in a conversation; this client has no global search")},
            {"Y", tr("Действия", "Actions"),
             tr("меню того, на чём стоит фокус", "the menu of whatever has focus")},
            {"↑↓", tr("Крестовина", "D-pad"),
             tr("фокус по сетке", "focus, cell by cell")},
            {tr("Стик L", "L stick"), tr("Курсор", "Cursor"),
             tr("медиа и выделение текста", "media and selecting text")},
            {tr("Стик R", "R stick"), tr("Голосовое", "Voice message"),
             tr("нажатие в открытой переписке", "click, in an open conversation")},
            {"L/R", tr("Разделы", "Sections"),
             tr("Все · Личные · Группы · Каналы · Архив · папки",
                "All · Private · Groups · Channels · Archive · folders")},
            {"ZL/ZR", tr("Прыжок", "Jump"),
             tr("непрочитанное в списке, страница в переписке",
                "unread in the list, a page in a conversation")},
            {"+", tr("Настройки", "Settings"),
             tr("в клавиатуре — форматирование", "formatting, in the keyboard")},
            {"-", tr("Все кнопки", "All buttons"),
             tr("список кнопок экрана; в клавиатуре — новая строка",
                "this screen's buttons; a new line, in the keyboard")},
        };
        const float scheme_x = left_w + t::metric::kPadding;
        const float scheme_w = w - left_w - t::metric::kPadding * 2.0f;
        d::text(scheme_x, row_y, t::type::kLabel, t::kOverlay0,
                tr("ОДНА КНОПКА — ОДНО ЗНАЧЕНИЕ ВО ВСЕХ ЭКРАНАХ",
                   "ONE BUTTON, ONE MEANING, ON EVERY SCREEN"),
                d::Face::Bold);
        float sy = row_y + 26.0f;
        const float step = 29.0f;
        // The widest cap decides the column, so the words all start together.
        float column = 0.0f;
        for (const Binding& binding : kScheme) {
            column = std::max(column, cap_width(binding.key, t::type::kLabel));
        }
        for (const Binding& binding : kScheme) {
            if (sy + step > h - 34.0f) break;
            draw_cap(scheme_x, sy + step / 2.0f, binding.key, false,
                     t::type::kLabel, 24.0f);
            const float text_x = scheme_x + column + 14.0f;
            d::text(text_x, sy + step / 2.0f - t::type::kPreview * 0.66f,
                    t::type::kPreview, t::kText, binding.what);
            const float detail_x =
                text_x + d::measure(t::type::kPreview, binding.what) + 12.0f;
            d::text(detail_x, sy + step / 2.0f - t::type::kLabel * 0.66f,
                    t::type::kLabel, t::kOverlay0,
                    d::elide(t::type::kLabel, binding.detail,
                             scheme_x + scheme_w - detail_x));
            sy += step;
        }
    }

    d::text(left_w + t::metric::kPadding, h - 26.0f, t::type::kMeta,
            t::kOverlay0, tr("Sporegram · Telegram для Nintendo Switch", "Sporegram · Telegram for Nintendo Switch"));
}

// ── The application passcode, frame 08 ──────────────────────────────────────
//
// "Четыре кнопки в любом порядке вместо цифр." A console has no number pad,
// and `swkbd` would put the secret into a system overlay and then hand it back
// as a string — so the code is a sequence of buttons, which is the input this
// machine actually has.
//
// Stored as a salted SHA-256 and never as itself. It gates the screen; the
// session file's own key is derived from the console and does not depend on
// this, so a forgotten code costs a reset of the code, not the account.

namespace {

// The eight buttons a code may use, in the order they are drawn.
constexpr std::uint64_t kPasscodeButtons[] = {
    HidNpadButton_A,  HidNpadButton_B,  HidNpadButton_X,  HidNpadButton_Y,
    HidNpadButton_L,  HidNpadButton_R,  HidNpadButton_ZL, HidNpadButton_ZR};
constexpr const char* kPasscodeLabels[] = {"A", "B",  "X",  "Y",
                                           "L", "R", "ZL", "ZR"};
constexpr std::size_t kPasscodeButtonCount = 8;
constexpr std::size_t kPasscodeLength = 4;

const char* kPasscodeFile = "sdmc:/switch/ayugram-nx/passcode.bin";

}  // namespace

int Shell::passcode_button(std::uint64_t down) {
    for (std::size_t i = 0; i < kPasscodeButtonCount; ++i) {
        if (down & kPasscodeButtons[i]) return static_cast<int>(i);
    }
    return -1;
}

bool Shell::passcode_matches(const std::vector<std::uint8_t>& entered) const {
    if (passcode_hash_.size() != 32 || passcode_salt_.empty()) return false;
    std::vector<std::uint8_t> material = passcode_salt_;
    material.insert(material.end(), entered.begin(), entered.end());
    tg3ds::mtproto::Sha256Digest digest{};
    if (!tg3ds::mtproto::sha256_digest(material.data(), material.size(),
                                       digest)) {
        return false;
    }
    // Constant time, because the comparison is against a secret.
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < digest.size(); ++i) {
        difference = static_cast<std::uint8_t>(difference ^
                                               (digest[i] ^ passcode_hash_[i]));
    }
    return difference == 0;
}

void Shell::passcode_store() {
    // Salt, then hash, then the file — the code itself never reaches the card.
    passcode_salt_.assign(16, 0);
    if (!tg3ds::platform::secure_random(passcode_salt_.data(),
                                       passcode_salt_.size())) {
        passcode_message_ = "Не удалось создать соль";
        return;
    }
    std::vector<std::uint8_t> material = passcode_salt_;
    material.insert(material.end(), passcode_first_.begin(),
                    passcode_first_.end());
    tg3ds::mtproto::Sha256Digest digest{};
    if (!tg3ds::mtproto::sha256_digest(material.data(), material.size(),
                                       digest)) {
        passcode_message_ = "Не удалось сохранить код";
        return;
    }
    passcode_hash_.assign(digest.begin(), digest.end());

    std::FILE* file = std::fopen(kPasscodeFile, "wb");
    if (file == nullptr) {
        passcode_message_ = "Не удалось записать файл кода";
        return;
    }
    std::fwrite(passcode_salt_.data(), 1, passcode_salt_.size(), file);
    std::fwrite(passcode_hash_.data(), 1, passcode_hash_.size(), file);
    std::fclose(file);
    passcode_message_ = tr("Код установлен", "Passcode set");
}

bool Shell::passcode_input(std::uint64_t down) {
    // Backing out of setting a code is allowed; backing out of the lock is
    // not — that would be a lock with a button that opens it.
    if ((down & HidNpadButton_Minus) && passcode_stage_ != 3) {
        passcode_stage_ = 0;
        passcode_entry_.clear();
        passcode_first_.clear();
        return true;
    }
    if ((down & HidNpadButton_Plus) && passcode_stage_ == 3) {
        // There is no way past the lock, but there is a way out of the
        // application — otherwise a forgotten code would need the home button.
        exit_confirm_ = true;
        return true;
    }

    const int pressed = passcode_button(down);
    if (pressed < 0) return true;
    passcode_entry_.push_back(static_cast<std::uint8_t>(pressed));
    if (passcode_entry_.size() < kPasscodeLength) return true;

    if (passcode_stage_ == 1) {
        passcode_first_ = passcode_entry_;
        passcode_entry_.clear();
        passcode_stage_ = 2;
        passcode_message_ = tr("Повторите код", "Repeat the code");
        return true;
    }
    if (passcode_stage_ == 2) {
        if (passcode_entry_ == passcode_first_) {
            passcode_store();
            passcode_stage_ = 0;
        } else {
            passcode_message_ = tr("Не совпало — введите заново", "No match — enter it again");
            passcode_stage_ = 1;
            passcode_first_.clear();
        }
        passcode_entry_.clear();
        return true;
    }

    // Unlocking.
    if (passcode_matches(passcode_entry_)) {
        locked_ = false;
        passcode_stage_ = 0;
        passcode_message_.clear();
    } else {
        passcode_message_ = tr("Неверный код", "Wrong code");
    }
    passcode_entry_.clear();
    return true;
}

void Shell::draw_passcode() const {
    const float w = d::width();
    const float h = d::height();
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    const std::string title = passcode_stage_ == 3 ? tr("Код-пароль", "Passcode")
                                                   : tr("Новый код-пароль", "New passcode");
    const std::string body =
        passcode_stage_ == 2
            ? tr("Повторите ту же последовательность", "Repeat the same sequence")
            : (passcode_stage_ == 3
                   ? tr("Четыре кнопки в том порядке, который вы задали", "Four buttons in the order you chose")
                   : tr("Нажмите четыре кнопки в любом порядке", "Press four buttons in any order"));
    d::text((w - d::measure(t::type::kTitle, title)) / 2.0f, h * 0.26f,
            t::type::kTitle, t::kText, title);
    d::text((w - d::measure(t::type::kPreview, body)) / 2.0f, h * 0.26f + 40.0f,
            t::type::kPreview, t::kSubtext0, body);

    // Four slots, filled as the buttons are pressed. The button pressed is not
    // shown — someone standing behind the console reads the screen, not the
    // hands.
    const float slot = 34.0f;
    const float gap = 16.0f;
    const float total = slot * kPasscodeLength + gap * (kPasscodeLength - 1);
    float slot_x = (w - total) / 2.0f;
    for (std::size_t i = 0; i < kPasscodeLength; ++i) {
        const bool filled = i < passcode_entry_.size();
        d::rounded(slot_x, h * 0.5f, slot, slot, slot / 2.0f,
                   filled ? t::kMauve : t::kSurface2);
        slot_x += slot + gap;
    }

    // Which buttons may be used, so the code is not a guessing game. The same
    // caps the rest of the interface names its buttons with.
    float run = 0.0f;
    for (std::size_t i = 0; i < kPasscodeButtonCount; ++i) {
        run += cap_width(kPasscodeLabels[i], t::type::kLabel) + 10.0f;
    }
    float chip_x = (w - run + 10.0f) / 2.0f;
    for (std::size_t i = 0; i < kPasscodeButtonCount; ++i) {
        chip_x += draw_cap(chip_x, h * 0.5f + 74.0f, kPasscodeLabels[i], false,
                           t::type::kLabel, 26.0f) +
                  10.0f;
    }

    if (!passcode_message_.empty()) {
        d::text((w - d::measure(t::type::kPreview, passcode_message_)) / 2.0f,
                h * 0.5f + 104.0f, t::type::kPreview,
                passcode_message_ == tr("Неверный код", "Wrong code") ? t::kRed : t::kSubtext1,
                passcode_message_);
    }

    const std::string way_out =
        passcode_stage_ == 3 ? "+  —  выйти из приложения"
                             : "-  —  отменить";
    d::text((w - d::measure(t::type::kMeta, way_out)) / 2.0f, h - 40.0f,
            t::type::kMeta, t::kOverlay0, way_out);
}

// ── Touch ───────────────────────────────────────────────────────────────────
//
// The panel is a second way to reach what the buttons already reach, not a
// second interface. So it works entirely off the rectangles drawing has
// already computed: `touch_region` records one, `touch_hit` finds the topmost
// under a finger, and `touch_activate` does whatever the button on that thing
// would have done. Nothing here re-derives a layout.

void Shell::touch_region(float x, float y, float w, float h, Touch target,
                         std::size_t index) const {
    if (w <= 0.0f || h <= 0.0f) return;
    touch_regions_.push_back(TouchRegion{x, y, w, h, target, index});
}

const Shell::TouchRegion* Shell::touch_hit(float x, float y) const {
    // Backwards: the last thing drawn is the thing on top.
    for (std::size_t i = touch_regions_.size(); i > 0; --i) {
        const TouchRegion& region = touch_regions_[i - 1];
        if (x >= region.x && x < region.x + region.w && y >= region.y &&
            y < region.y + region.h) {
            return &region;
        }
    }
    return nullptr;
}

void Shell::touch_activate(const TouchRegion& region) {
    switch (region.target) {
        case Touch::Dialog:
            if (region.index < model_.dialogs.size()) {
                cursor_ = region.index;
                focus_ = Focus::List;
                // The same sequence A runs, including the forum escape that
                // OpenDialogAt does not do for itself.
                handle_input(HidNpadButton_A, 0);
            }
            break;
        case Touch::Topic: {
            // The topic cursor is the controller's — SelectForumTopicNext is
            // also what fetches the next page — so this walks it rather than
            // setting it, from where the model says it currently stands.
            std::size_t at = model_.selected_forum_topic;
            while (at < region.index) {
                queue(UiActionType::SelectForumTopicNext);
                ++at;
            }
            while (at > region.index) {
                queue(UiActionType::SelectForumTopicPrevious);
                --at;
            }
            queue(UiActionType::OpenForumTopic);
            conversation_scroll_ = 0.0f;
            focus_id_ = 0;
            break;
        }
        case Touch::Message:
            if (region.index < model_.messages.size()) {
                focus_ = Focus::Conversation;
                focus_id_ = model_.messages[region.index].id;
                actions_open_ = false;
            }
            break;
        case Touch::Compose:
            if (model_.can_compose) compose_text(0);
            break;
        case Touch::Album:
            if (model_.can_compose) album_open();
            break;
        case Touch::Key:
            apply_composer_result(
                composer_.touch_key(region.index / 16, region.index % 16));
            break;
        case Touch::EmojiCell:
            apply_composer_result(composer_.touch_emoji(region.index));
            break;
        case Touch::PickerCell:
            picker_cursor_ = region.index;
            handle_input(HidNpadButton_A, 0);
            break;
        case Touch::PickerPack:
            picker_pack_cursor_ = region.index;
            handle_input(HidNpadButton_A, 0);
            break;
        case Touch::PickerSet: {
            using Tab = tg3ds::StickerPickerTab;
            static constexpr Tab kSets[] = {Tab::Recent, Tab::Favorites,
                                            Tab::Packs};
            if (region.index < 3) set_picker_tab(kSets[region.index]);
            break;
        }
        case Touch::PanelTab:
            if (region.index == 0) {
                picker_open_ = false;
                composer_.show_sheet(false, 0);
            } else if (region.index == 1) {
                picker_open_ = false;
                composer_.open_emoji();
            } else if (region.index == 2) {
                composer_.show_sheet(true, 2);
                picker_open_ = true;
                set_picker_tab(tg3ds::StickerPickerTab::Recent);
            } else {
                composer_.show_sheet(true, 3);
                picker_open_ = true;
                set_picker_tab(tg3ds::StickerPickerTab::CustomEmoji);
            }
            break;
        case Touch::SettingsSection:
            settings_section_ = region.index;
            settings_cursor_ = 0;
            break;
        case Touch::SettingsRow: {
            settings_cursor_ = region.index;
            const SettingsRow* rows = nullptr;
            const std::size_t count = settings_rows(rows);
            if (region.index < count) settings_activate(region.index, 0);
            break;
        }
        case Touch::AboutCode:
            if (region.index < kAboutCodeCount) about_cursor_ = region.index;
            break;
        case Touch::AlbumCell: {
            const std::vector<std::size_t> visible = album_visible();
            if (region.index < visible.size()) album_cursor_ = region.index;
            break;
        }
        case Touch::AlbumGame:
            album_game_ = region.index;
            album_cursor_ = 0;
            album_top_ = 0;
            break;
        case Touch::BotButton: {
            const std::size_t message_index = region.index / 64;
            const std::size_t button = region.index % 64;
            if (message_index >= model_.messages.size()) break;
            // The focus follows the finger first: perform_action works on the
            // focused message, and a tap that acted on a different one would
            // be the same trap the pad path avoids.
            focus_id_ = model_.messages[message_index].id;
            actions_open_ = false;
            // Named outright rather than left to the focus: `focus_index`
            // looks the message up **by id**, and a bot's message often has
            // none the focus can hold — the press then acted on nothing at
            // all.
            perform_action(MenuItem{ActionKind::BotButton, button},
                           message_index);
            break;
        }
        case Touch::ActionRow: {
            MenuItem kinds[kMaxActions];
            const std::size_t count = available_actions(kinds);
            if (region.index < count) perform_action(kinds[region.index]);
            break;
        }
        case Touch::Section:
            // A tap names a position in the strip; `go_to_section` owes the
            // same debts either way — leaving an open chat, and leaving the
            // archive before changing section.
            go_to_section(region.index);
            break;
        case Touch::MuteToggle:
            toggle_mute(profile_dialog_);
            break;
        case Touch::ChatMenuRow:
            chat_menu_cursor_ = region.index;
            (void)chat_menu_input(HidNpadButton_A);
            break;
        case Touch::ForwardTarget:
            forward_cursor_ = region.index;
            forward_send();
            break;
        case Touch::ForwardAnon:
            forward_anonymous_ = !forward_anonymous_;
            break;
        case Touch::CallControl:
            // 0 and 1 are the row's own cells; 2 and 3 are the answers an
            // incoming call offers, which are A and B rather than a cursor.
            if (region.index == 2) {
                (void)call_input(HidNpadButton_A);
            } else if (region.index == 3) {
                (void)call_input(HidNpadButton_B);
            } else {
                call_cursor_ = region.index;
                (void)call_input(HidNpadButton_A);
            }
            break;
        case Touch::CallStart:
            // The same telephone is drawn in two places, and each knows a
            // different chat: the profile's own, and the one the conversation
            // has open. Asking the conversation from the profile screen dialled
            // whoever was behind it.
            if (profile_open_) {
                const std::size_t at = profile_index();
                if (at != kNoMessage) call_start(at);
            } else if (model_.chat_open) {
                call_start(model_.selected_dialog);
            }
            break;
        case Touch::Reaction:
            // The strip's own cells. Moving the cursor there and pressing A is
            // exactly what the pad does, so the two cannot diverge.
            reaction_cursor_ = region.index;
            (void)reaction_input(HidNpadButton_A);
            break;
        case Touch::VoiceStart: voice_start(); break;
        case Touch::VoiceSend: voice_send(); break;
        case Touch::VoiceCancel: voice_cancel(); break;
        case Touch::Dismiss:
            // One way out, whichever screen is on top.
            if (transcript_open_) {
                transcript_open_ = false;
            } else if (link_open_) {
                link_open_ = false;
                link_url_.clear();
                link_title_.clear();
            } else if (viewer_open_) {
                viewer_open_ = false;
                video::close();
                video_started_ = 0;
            }
            break;
        case Touch::ViewerPlay: handle_input(HidNpadButton_A, 0); break;
        case Touch::ViewerPrev: handle_input(HidNpadButton_Left, 0); break;
        case Touch::ViewerNext: handle_input(HidNpadButton_Right, 0); break;
        case Touch::Language: choose_language(region.index == 0); break;
        case Touch::OpenSettings: settings_open(); break;
        case Touch::HelpOpen: help_open_ = true; break;
        case Touch::HelpClose: help_open_ = false; break;
        case Touch::ProxyRow:
            proxy_cursor_ = region.index;
            proxy_activate(region.index, 0);
            break;
        case Touch::ProxyOpen:
            proxy_load_draft();
            proxy_screen_open_ = true;
            proxy_cursor_ = 0;
            break;
        case Touch::ProxyBack: proxy_screen_open_ = false; break;
        case Touch::LoginAction: handle_input(HidNpadButton_A, 0); break;
        case Touch::ExitYes:
            // The same panel asks three different questions now.
            if (delete_chat_confirm_ || logout_confirm_) {
                handle_input(HidNpadButton_A, 0);
            } else {
                exit_requested_ = true;
            }
            break;
        case Touch::ExitNo:
            if (delete_chat_confirm_ || logout_confirm_) {
                handle_input(HidNpadButton_B, 0);
            } else {
                exit_confirm_ = false;
            }
            break;
        case Touch::None: break;
    }
}

void Shell::handle_touch(float x, float y, bool pressed, bool released) {
    if (pressed) {
        touch_start_x_ = x;
        touch_start_y_ = y;
        touch_last_y_ = y;
        touch_dragged_ = false;
        return;
    }

    if (!released) {
        // A drag scrolls whichever column it started in. Twelve design units
        // is about a finger's worth of jitter — below that it is still a tap.
        const float moved = y - touch_last_y_;
        if (std::fabs(y - touch_start_y_) > 12.0f) touch_dragged_ = true;
        if (touch_dragged_ && std::fabs(moved) > 0.5f) {
            const Layout l = layout();
            if (touch_start_x_ < l.pane_x) {
                // The list: a row is a row, so the drag moves the cursor by
                // whole rows rather than by pixels.
                // The list has no pixel scroll of its own — it pages by the
                // cursor — so a drag is converted into whole rows.
                touch_carry_ += moved;
                const float row = t::metric::kRowHeight;
                while (touch_carry_ >= row) {
                    touch_carry_ -= row;
                    move_cursor(-1);
                }
                while (touch_carry_ <= -row) {
                    touch_carry_ += row;
                    move_cursor(1);
                }
            } else if (model_.chat_open) {
                conversation_scroll_ =
                    std::max(0.0f, conversation_scroll_ + moved);
            }
        }
        touch_last_y_ = y;
        return;
    }

    // Released: a tap, unless the finger travelled.
    if (touch_dragged_) {
        touch_dragged_ = false;
        return;
    }
    if (const TouchRegion* region = touch_hit(x, y)) {
        // Once per run: a tap landed on something. Together with the line the
        // entry point writes when the panel first reports a finger, this says
        // which half of the path is broken when a tap does nothing — the input
        // never arriving, or arriving and hitting no target.
        // The first hit **of each kind**: one line per target per run, at most
        // a couple of dozen. "A tap does nothing" has two shapes — the finger
        // hitting nothing, and hitting something other than what it was aimed
        // at — and only this tells them apart.
        static std::vector<int> seen;
        const int kind = static_cast<int>(region->target);
        if (std::find(seen.begin(), seen.end(), kind) == seen.end()) {
            seen.push_back(kind);
            sporegram::log::line("touch: hit target " + std::to_string(kind) +
                                 " index " + std::to_string(region->index));
        }
        touch_activate(*region);
    }
}

// ── Who this chat is, and whether it makes a sound ──────────────────────────

namespace {

const char* kMutedFile = "sdmc:/switch/ayugram-nx/muted.bin";

// `PeerProfileInfo::kind` comes from the application layer as its own word.
// These are the four it uses, in the language the interface speaks.
std::string kind_label(const std::string& kind) {
    if (kind == "bot") return tr("Бот", "Bot");
    if (kind == "user") return tr("Пользователь", "User");
    if (kind == "group" || kind == "chat") return tr("Группа", "Group");
    if (kind == "channel") return tr("Канал", "Channel");
    if (kind == "supergroup") return tr("Супергруппа", "Supergroup");
    return kind;
}

}  // namespace

void Shell::load_muted() {
    muted_.clear();
    std::FILE* file = std::fopen(kMutedFile, "rb");
    if (file == nullptr) return;
    std::int64_t id = 0;
    while (std::fread(&id, sizeof(id), 1, file) == 1) {
        if (id != 0) muted_.push_back(id);
    }
    std::fclose(file);
}

void Shell::save_muted() {
    std::FILE* file = std::fopen(kMutedFile, "wb");
    if (file == nullptr) return;
    for (const std::int64_t id : muted_) {
        std::fwrite(&id, sizeof(id), 1, file);
    }
    std::fclose(file);
}

bool Shell::dialog_muted(std::int64_t dialog_id) const {
    return std::find(muted_.begin(), muted_.end(), dialog_id) != muted_.end();
}

void Shell::toggle_mute(std::int64_t dialog_id) {
    if (dialog_id == 0) return;
    const auto at = std::find(muted_.begin(), muted_.end(), dialog_id);
    if (at != muted_.end()) {
        muted_.erase(at);
    } else {
        muted_.push_back(dialog_id);
    }
    save_muted();
}

std::size_t Shell::profile_index() const {
    if (profile_dialog_ == 0) return kNoMessage;
    for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
        if (model_.dialogs[i].id == profile_dialog_) return i;
    }
    return kNoMessage;
}

void Shell::profile_open(std::size_t dialog_index) {
    if (dialog_index >= model_.dialogs.size()) return;
    profile_open_ = true;
    chat_menu_open_ = false;
    profile_dialog_ = model_.dialogs[dialog_index].id;
    profile_requested_ = 0;

    // **The profile is only loadable for the open chat.** `LoadPeerProfile`
    // goes through `history_action_matches`, which requires `chat_open`, the
    // action's dialog to *be* `selected_dialog`, and the topic to match — and
    // the controller then reads the peer from `selected_dialog` rather than
    // from the action. Asked for from the chat list, it was dropped in
    // silence, which is exactly what an empty screen looked like.
    //
    // So opening a chat is part of opening its profile, and the request itself
    // waits in pump() until the controller says the chat is actually open.
    if (!model_.chat_open || dialog_index != model_.selected_dialog) {
        if (model_.forum_open) queue(UiActionType::BackToDialogs);
        UiAction open;
        open.type = UiActionType::OpenDialogAt;
        open.dialog_index = dialog_index;
        open.dialog_id = profile_dialog_;
        pending_.push_back(std::move(open));
        cursor_ = dialog_index;
        focus_ = Focus::Conversation;
        conversation_scroll_ = 0.0f;
        focus_id_ = 0;
    }
}

bool Shell::profile_input(std::uint64_t down) {
    if (down & (HidNpadButton_B | HidNpadButton_Plus)) {
        profile_open_ = false;
        // Cleared through the same gate it was loaded through — `queue()`
        // fills none of those fields, and an unfilled one is a dropped action.
        if (model_.chat_open && model_.selected_dialog < model_.dialogs.size()) {
            UiAction clear;
            clear.type = UiActionType::ClearPeerProfile;
            clear.dialog_index = model_.selected_dialog;
            clear.dialog_id = model_.dialogs[model_.selected_dialog].id;
            clear.topic_id = model_.forum_open ? model_.active_topic_id : 0;
            pending_.push_back(std::move(clear));
        }
        profile_requested_ = 0;
        profile_dialog_ = 0;
    }
    if (down & HidNpadButton_Y) toggle_mute(profile_dialog_);
    // Also from here, where the profile says who this is.
    if (down & HidNpadButton_A) {
        const std::size_t index = profile_index();
        if (index != kNoMessage) call_start(index);
    }
    return true;
}

void Shell::draw_profile() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    const tg3ds::PeerProfileInfo& peer = model_.peer_profile;
    const float head = t::metric::kTopBarHeight + 14.0f;
    d::rect(0, 0, w, head, t::kCrust);
    d::rect(0, head - 1.0f, w, 1.0f, t::kSurface1);
    {
        float hx = t::metric::kPadding;
        hx += draw_cap(hx, head / 2.0f, "B", false, t::type::kLabel, 24.0f) +
              12.0f;
        d::text(hx, head / 2.0f - t::type::kName * 0.66f, t::type::kName,
                t::kText, tr("Информация", "Info"));
    }

    const float column = std::min(560.0f, w - t::metric::kPadding * 2.0f);
    const float x = (w - column) / 2.0f;
    float y = head + 24.0f;

    // The avatar, at the size a profile gives it rather than a list row.
    const float radius = 44.0f;
    const std::size_t at = profile_index();
    if (at != kNoMessage) {
        const tg3ds::Dialog& dialog = model_.dialogs[at];
        const float cx = x + radius;
        const float cy = y + radius;
        d::circle(cx, cy, radius, avatar_color(dialog.id));
        const tg3ds::AvatarKey key{model_.account_id, dialog.id,
                                   dialog.photo.id};
        if (!(dialog.photo.known && key.valid() &&
              tg3ds::ui::draw_avatar_photo(key, cx, cy, radius))) {
            const std::string mark = initials(dialog.title);
            d::text(cx - d::measure(t::type::kTitle, mark) / 2.0f,
                    cy - t::type::kTitle * 0.7f, t::type::kTitle, t::kCrust,
                    mark, d::Face::Bold);
        }
    }

    const float text_x = x + radius * 2.0f + 20.0f;
    const std::string title =
        !peer.title.empty()
            ? peer.title
            : (at != kNoMessage ? model_.dialogs[at].title : std::string{});
    d::text(text_x, y + 6.0f, t::type::kTitle, t::kText,
            d::elide(t::type::kTitle, title, column - radius * 2.0f - 20.0f));

    std::string line = kind_label(peer.kind);
    if (!peer.username.empty()) {
        if (!line.empty()) line += " · ";
        line += "@" + peer.username;
    }
    d::text(text_x, y + 36.0f, t::type::kPreview, t::kSubtext0,
            d::elide(t::type::kPreview, line, column - radius * 2.0f - 20.0f));
    if (!peer.status.empty()) {
        // Already a formatted sentence from the application layer — there is
        // no raw timestamp behind it to reformat.
        d::text(text_x, y + 58.0f, t::type::kPreview, t::kMauve,
                d::elide(t::type::kPreview, peer.status,
                         column - radius * 2.0f - 20.0f));
    }
    y += radius * 2.0f + 24.0f;

    // The call, as a button rather than as a line in the bar along the bottom.
    // This screen is where someone comes to look somebody up, and "позвонить"
    // is the thing they came to do; a caption forty rows away was not telling
    // them so.
    if (at != kNoMessage &&
        model_.dialogs[at].kind == tg3ds::DialogKind::Direct) {
        const float button_h = 46.0f;
        d::rounded(x, y, column, button_h, 10.0f, t::kOutgoing);
        d::ring(x, y, column, button_h, 10.0f, 2.0f, t::kMauve);
        const std::string word = tr("Позвонить", "Call");
        const float cap = t::metric::kKeyCapHeight;
        const float word_w = d::measure(t::type::kName, word);
        // The handset, the cap and the word, centred as one run.
        const float run = 30.0f + 14.0f + cap + 12.0f + word_w;
        float rx = x + (column - run) / 2.0f;
        const float cy = y + button_h / 2.0f;
        d::rounded(rx, cy - 9.0f, 12.0f, 12.0f, 4.0f, t::kTeal);
        d::rounded(rx + 16.0f, cy + 1.0f, 12.0f, 12.0f, 4.0f, t::kTeal);
        d::rect(rx + 10.0f, cy - 1.0f, 12.0f, 3.0f, t::kTeal);
        rx += 30.0f + 14.0f;
        rx += draw_cap(rx, cy, "A", true, t::type::kHint) + 12.0f;
        d::text(rx, cy - t::type::kName * 0.66f, t::type::kName, t::kText, word);
        touch_region(x, y, column, button_h, Touch::CallStart);
        y += button_h + 16.0f;
    }

    // One row per fact, and only the facts this peer actually has.
    const auto row = [&](const std::string& label, const std::string& value) {
        if (value.empty()) return;
        d::rounded(x, y, column, 40.0f, 6.0f, t::kSurface1);
        d::text(x + 14.0f, y + (40.0f - t::type::kPreview) / 2.0f,
                t::type::kPreview, t::kSubtext0, label);
        const float value_w = d::measure(t::type::kPreview, value);
        d::text(x + column - 14.0f - std::min(value_w, column * 0.6f),
                y + (40.0f - t::type::kPreview) / 2.0f, t::type::kPreview,
                t::kText, d::elide(t::type::kPreview, value, column * 0.6f));
        y += 46.0f;
    };
    const auto count_row = [&](const std::string& label, int value) {
        if (value < 0) return;
        row(label, std::to_string(value));
    };

    // `peer_profile.dialog_id` is the account's own identifier — for a private
    // chat it *is* the user id, which is the number people ask each other for.
    // Falls back to the dialog's id while the profile is still loading, so the
    // row is never blank.
    const std::int64_t shown_id =
        peer.dialog_id != 0 ? peer.dialog_id : profile_dialog_;
    if (shown_id != 0) row("ID", std::to_string(shown_id));
    row(tr("Телефон", "Phone"), peer.phone);
    count_row(tr("Участников", "Members"), peer.members_count);
    count_row(tr("В сети", "Online"), peer.online_count);
    count_row(tr("Администраторов", "Admins"), peer.admins_count);
    count_row(tr("Общих чатов", "Chats in common"), peer.common_chats_count);
    if (peer.blocked) row(tr("Состояние", "State"), tr("Заблокирован", "Blocked"));

    // The mute switch, which is this console's own and says so.
    const bool muted = dialog_muted(profile_dialog_);
    d::rounded(x, y, column, 40.0f, 6.0f, muted ? t::kSection : t::kSurface1);
    d::text(x + 14.0f, y + (40.0f - t::type::kPreview) / 2.0f,
            t::type::kPreview, t::kText, tr("Звук  ·  Y", "Sound  ·  Y"));
    {
        // The state on the right, where every other row keeps its value.
        const std::string value =
            muted ? tr("Выключен", "Off") : tr("Включён", "On");
        const float value_w = d::measure(t::type::kPreview, value);
        d::text(x + column - 14.0f - value_w,
                y + (40.0f - t::type::kPreview) / 2.0f, t::type::kPreview,
                muted ? t::kSubtext0 : t::kMauve, value);
    }
    touch_region(x, y, column, 40.0f, Touch::MuteToggle);
    y += 46.0f;
    d::text(x + 2.0f, y, t::type::kMeta, t::kOverlay0,
            tr("Звук отключается только на этой консоли",
               "The sound is silenced on this console only"));
    y += 24.0f;

    // The description last, because it is the only part that wraps.
    if (!peer.about.empty()) {
        d::text(x, y, t::type::kMeta, t::kOverlay0, tr("О себе", "About"));
        y += 20.0f;
        // Wrapped here rather than through the conversation's cache: that
        // one is keyed on a message index, and a profile description is not a
        // message. A greedy wrap on spaces is all a paragraph needs.
        std::string word;
        std::string line_text;
        const auto flush = [&]() {
            if (line_text.empty() || y > h - 30.0f) return;
            d::text(x, y, t::type::kPreview, t::kSubtext1, line_text);
            y += d::line_height(t::type::kPreview);
            line_text.clear();
        };
        for (std::size_t i = 0; i <= peer.about.size(); ++i) {
            const char c = i < peer.about.size() ? peer.about[i] : ' ';
            if (c != ' ' && c != '\n') {
                word.push_back(c);
                continue;
            }
            const std::string candidate =
                line_text.empty() ? word : line_text + " " + word;
            if (d::measure(t::type::kPreview, candidate) > column) {
                flush();
                line_text = word;
            } else {
                line_text = candidate;
            }
            word.clear();
            if (c == '\n') flush();
        }
        flush();
    }

    if (peer.loading) {
        d::text(x, h - 30.0f, t::type::kMeta, t::kOverlay0,
                tr("Загрузка…", "Loading…"));
    } else if (!peer.error.empty()) {
        d::text(x, h - 30.0f, t::type::kMeta, t::kRed,
                d::elide(t::type::kMeta, peer.error, column));
    }
}

// ── The chat menu, frame 01's Y ─────────────────────────────────────────────

bool Shell::chat_menu_has_call() const {
    return cursor_ < model_.dialogs.size() &&
           model_.dialogs[cursor_].kind == tg3ds::DialogKind::Direct;
}

std::size_t Shell::chat_menu_count() const {
    return kChatMenuRows + (chat_menu_has_call() ? 1u : 0u);
}

bool Shell::chat_menu_input(std::uint64_t down) {
    const std::size_t rows = chat_menu_count();
    if (down & (HidNpadButton_B | HidNpadButton_Y)) {
        chat_menu_open_ = false;
        return true;
    }
    if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        chat_menu_cursor_ = (chat_menu_cursor_ + 1) % rows;
    }
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        // Up used to be written as "+1", which is the same step as down. With
        // two rows that was invisible; with three it would have made the menu
        // only go one way.
        chat_menu_cursor_ = (chat_menu_cursor_ + rows - 1) % rows;
    }
    if (down & HidNpadButton_A) {
        chat_menu_open_ = false;
        if (cursor_ >= model_.dialogs.size()) return true;
        std::size_t row = chat_menu_cursor_;
        if (chat_menu_has_call()) {
            if (row == 0) {
                call_start(cursor_);
                return true;
            }
            --row;
        }
        if (row == 0) {
            profile_open(cursor_);
        } else if (row == 1) {
            toggle_mute(model_.dialogs[cursor_].id);
        } else if (row == 2) {
            pin_dialog(cursor_);
        } else {
            // Asked, never done on the press: this is the one action in the
            // menu that cannot be taken back.
            const tg3ds::Dialog& chat = model_.dialogs[cursor_];
            if (chat.kind == tg3ds::DialogKind::Saved ||
                chat.kind == tg3ds::DialogKind::Folder) {
                notice_ = tr("Этот чат нельзя удалить",
                             "This chat cannot be deleted");
                notice_until_ms_ = now_ms() + 4000;
            } else {
                delete_chat_confirm_ = true;
                delete_chat_id_ = chat.id;
                // Removing it for the other side is Telegram's to allow only
                // in a private chat; anywhere else the question is not asked.
                delete_chat_both_ = chat.kind == tg3ds::DialogKind::Direct;
            }
        }
    }
    return true;
}

// Pinning is Telegram's own, and the controller says no to the cases it cannot
// carry out — Saved Messages, the archive's row, a chat it has no usable peer
// for. A refusal there is silent, so the ones that can be told apart from here
// are answered in words instead of looking like a dead button.
void Shell::pin_dialog(std::size_t dialog_index) {
    if (dialog_index >= model_.dialogs.size()) return;
    const tg3ds::Dialog& dialog = model_.dialogs[dialog_index];
    if (dialog.kind == tg3ds::DialogKind::Saved ||
        dialog.kind == tg3ds::DialogKind::Folder) {
        notice_ = tr("Этот чат нельзя закрепить", "This chat cannot be pinned");
        notice_until_ms_ = now_ms() + 4000;
        return;
    }
    if (dialog.pin_pending) return;   // one is already in flight
    UiAction action;
    action.type = UiActionType::ToggleDialogPin;
    action.dialog_index = dialog_index;
    action.dialog_id = dialog.id;
    pending_.push_back(std::move(action));
    // The controller answers a refusal in `status` — "Chat pin not changed ·
    // Try again after reconnecting" — and that sentence is worth showing.
    notice_listen_until_ms_ = now_ms() + 2500;
}

void Shell::draw_chat_menu() const {
    if (cursor_ >= model_.dialogs.size()) return;
    const float w = d::width();
    const float list_w = std::round(w * t::metric::kListPaneFraction);
    const tg3ds::Dialog& dialog = model_.dialogs[cursor_];
    const bool muted = dialog_muted(dialog.id);

    // The pin is Telegram's, not this console's — unlike the sound, which is
    // local because the application layer has no notification setting to
    // write. While the server is being asked, the row says so: the answer
    // arrives in an update, not from the press.
    const char* pin_label =
        dialog.pin_pending
            ? tr("Закрепление…", "Pinning…")
            : (dialog.pinned ? tr("Открепить чат", "Unpin chat")
                             : tr("Закрепить чат", "Pin chat"));
    const char* labels[kChatMenuRows + 1];
    std::size_t rows = 0;
    if (chat_menu_has_call()) labels[rows++] = tr("Позвонить", "Call");
    labels[rows++] = tr("Информация о чате", "Chat info");
    labels[rows++] = muted ? tr("Звук: выключен", "Sound: off")
                           : tr("Звук: включён", "Sound: on");
    labels[rows++] = pin_label;
    labels[rows++] = tr("Удалить чат", "Delete chat");

    const float row_h = 36.0f;
    const float pad = 8.0f;
    const float head_h = 30.0f;
    const float panel_w = list_w - 24.0f;
    const float panel_h =
        row_h * static_cast<float>(rows) + pad * 2.0f + head_h;
    const float x = 12.0f;
    const float y = t::metric::kListHeaderHeight + 8.0f;

    // The same panel as the message menu, because it is the same gesture on a
    // different thing: Y over whatever has the focus.
    d::rounded(x - 3.0f, y - 1.0f, panel_w + 6.0f, panel_h + 8.0f, 11.0f,
               t::Color{0x00, 0x00, 0x00, 0x55});
    d::rounded(x, y, panel_w, panel_h, 8.0f, t::kCrust);
    d::ring(x, y, panel_w, panel_h, 8.0f, 1.0f, t::kSurface1);

    const std::string heading =
        d::elide(t::type::kLabel,
                 std::string{"Y  ·  "} + dialog.title, panel_w - 32.0f,
                 d::Face::Bold);
    d::text(x + 16.0f, y + (head_h - t::type::kLabel) / 2.0f, t::type::kLabel,
            t::kOverlay0, heading, d::Face::Bold);

    for (std::size_t i = 0; i < rows; ++i) {
        const float row_y = y + head_h + pad + static_cast<float>(i) * row_h;
        const bool chosen = i == chat_menu_cursor_;
        if (chosen) {
            d::rounded(x + 5.0f, row_y + 2.0f, panel_w - 10.0f, row_h - 4.0f,
                       6.0f, t::kOutgoing);
            d::ring(x + 5.0f, row_y + 2.0f, panel_w - 10.0f, row_h - 4.0f, 6.0f,
                    2.0f, t::kMauve);
        }
        d::text(x + 16.0f, row_y + (row_h - t::type::kPreview) / 2.0f - 1.0f,
                t::type::kPreview, chosen ? t::kText : t::kSubtext1, labels[i]);
        touch_region(x, row_y, panel_w, row_h, Touch::ChatMenuRow, i);
    }
}

// ── Forwarding, frame 02's "↪ Переслать" ────────────────────────────────────
//
// A forward needs somewhere to go, so it is a screen rather than a menu entry
// that acts at once. The list is the chat list again — the same rows, the same
// avatars — with the message above it and the one switch Telegram offers:
// "Hide sender name", which is `drop_author` on the wire.
//
// The application layer refuses a forward to the chat it came from, to a chat
// this account cannot write to, and while another send is in flight. Its
// sentence explains which, and the notice line shows it.

void Shell::forward_open() {
    const std::size_t index = focus_index();
    if (index == kNoMessage) return;
    const tg3ds::Message& message = model_.messages[index];
    if (message.id <= 0 || message.id > 0x7FFFFFFF || message.no_forwards) {
        notice_ = tr("Это сообщение нельзя переслать",
                     "This message cannot be forwarded");
        notice_until_ms_ = now_ms() + 5000;
        return;
    }
    forward_open_ = true;
    actions_open_ = false;
    forward_message_id_ = static_cast<std::int32_t>(message.id);
    // Anywhere but the chat it is already in, which the controller refuses.
    // The first row of the order, which puts the pinned chats first.
    forward_cursor_ = model_.dialogs.size();
    for (const std::size_t index : forward_order()) {
        if (index == model_.selected_dialog) continue;
        forward_cursor_ = index;
        break;
    }
    if (forward_cursor_ >= model_.dialogs.size()) forward_cursor_ = 0;
    forward_top_ = 0;
}

// The destinations, pinned first. Telegram's dialog order already puts the
// pinned chats at the top of the **inbox**, but this list is not that list: it
// holds the archive's chats as well, and everything the address book knows, so
// without this a pinned chat could sit fifty rows down.
//
// Positions in the returned order, not dialog indexes, are what the cursor
// walks; `forward_cursor_` stays a dialog index, because that is what the send
// needs and what the controller checks.
std::vector<std::size_t> Shell::forward_order() const {
    std::vector<std::size_t> order;
    order.reserve(model_.dialogs.size());
    for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
        // The archive's own row is not a chat and cannot receive anything.
        if (model_.dialogs[i].kind == tg3ds::DialogKind::Folder) continue;
        if (model_.dialogs[i].pinned) order.push_back(i);
    }
    for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
        if (model_.dialogs[i].kind == tg3ds::DialogKind::Folder) continue;
        if (!model_.dialogs[i].pinned) order.push_back(i);
    }
    return order;
}

void Shell::forward_send() {
    // Every refusal says which one it is. They were all silent returns, and a
    // silent return is indistinguishable from a button that does nothing —
    // which is exactly how this was reported.
    const auto refuse = [this](const char* ru, const char* en) {
        notice_ = tr(ru, en);
        notice_until_ms_ = now_ms() + 5000;
    };
    if (forward_cursor_ >= model_.dialogs.size()) {
        refuse("Не выбран чат", "No chat chosen");
        return;
    }
    if (model_.selected_dialog >= model_.dialogs.size() || !model_.chat_open) {
        refuse("Исходный чат закрыт", "The source chat is closed");
        return;
    }
    if (forward_cursor_ == model_.selected_dialog) {
        // The controller refuses this outright; saying so here is faster than
        // a round trip that comes back with the same answer.
        refuse("Это тот же чат", "That is the same chat");
        return;
    }
    if (submission_pending_) {
        refuse("Дождитесь предыдущей отправки", "Wait for the previous send");
        return;
    }
    if (forward_message_id_ <= 0) {
        refuse("Сообщение недоступно", "The message is unavailable");
        return;
    }

    UiAction action;
    action.type = UiActionType::ForwardConfirmedMessage;
    // `history_action_matches` again, in full: the source is the open chat,
    // the message travels in `value`, and the topic has to be the live one.
    action.dialog_index = model_.selected_dialog;
    action.dialog_id = model_.dialogs[model_.selected_dialog].id;
    action.topic_id = model_.forum_open ? model_.active_topic_id : 0;
    action.value = forward_message_id_;
    // And the destination, which the controller checks against the same list.
    action.target_dialog_index = forward_cursor_;
    action.target_dialog_id = model_.dialogs[forward_cursor_].id;
    // The one bit: hide the sender.
    action.choices.assign(1, forward_anonymous_ ? 1 : 0);
    // Written down, because every refusal after this point is the
    // controller's and two of them are silent returns — the action simply
    // stops existing, which on screen is a button that does nothing.
    sporegram::log::line(
        "forward: message " + std::to_string(forward_message_id_) + " from " +
        std::to_string(model_.selected_dialog) + "/" +
        std::to_string(model_.dialogs[model_.selected_dialog].id) + " topic " +
        std::to_string(model_.forum_open ? model_.active_topic_id : 0) +
        " to " + std::to_string(forward_cursor_) + "/" +
        std::to_string(model_.dialogs[forward_cursor_].id) +
        (forward_anonymous_ ? " anonymous" : " attributed"));

    pending_.push_back(std::move(action));
    submission_pending_ = true;
    forward_open_ = false;
}

bool Shell::forward_input(std::uint64_t down) {
    if (down & HidNpadButton_B) {
        forward_open_ = false;
        return true;
    }
    const std::vector<std::size_t> order = forward_order();
    if (order.empty()) return true;

    // Where the cursor is in that order, so up and down follow what is drawn
    // rather than the underlying list.
    std::size_t at = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (order[i] == forward_cursor_) {
            at = i;
            break;
        }
    }
    if (down & (HidNpadButton_Down | HidNpadButton_StickLDown)) {
        if (at + 1 < order.size()) forward_cursor_ = order[at + 1];
    }
    if (down & (HidNpadButton_Up | HidNpadButton_StickLUp)) {
        if (at > 0) forward_cursor_ = order[at - 1];
    }
    // Y rather than a row of its own: the switch belongs to the whole send,
    // not to any one chat in the list.
    if (down & HidNpadButton_Y) forward_anonymous_ = !forward_anonymous_;
    if (down & HidNpadButton_A) forward_send();
    return true;
}

void Shell::draw_forward() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    const float head = t::metric::kTopBarHeight + 14.0f;
    d::rect(0, 0, w, head, t::kCrust);
    d::rect(0, head - 1.0f, w, 1.0f, t::kSurface1);
    float head_x = t::metric::kPadding;
    head_x += draw_cap(head_x, head / 2.0f, "B", false, t::type::kLabel, 24.0f) +
              12.0f;
    d::text(head_x, head / 2.0f - t::type::kName * 0.66f, t::type::kName,
            t::kText, tr("Переслать", "Forward"));
    head_x += d::measure(t::type::kName, tr("Переслать", "Forward")) + 16.0f;

    // What is being sent, so the destination is chosen with it in view.
    const std::size_t source = focus_index();
    if (source != kNoMessage) {
        const tg3ds::Message& message = model_.messages[source];
        const std::string who =
            message.outgoing ? tr("Вы", "You")
                             : (message.author.empty()
                                    ? tr("Сообщение", "Message")
                                    : message.author);
        const std::string preview =
            message.text.empty()
                ? (message.attachment.empty() ? tr("Медиа", "Media")
                                              : message.attachment)
                : message.text;
        d::text(head_x, head / 2.0f - t::type::kPreview * 0.66f,
                t::type::kPreview, t::kSubtext0,
                d::elide(t::type::kPreview, who + ": " + preview, w * 0.5f));
    }

    // The switch, at the top where it is read before the destination is
    // chosen rather than after.
    const std::string anon =
        forward_anonymous_ ? tr("Без имени отправителя", "Sender hidden")
                           : tr("С именем отправителя", "Sender shown");
    const float anon_w = d::measure(t::type::kPreview, anon) + 60.0f;
    const float anon_x = w - t::metric::kPadding - anon_w;
    d::rounded(anon_x, head + 10.0f, anon_w, 30.0f, 6.0f,
               forward_anonymous_ ? t::kSection : t::kSurface1);
    d::text(anon_x + 12.0f, head + 10.0f + (30.0f - t::type::kPreview) / 2.0f,
            t::type::kPreview, t::kText, anon);
    {
        const float track_x = anon_x + anon_w - 44.0f;
        d::rounded(track_x, head + 16.0f, 34.0f, 18.0f, 9.0f,
                   forward_anonymous_ ? t::kMauve : t::kSurface2);
        d::circle(track_x + (forward_anonymous_ ? 25.0f : 9.0f), head + 25.0f,
                  6.0f, forward_anonymous_ ? t::kCrust : t::kSubtext0);
    }
    touch_region(anon_x, head + 10.0f, anon_w, 30.0f, Touch::ForwardAnon);

    // The destinations.
    const float row_h = t::metric::kRowHeight;
    const float list_top = head + 52.0f;
    const auto visible =
        static_cast<std::size_t>(std::max(1.0f, (h - list_top) / row_h));

    // Pinned chats first — the scroll therefore counts positions in that
    // order, not indexes into the model's list.
    const std::vector<std::size_t> order = forward_order();
    std::size_t cursor_at = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        if (order[i] == forward_cursor_) {
            cursor_at = i;
            break;
        }
    }
    std::size_t top = forward_top_;
    if (cursor_at < top) top = cursor_at;
    if (cursor_at >= top + visible) top = cursor_at - visible + 1;
    forward_top_ = top;

    float y = list_top;
    for (std::size_t slot = top; slot < order.size() && y < h;
         ++slot, y += row_h) {
        const std::size_t i = order[slot];
        const tg3ds::Dialog& dialog = model_.dialogs[i];
        // The source chat is drawn but never chosen: the controller refuses a
        // forward into the chat it came from, and a row that looks available
        // and then fails is worse than one that says so.
        const bool same = i == model_.selected_dialog;
        const bool chosen = i == forward_cursor_ && !same;
        if (chosen) {
            d::rounded(8.0f, y + 2.0f, w - 16.0f, row_h - 4.0f, 8.0f,
                       t::kSurface0);
        }
        const float cx = t::metric::kPadding + t::metric::kAvatarRadius;
        const float cy = y + row_h / 2.0f;
        d::circle(cx, cy, t::metric::kAvatarRadius, avatar_color(dialog.id));
        const tg3ds::AvatarKey key{model_.account_id, dialog.id,
                                   dialog.photo.id};
        if (!(dialog.photo.known && key.valid() &&
              tg3ds::ui::draw_avatar_photo(key, cx, cy,
                                           t::metric::kAvatarRadius))) {
            const std::string mark = initials(dialog.title);
            d::text(cx - d::measure(t::type::kName, mark) / 2.0f,
                    cy - t::type::kName * 0.72f, t::type::kName, t::kCrust,
                    mark, d::Face::Bold);
        }
        const float text_x = cx + t::metric::kAvatarRadius + 14.0f;
        float title_x = text_x;
        float title_w = w - text_x - 120.0f;
        if (dialog.pinned) {
            draw_pin_mark(title_x, y + 20.0f + t::type::kName * 0.5f,
                          same ? t::kOverlay0 : t::kMauve);
            title_x += 15.0f;
            title_w -= 15.0f;
        }
        d::text(title_x, y + 20.0f, t::type::kName,
                same ? t::kOverlay0 : t::kText,
                d::elide(t::type::kName, dialog.title, title_w));
        if (same) {
            const std::string note = tr("это тот же чат", "the same chat");
            d::text(w - t::metric::kPadding - d::measure(t::type::kMeta, note),
                    y + 24.0f, t::type::kMeta, t::kOverlay0, note);
        } else {
            touch_region(0.0f, y, w, row_h, Touch::ForwardTarget, i);
        }
    }
}

// ── Listening to one ────────────────────────────────────────────────────────
//
// The player is the video one: a voice message is an Ogg Opus file, which the
// same ffmpeg that decodes the clips reads without being told anything new.
// What it needed was permission to open a file with no picture in it, and an
// instruction not to loop — a clip in a chat repeats, speech must not.

void Shell::stop_playback() {
    if (audio_play_id_ == 0) return;
    audio_play_id_ = 0;
    audio_download_id_ = 0;
    audio_error_.clear();
    video::close();
}

// Called every frame while something is playing: the file may still be coming
// down, and the message may scroll out of the loaded history entirely.
void Shell::playback_pump() {
    if (audio_play_id_ == 0) return;
    // The viewer owns the player; a picture opened over a voice message would
    // otherwise be fighting it for the same decoder.
    if (viewer_open_) {
        stop_playback();
        return;
    }

    std::size_t index = kNoMessage;
    for (std::size_t i = 0; i < model_.messages.size(); ++i) {
        if (model_.messages[i].id != audio_play_id_) continue;
        index = i;
        break;
    }
    if (index == kNoMessage) {
        stop_playback();
        return;
    }
    const tg3ds::Message& message = model_.messages[index];

    if (video::active()) {
        // Nobody draws a sound, and drawing is what used to drive the
        // decoder — so speech opened, sat there and played nothing at all.
        video::advance();
        if (video::finished()) stop_playback();
        return;
    }

    using S = tg3ds::MediaTransferState;
    if (message.media.transfer_state == S::Ready &&
        !message.media.local_path.empty()) {
        std::string error;
        if (!video::open(message.media.local_path, error, /*loop=*/false)) {
            audio_error_ = error.empty() ? tr("Не воспроизвести",
                                              "Cannot play this")
                                         : error;
            const std::int64_t failed = audio_play_id_;
            stop_playback();
            (void)failed;
            notice_ = audio_error_;
            notice_until_ms_ = now_ms() + 5000;
        }
        return;
    }

    // Not on the card yet. One request, and then the wait is the transfer's
    // own progress rather than a second ask every frame.
    const bool coming = message.media.transfer_state == S::Downloading ||
                        message.media.transfer_state == S::Queued;
    if (!coming && audio_download_id_ != message.id) {
        audio_download_id_ = message.id;
        UiAction action;
        action.type = UiActionType::DownloadMedia;
        // A **message** index for this action, unlike the history contract.
        action.dialog_index = index;
        pending_.push_back(std::move(action));
    }
}

// ── A voice message, an audio file, a call ──────────────────────────────────
//
// Each of these was a sentence in the bubble — "Voice message", "Call" — which
// says what it is and offers nothing. They are rows now: something to press,
// the length, and for speech the envelope Telegram itself sends with it.

bool Shell::is_voice_row(const tg3ds::Message& message) {
    return message.media.kind == tg3ds::MediaKind::Voice ||
           message.media.kind == tg3ds::MediaKind::Audio;
}

bool Shell::is_call_row(const tg3ds::Message& message) {
    // The parser reduces `messageActionPhoneCall` to this one word, and a
    // service message is the only place it appears.
    return message.service && message.attachment == "Call";
}

float Shell::voice_row_height() { return 46.0f; }

void Shell::draw_voice_row(const tg3ds::Message& message, float x, float y,
                           float w) const {
    const float height = voice_row_height();
    const bool playing = audio_play_id_ == message.id && video::active();
    const float radius = 16.0f;
    const float cx = x + radius;
    const float cy = y + height / 2.0f;

    d::circle(cx, cy, radius, t::kMauve);
    if (playing) {
        // Two bars: the same mark every player uses for "stop this".
        d::rect(cx - 5.0f, cy - 6.0f, 3.5f, 12.0f, t::kCrust);
        d::rect(cx + 1.5f, cy - 6.0f, 3.5f, 12.0f, t::kCrust);
    } else {
        // A triangle from columns, because U+25B6 is not in these faces.
        for (int i = 0; i < 9; ++i) {
            const float half = 6.0f - static_cast<float>(i) * 0.65f;
            d::rect(cx - 4.0f + static_cast<float>(i), cy - half, 1.0f,
                    half * 2.0f, t::kCrust);
        }
    }

    // The envelope Telegram sends with every voice message: a hundred
    // five-bit amplitudes. An audio file has none, and gets a flat line rather
    // than an invented shape.
    const float wave_x = cx + radius + 12.0f;
    const float wave_w = std::max(40.0f, w - (wave_x - x) - 52.0f);
    const std::vector<std::uint8_t> levels =
        tg3ds::app::voice_note::unpack_waveform_5bit(message.media.waveform);
    const float done =
        playing && video::duration() > 0.0
            ? static_cast<float>(std::min(1.0, video::position() /
                                                   video::duration()))
            : 0.0f;
    const int bars = 34;
    const float bar_w = wave_w / static_cast<float>(bars);
    for (int i = 0; i < bars; ++i) {
        float level = 0.35f;
        if (!levels.empty()) {
            const std::size_t at =
                static_cast<std::size_t>(i) * levels.size() /
                static_cast<std::size_t>(bars);
            level = static_cast<float>(levels[std::min(at, levels.size() - 1)]) /
                    31.0f;
        }
        const float bar_h = 4.0f + level * 22.0f;
        const float bx = wave_x + static_cast<float>(i) * bar_w;
        const bool behind =
            done > 0.0f && static_cast<float>(i) / static_cast<float>(bars) < done;
        d::rounded(bx, cy - bar_h / 2.0f, std::max(1.5f, bar_w - 2.0f), bar_h,
                   1.0f, behind ? t::kMauve : t::kSurface2);
    }

    // The length, or where playback has got to.
    const int seconds =
        playing ? static_cast<int>(video::position())
                : message.media.duration;
    char clock[16] = {};
    std::snprintf(clock, sizeof(clock), "%d:%02d", seconds / 60, seconds % 60);
    d::text(x + w - d::measure(t::type::kMeta, clock), cy - t::type::kMeta * 0.7f,
            t::type::kMeta, t::kSubtext0, clock);
}

void Shell::draw_call_row(const tg3ds::Message& message, float x, float y,
                          float w) const {
    const float height = voice_row_height();
    const float radius = 15.0f;
    const float cx = x + radius;
    const float cy = y + height / 2.0f;
    d::circle(cx, cy, radius, t::kSection);
    // The same handset the conversation's header wears, so the two read as one
    // idea.
    const float r = radius;
    d::rounded(cx - r * 0.62f, cy - r * 0.62f, r * 0.5f, r * 0.5f, 3.0f,
               t::kText);
    d::rounded(cx + r * 0.12f, cy + r * 0.12f, r * 0.5f, r * 0.5f, 3.0f,
               t::kText);
    d::rect(cx - r * 0.24f, cy - r * 0.08f, r * 0.5f, 2.5f, t::kText);

    const std::string what = message.outgoing ? tr("Исходящий звонок",
                                                   "Outgoing call")
                                              : tr("Входящий звонок",
                                                   "Incoming call");
    d::text(cx + radius + 12.0f, cy - t::type::kPreview * 0.75f,
            t::type::kPreview, t::kText, what);
    // The application layer gives a call no duration of its own, so nothing is
    // invented here; the time under it is the message's own stamp.
    (void)w;
}

// ── A call, frame 04 ────────────────────────────────────────────────────────
//
// The frame is drawn at 1920; this interface is laid out at 1280, so its
// measurements are two thirds of the frame's — 96 → 64, 132 → 88, 82 → 55.

namespace {

// The two of the frame's five controls this console can actually perform. A
// camera it does not have, and there is nothing to share a screen from.
//
// `glyph` was a letter — "m" and "x" — standing in for an icon. A lower-case m
// on a round button is not a microphone to anybody, which is the whole of what
// "фиг ты поймёшь куда нажимать" was about. They are drawn shapes now, and the
// one that hangs up is red, as it is on every telephone ever made.
struct CallControl {
    const char* ru;
    const char* en;
};
constexpr CallControl kCallControls[] = {
    {"Микрофон", "Microphone"},
    {"Завершить", "End"},
};
constexpr std::size_t kCallControlCount =
    sizeof(kCallControls) / sizeof(kCallControls[0]);

const char* call_phase_words(tg3ds::calls::CallPhase phase) {
    using P = tg3ds::calls::CallPhase;
    switch (phase) {
        case P::Idle: return "";
        case P::Incoming: return tr("Входящий звонок", "Incoming call");
        case P::Preparing: return tr("Подготовка", "Preparing");
        case P::Dialing: return tr("Набор", "Dialling");
        case P::Ringing: return tr("Звоним", "Ringing");
        case P::Exchanging: return tr("Обмен ключами", "Exchanging keys");
        case P::Connecting: return tr("Соединение", "Connecting");
        case P::Active: return tr("Разговор", "In call");
        case P::Ended: return tr("Звонок завершён", "Call ended");
        case P::Failed: return tr("Звонок не состоялся", "Call failed");
    }
    return "";
}

}  // namespace

void Shell::choose_language(bool russian) {
    const Lang wanted = russian ? Lang::Ru : Lang::En;
    if (language() == wanted) return;
    set_language(wanted);
    // `UiPreferences` numbers them the other way round: 1 is Russian.
    preferences_.language = russian ? 1 : 0;
    if (!preferences_path_.empty()) {
        (void)tg3ds::ui::save_preferences(preferences_path_, preferences_);
    }
}

bool Shell::showing_call() const {
    return model_.call.visible() && !call_minimised_;
}

void Shell::call_start(std::size_t index) {
    if (index >= model_.dialogs.size()) return;
    if (model_.dialogs[index].kind != tg3ds::DialogKind::Direct) {
        notice_ = tr("Звонить можно только человеку",
                     "Only a person can be called");
        notice_until_ms_ = now_ms() + 5000;
        return;
    }
    UiAction action;
    action.type = UiActionType::StartCall;
    // The controller checks all three against its own list before dialling.
    action.account_id = model_.account_id;
    action.dialog_index = index;
    action.dialog_id = model_.dialogs[index].id;
    pending_.push_back(std::move(action));
    profile_open_ = false;
    call_minimised_ = false;
    call_cursor_ = 0;
    // It answers a refusal in words — "This chat cannot receive calls",
    // "Connect to Telegram first" — and those are the whole answer.
    notice_listen_until_ms_ = now_ms() + 4000;
}

bool Shell::call_input(std::uint64_t down) {
    const tg3ds::calls::CallView& call = model_.call;
    using P = tg3ds::calls::CallPhase;

    // An ended call is a screen with one thing left to do.
    if (!call.active()) {
        if (down & (HidNpadButton_A | HidNpadButton_B)) {
            UiAction close;
            close.type = UiActionType::CloseCall;
            close.account_id = model_.account_id;
            pending_.push_back(std::move(close));
            call_minimised_ = false;
        }
        return true;
    }

    if (call.phase == P::Incoming) {
        // The frame gives the row to the controls; an incoming call has only
        // the two answers, and they are the two buttons everyone reaches for.
        if (down & HidNpadButton_A) {
            UiAction accept;
            accept.type = UiActionType::AcceptCall;
            accept.account_id = model_.account_id;
            pending_.push_back(std::move(accept));
        }
        if (down & HidNpadButton_B) {
            UiAction hangup;
            hangup.type = UiActionType::HangupCall;
            hangup.account_id = model_.account_id;
            pending_.push_back(std::move(hangup));
        }
        return true;
    }

    if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
        call_cursor_ = (call_cursor_ + 1) % kCallControlCount;
    }
    if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
        call_cursor_ =
            (call_cursor_ + kCallControlCount - 1) % kCallControlCount;
    }
    if (down & HidNpadButton_A) {
        UiAction action;
        action.account_id = model_.account_id;
        action.type = call_cursor_ == 0 ? UiActionType::MuteCall
                                        : UiActionType::HangupCall;
        pending_.push_back(std::move(action));
    }
    // The frame's own binding: B puts the call away rather than ending it.
    if (down & HidNpadButton_B) call_minimised_ = true;
    return true;
}

void Shell::draw_call() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    const tg3ds::calls::CallView& call = model_.call;
    d::vgradient(0, 0, w, h, t::kCrust, t::kGroundBottom);

    // The frame's top strip: a pill saying the line is secure, and the clock.
    const float bar = 64.0f;
    {
        const std::string secure =
            call.phase == tg3ds::calls::CallPhase::Active
                ? tr("Соединение защищено", "The line is secure")
                : call_phase_words(call.phase);
        const float pill_w = d::measure(t::type::kPreview, secure) + 56.0f;
        d::rounded(37.0f, (bar - 30.0f) / 2.0f, pill_w, 30.0f, 15.0f,
                   t::kOutgoing);
        d::circle(37.0f + 18.0f, bar / 2.0f, 5.0f, t::kMauve);
        d::text(37.0f + 32.0f, (bar - t::type::kPreview) / 2.0f,
                t::type::kPreview, t::kText, secure);
    }

    // Left: the encryption key. Four emoji, and the sentence that says what
    // they are for — the single most important thing on this screen, and the
    // reason the frame gives it a card of its own.
    const float card_x = 37.0f;
    const float card_y = 85.0f;
    const float card_w = 280.0f;
    {
        const std::string heading = tr("КЛЮЧ ШИФРОВАНИЯ", "ENCRYPTION KEY");
        const std::string why =
            tr("Сверьте четыре эмодзи с собеседником — если совпали, звонок "
               "никто не слушает.",
               "Check these four with the other side — if they match, nobody "
               "is listening.");
        const float tile = 55.0f;
        const float card_h = 42.0f + tile + 74.0f;
        d::rounded(card_x, card_y, card_w, card_h, 10.0f, t::kSurface0);
        d::text(card_x + 18.0f, card_y + 14.0f, t::type::kMeta, t::kMauve,
                heading);
        for (std::size_t i = 0; i < call.verification.size(); ++i) {
            const float tx =
                card_x + 18.0f + static_cast<float>(i) * (tile + 8.0f);
            d::rounded(tx, card_y + 42.0f, tile, tile, 6.0f, t::kSurface1);
            const std::string& glyph = call.verification[i];
            if (glyph.empty()) continue;
            d::text(tx + (tile - d::measure(t::type::kTitle, glyph)) / 2.0f,
                    card_y + 42.0f + (tile - t::type::kTitle) / 2.0f,
                    t::type::kTitle, t::kText, glyph);
        }
        // Wrapped to the card rather than elided: this sentence is an
        // instruction, and half of it is no instruction at all.
        float ty = card_y + 42.0f + tile + 10.0f;
        std::string line;
        std::string word;
        for (std::size_t i = 0; i <= why.size(); ++i) {
            const char ch = i < why.size() ? why[i] : ' ';
            if (ch != ' ') {
                word.push_back(ch);
                continue;
            }
            const std::string candidate =
                line.empty() ? word : line + " " + word;
            if (d::measure(t::type::kMeta, candidate) > card_w - 36.0f &&
                !line.empty()) {
                d::text(card_x + 18.0f, ty, t::type::kMeta, t::kSubtext0, line);
                ty += d::line_height(t::type::kMeta);
                line = word;
            } else {
                line = candidate;
            }
            word.clear();
        }
        if (!line.empty()) {
            d::text(card_x + 18.0f, ty, t::type::kMeta, t::kSubtext0, line);
        }
    }

    // Centre: whom, and for how long.
    {
        const float cx = w / 2.0f;
        const float cy = bar + (h - bar) * 0.42f;
        const float radius = 86.0f;
        d::circle(cx, cy, radius + 2.0f, t::kMauve);
        d::circle(cx, cy, radius, t::kSection);
        const std::string mark = initials(call.title);
        d::text(cx - d::measure(t::type::kTitle, mark) / 2.0f,
                cy - t::type::kTitle * 0.7f, t::type::kTitle, t::kText, mark,
                d::Face::Bold);

        const std::string& name = call.title;
        d::text(cx - d::measure(t::type::kName, name) / 2.0f,
                cy + radius + 18.0f, t::type::kName, t::kText, name);

        std::string under = call_phase_words(call.phase);
        if (call.phase == tg3ds::calls::CallPhase::Active) {
            char clock[16] = {};
            std::snprintf(clock, sizeof(clock), "%u:%02u",
                          call.duration_seconds / 60U,
                          call.duration_seconds % 60U);
            under = clock;
        }
        if (call.muted) under += tr("  ·  микрофон выключен", "  ·  muted");
        if (call.remote_muted) {
            under += tr("  ·  собеседник молчит", "  ·  they are muted");
        }
        d::text(cx - d::measure(t::type::kPreview, under) / 2.0f,
                cy + radius + 46.0f, t::type::kPreview, t::kMauve, under);

        if (!call.detail.empty()) {
            d::text(cx - d::measure(t::type::kMeta, call.detail) / 2.0f,
                    cy + radius + 70.0f, t::type::kMeta, t::kSubtext0,
                    call.detail);
        }
    }

    // An incoming call: two answers, each wearing the button that gives it.
    // "Where do I press" is the only question this screen has to answer, and a
    // caption at the bottom of the screen was not answering it.
    if (call.phase == tg3ds::calls::CallPhase::Incoming) {
        const float bw = 210.0f;
        const float bh = 54.0f;
        const float by = h - bh - 78.0f;
        const std::string answer = tr("Ответить", "Answer");
        const std::string decline = tr("Отклонить", "Decline");
        const float ax = w / 2.0f - bw - 12.0f;
        const float dx = w / 2.0f + 12.0f;
        // Green answers, red declines, and each wears its own key cap: the two
        // colours are what a telephone has meant for fifty years, and the cap
        // is what turns a coloured slab into something with a button behind it.
        draw_key_button(ax, by, bw, bh, "A", answer, t::kGreen, t::kCrust);
        touch_region(ax, by, bw, bh, Touch::CallControl, 2);
        draw_key_button(dx, by, bw, bh, "B", decline, t::kRed, t::kCrust);
        touch_region(dx, by, bw, bh, Touch::CallControl, 3);
    }

    // The control row, the frame's one row, with the focus on the microphone.
    if (call.active() && call.phase != tg3ds::calls::CallPhase::Incoming) {
        const float side = 88.0f;
        const float gap = 46.0f;
        const float total = kCallControlCount * side + (kCallControlCount - 1) * gap;
        float x = (w - total) / 2.0f;
        const float y = h - side - 78.0f;
        for (std::size_t i = 0; i < kCallControlCount; ++i) {
            const bool focused = i == call_cursor_;
            const bool off = i == 0 && call.muted;
            const bool hangup = i == 1;
            const float ccx = x + side / 2.0f;
            const float ccy = y + side / 2.0f;
            d::circle(ccx, ccy, side / 2.0f,
                      focused ? t::kMauve : t::kSurface1);
            d::circle(ccx, ccy, side / 2.0f - 2.0f,
                      hangup ? t::kRed : (off ? t::kSurface2 : t::kSurface0));
            const t::Color ink = hangup ? t::kCrust
                                        : (off ? t::kOverlay0 : t::kText);
            if (hangup) {
                // A handset lying down: the same two ends and bar as the one
                // in the conversation's header, tipped over. Nothing else on a
                // telephone means "end the call".
                d::rounded(ccx - 19.0f, ccy + 2.0f, 12.0f, 12.0f, 4.0f, ink);
                d::rounded(ccx + 7.0f, ccy + 2.0f, 12.0f, 12.0f, 4.0f, ink);
                d::rect(ccx - 10.0f, ccy + 4.0f, 20.0f, 4.0f, ink);
                d::rect(ccx - 3.0f, ccy - 14.0f, 6.0f, 12.0f, ink);
            } else {
                d::rounded(ccx - 7.0f, ccy - 20.0f, 14.0f, 24.0f, 7.0f, ink);
                d::ring(ccx - 13.0f, ccy - 9.0f, 26.0f, 22.0f, 11.0f, 3.0f, ink);
                d::rect(ccx - 2.0f, ccy + 13.0f, 4.0f, 7.0f, ink);
                if (off) {
                    // The stroke through it, in the colour that means stopped.
                    for (int s = 0; s < 40; ++s) {
                        d::rect(ccx - 20.0f + static_cast<float>(s),
                                ccy + 20.0f - static_cast<float>(s), 3.0f, 3.0f,
                                t::kRed);
                    }
                }
            }
            const std::string label =
                i == 0 && call.muted
                    ? tr("Включить микрофон", "Unmute")
                    : tr(kCallControls[i].ru, kCallControls[i].en);
            d::text(x + (side - d::measure(t::type::kMeta, label)) / 2.0f,
                    y + side + 10.0f, t::type::kMeta,
                    focused ? t::kText : t::kSubtext0, label);
            // The deck's own badge, on the cell rather than only in the hint
            // bar: the one the focus is on says "A" out loud, so pressing it
            // is not something to work out.
            if (focused) {
                draw_cap(ccx - t::metric::kKeyCapHeight / 2.0f,
                         y - t::metric::kKeyCapHeight / 2.0f - 8.0f, "A", true,
                         t::type::kHint);
            }
            touch_region(x, y, side, side + 24.0f, Touch::CallControl, i);
            x += side + gap;
        }
    }
}

// ── The transcription ───────────────────────────────────────────────────────

void Shell::transcript_pump() {
    if (model_.transcription_serial == transcript_serial_) return;
    transcript_serial_ = model_.transcription_serial;
    if (!model_.transcription_text.empty()) {
        transcript_open_ = true;
        return;
    }
    if (!model_.transcription_error.empty()) {
        // The usual one is Telegram telling a non-Premium account no, and its
        // own words say it better than any sentence written here.
        notice_ = model_.transcription_error;
        notice_until_ms_ = now_ms() + 6000;
        return;
    }
    if (model_.transcription_pending) {
        notice_ = tr("Расшифровывается…", "Transcribing…");
        notice_until_ms_ = now_ms() + 4000;
    }
}

bool Shell::transcript_input(std::uint64_t down) {
    if (down & (HidNpadButton_B | HidNpadButton_A)) transcript_open_ = false;
    return true;
}

void Shell::draw_transcript() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    d::vgradient(0, 0, w, h, t::kCrust, t::kGroundBottom);

    const std::string title = tr("Расшифровка", "Transcription");
    d::text(t::metric::kPadding, 12.0f, t::type::kName, t::kText, title);
    if (model_.transcription_pending) {
        const std::string more = tr("…ещё не закончена", "…not finished yet");
        d::text(t::metric::kPadding + d::measure(t::type::kName, title) + 12.0f,
                16.0f, t::type::kMeta, t::kSubtext0, more);
    }

    // Wrapped by hand rather than through the rich-text engine: this is plain
    // text with no entities, and the engine's document cache is keyed to
    // messages.
    {
        const std::string close = tr("B · Закрыть", "B · Close");
        const float bw = d::measure(t::type::kPreview, close) + 28.0f;
        const float bx = w - t::metric::kPadding - bw;
        d::rounded(bx, 8.0f, bw, 30.0f, 8.0f, t::kSurface1);
        d::text(bx + 14.0f, 8.0f + (30.0f - t::type::kPreview) / 2.0f,
                t::type::kPreview, t::kText, close);
        touch_region(bx, 8.0f, bw, 30.0f, Touch::Dismiss);
    }

    const float top = t::metric::kTopBarHeight + 10.0f;
    const float column = w - t::metric::kPadding * 2.0f;
    float y = top;
    const float step = d::line_height(t::type::kPreview);
    std::string line;
    std::string word;
    const auto flush_line = [&]() {
        if (y + step > h - 10.0f) return;
        d::text(t::metric::kPadding, y, t::type::kPreview, t::kText, line);
        y += step;
        line.clear();
    };
    for (std::size_t i = 0; i <= model_.transcription_text.size(); ++i) {
        const char ch =
            i < model_.transcription_text.size()
                ? model_.transcription_text[i]
                : ' ';
        // Whole words, and never in the middle of a UTF-8 sequence: a break
        // between the two bytes of a Cyrillic letter draws as a broken glyph.
        if (ch != ' ' && ch != '\n') {
            word.push_back(ch);
            continue;
        }
        const std::string candidate = line.empty() ? word : line + " " + word;
        if (d::measure(t::type::kPreview, candidate) > column &&
            !line.empty()) {
            flush_line();
            line = word;
        } else {
            line = candidate;
        }
        word.clear();
        if (ch == '\n') flush_line();
    }
    if (!line.empty()) flush_line();
}

// ── A voice message ─────────────────────────────────────────────────────────
//
// The recorder itself is AAhead's: Opus in an Ogg container, a 5-bit waveform
// and an md5, all of which the send path verifies. Only the microphone half is
// ours, because this console has none built in.

void Shell::voice_start() {
    if (voice_open_ || !model_.chat_open || !model_.can_compose) {
        if (!model_.can_compose) {
            notice_ = tr("Сюда нельзя отправлять", "You cannot post here");
            notice_until_ms_ = now_ms() + 5000;
        }
        return;
    }
    // The controller only accepts a path under its own voice folder, and
    // refuses anything with "..", so the name is a number and nothing else.
    voice_path_ = std::string{"sdmc:/switch/ayugram-nx/voice/"} +
                  std::to_string(now_ms()) + ".ogg";
    std::string error;
    if (!tg3ds::ui::start_voice_recorder(voice_path_, error)) {
        voice_path_.clear();
        notice_ = error.empty()
                      ? tr("Не удалось начать запись", "Could not start recording")
                      : error;
        notice_until_ms_ = now_ms() + 6000;
        return;
    }
    voice_open_ = true;
    voice_started_ms_ = now_ms();
    actions_open_ = false;
}

void Shell::voice_send() {
    tg3ds::ui::VoiceRecordingResult result;
    std::string error;
    const bool ready = tg3ds::ui::finish_voice_recorder(result, error);
    voice_open_ = false;
    if (!ready) {
        // "Hold a little longer to record" is the usual one, and it is the
        // recorder's own sentence rather than a guess at what went wrong.
        notice_ = error.empty() ? tr("Запись не получилась",
                                     "The recording did not work")
                                : error;
        notice_until_ms_ = now_ms() + 6000;
        tg3ds::ui::discard_voice_recording(voice_path_);
        voice_path_.clear();
        return;
    }
    if (submission_pending_) {
        notice_ = tr("Дождитесь предыдущей отправки",
                     "Wait for the previous send");
        notice_until_ms_ = now_ms() + 5000;
        tg3ds::ui::discard_voice_recording(result.path);
        voice_path_.clear();
        return;
    }

    UiAction action;
    action.type = UiActionType::ComposeVoice;
    // The Compose family ignores `dialog_index`; what it reads is the open
    // conversation and the topic, and the topic has to be the live one.
    action.topic_id = model_.forum_open ? model_.active_topic_id : 0;
    action.path = result.path;
    action.media_duration = result.duration;
    action.media_waveform = result.waveform;
    action.media_checksum = result.md5_checksum;
    submission_pending_ = true;
    pending_.push_back(std::move(action));
    voice_path_.clear();
}

void Shell::voice_cancel() {
    voice_open_ = false;
    tg3ds::ui::cancel_voice_recorder();
    tg3ds::ui::discard_voice_recording(voice_path_);
    voice_path_.clear();
}

bool Shell::voice_input(std::uint64_t down) {
    if (down & HidNpadButton_B) {
        voice_cancel();
        return true;
    }
    if (down & HidNpadButton_A) {
        voice_send();
        return true;
    }
    return true;
}

void Shell::draw_voice() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    const float panel_w = std::min(w - 80.0f, 560.0f);
    const float panel_h = 190.0f;
    const float x = (w - panel_w) / 2.0f;
    const float y = (h - panel_h) / 2.0f;

    // The conversation behind it stays visible and dimmed, so a recording reads
    // as something happening *in* the chat rather than as a screen of its own.
    d::rect(0, 0, w, d::height(), t::Color{0x0B, 0x0C, 0x13, 0xBB});
    d::rounded(x - 4.0f, y - 2.0f, panel_w + 8.0f, panel_h + 10.0f, 16.0f,
               t::Color{0x00, 0x00, 0x00, 0x66});
    d::rounded(x, y, panel_w, panel_h, 12.0f, t::kCrust);
    d::ring(x, y, panel_w, panel_h, 12.0f, 2.0f, t::kMauve);

    const std::string title = tr("Голосовое сообщение", "Voice message");
    d::text(x + (panel_w - d::measure(t::type::kTitle, title)) / 2.0f,
            y + 18.0f, t::type::kTitle, t::kText, title);

    // Minutes and seconds, from the encoder's own frame count — not from a
    // clock, so what is shown is what was actually recorded.
    const std::uint64_t elapsed = tg3ds::ui::voice_recorder_elapsed_ms();
    const std::uint64_t seconds = elapsed / 1000U;
    char clock[16] = {};
    std::snprintf(clock, sizeof(clock), "%llu:%02llu",
                  static_cast<unsigned long long>(seconds / 60U),
                  static_cast<unsigned long long>(seconds % 60U));
    d::text(x + (panel_w - d::measure(t::type::kName, clock)) / 2.0f,
            y + 56.0f, t::type::kName, t::kSubtext0, clock);

    // The level, as a row of bars that rise with the voice. It is the only
    // proof on screen that the microphone is hearing anything at all.
    const auto level = static_cast<float>(tg3ds::ui::voice_recorder_level());
    const int bars = 24;
    const float bar_w = (panel_w - 64.0f) / static_cast<float>(bars);
    for (int i = 0; i < bars; ++i) {
        // A little taller in the middle, so a steady level still looks like a
        // waveform rather than a wall.
        const float middle =
            1.0f - std::fabs(static_cast<float>(i) -
                             static_cast<float>(bars) / 2.0f) /
                       (static_cast<float>(bars) / 2.0f);
        const float height =
            6.0f + (level / 255.0f) * 46.0f * (0.45f + 0.55f * middle);
        const float bx = x + 32.0f + static_cast<float>(i) * bar_w;
        d::rounded(bx, y + 132.0f - height, bar_w - 3.0f, height, 2.0f,
                   t::kMauve);
    }

    // Two buttons, drawn as buttons and reachable with a finger. A caption
    // that only names the pad is half an interface on a console with a
    // touchscreen.
    {
        const float bw = 168.0f;
        const float bh = 42.0f;
        const float by = y + panel_h - bh - 14.0f;
        const float send_x = x + panel_w / 2.0f - bw - 8.0f;
        const float cancel_x = x + panel_w / 2.0f + 8.0f;
        draw_key_button(send_x, by, bw, bh, "A",
                        tr("Отправить", "Send"), t::kMauve, t::kCrust);
        touch_region(send_x, by, bw, bh, Touch::VoiceSend);
        draw_key_button(cancel_x, by, bw, bh, "B", tr("Отмена", "Cancel"),
                        t::kSurface2, t::kCapText, true);
        touch_region(cancel_x, by, bw, bh, Touch::VoiceCancel);
    }

    // Not a diagnostic — a fact the recording cannot hide. When two seconds
    // have passed and the device has produced nothing at all, the recording is
    // silence, and saying so here beats letting it run and refusing it at the
    // end with "hold a little longer".
    if (now_ms() - voice_started_ms_ > 2000U &&
        tg3ds::ui::voice_recorder_samples() == 0) {
        const std::string deaf =
            tr("Консоль не слышит микрофон", "The console hears no microphone");
        d::text(x + (panel_w - d::measure(t::type::kMeta, deaf)) / 2.0f,
                y + panel_h + 8.0f, t::type::kMeta, t::kMauve, deaf);
    }
}

// ── A website or a mini-app, handed to the phone ────────────────────────────

void Shell::link_open(std::string url, std::string title) {
    if (url.empty()) return;
    link_url_ = std::move(url);
    link_title_ = std::move(title);
    link_open_ = true;
    actions_open_ = false;
}

bool Shell::link_input(std::uint64_t down) {
    // The console's web applet was tried and dropped: from hbmenu's applet
    // mode it cannot be launched at all, and the shop-context variant is what
    // produced Horizon's "эта функция недоступна". A code the phone reads is
    // the whole screen now.
    if (down & HidNpadButton_B) {
        link_open_ = false;
        link_url_.clear();
        link_title_.clear();
    }
    return true;
}

void Shell::draw_link() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    d::vgradient(0, 0, w, h, t::kCrust, t::kGroundBottom);

    const float head = t::metric::kTopBarHeight + 14.0f;
    d::text(t::metric::kPadding, 12.0f, t::type::kName, t::kText,
            link_title_.empty() ? tr("Ссылка", "Link") : link_title_);

    tg3ds::ui::QrCode qr;
    std::string error;
    const bool have_qr = tg3ds::ui::encode_qr_payload(link_url_, qr, error);

    const float side = std::min(w, h - head) * 0.52f;
    const float x = (w - side) / 2.0f;
    const float y = head + 16.0f;

    if (have_qr) {
        // The quiet zone is part of the specification, not decoration: without
        // a light margin many scanners will not find the symbol at all.
        const float quiet = side * 0.06f;
        d::rect(x - quiet, y - quiet, side + quiet * 2.0f, side + quiet * 2.0f,
                t::Color{0xFF, 0xFF, 0xFF, 0xFF});
        const float module = side / static_cast<float>(tg3ds::ui::QrCode::kSize);
        for (int my = 0; my < tg3ds::ui::QrCode::kSize; ++my) {
            for (int mx = 0; mx < tg3ds::ui::QrCode::kSize; ++mx) {
                if (!qr.dark(mx, my)) continue;
                // Ceil the module size so neighbouring dark cells meet; a
                // fractional gap between them reads as noise to a scanner.
                d::rect(x + static_cast<float>(mx) * module,
                        y + static_cast<float>(my) * module, std::ceil(module),
                        std::ceil(module), t::Color{0x11, 0x11, 0x1B, 0xFF});
            }
        }
    } else {
        d::rounded(x, y, side, side, 12.0f, t::kSurface0);
        // The encoder's own sentence. An address too long for one symbol is a
        // real answer, and inventing a truncated code that scans to the wrong
        // place would be worse than none.
        const std::string why =
            error.empty() ? tr("Адрес не помещается в код",
                               "The address does not fit in a code")
                          : error;
        d::text(x + (side - d::measure(t::type::kPreview, why)) / 2.0f,
                y + side / 2.0f, t::type::kPreview, t::kSubtext0,
                d::elide(t::type::kPreview, why, side - 20.0f));
    }

    // The address itself, wrapped — it is what a person copies by hand when
    // there is no camera to point.
    float text_y = y + side + 20.0f;
    const float column = w - t::metric::kPadding * 4.0f;
    std::string line;
    for (std::size_t i = 0; i < link_url_.size(); ++i) {
        line.push_back(link_url_[i]);
        if (d::measure(t::type::kPreview, line) < column) continue;
        d::text((w - d::measure(t::type::kPreview, line)) / 2.0f, text_y,
                t::type::kPreview, t::kBlue, line);
        text_y += d::line_height(t::type::kPreview);
        line.clear();
    }
    if (!line.empty() && text_y < h - 20.0f) {
        d::text((w - d::measure(t::type::kPreview, line)) / 2.0f, text_y,
                t::type::kPreview, t::kBlue, line);
        text_y += d::line_height(t::type::kPreview);
    }

    {
        const std::string close = tr("B · Закрыть", "B · Close");
        const float bw = d::measure(t::type::kPreview, close) + 28.0f;
        const float bx = w - t::metric::kPadding - bw;
        d::rounded(bx, 8.0f, bw, 30.0f, 8.0f, t::kSurface1);
        d::text(bx + 14.0f, 8.0f + (30.0f - t::type::kPreview) / 2.0f,
                t::type::kPreview, t::kText, close);
        touch_region(bx, 8.0f, bw, 30.0f, Touch::Dismiss);
    }

    const std::string hint =
        tr("Наведите камеру телефона на код",
           "Point your phone's camera at the code");
    d::text((w - d::measure(t::type::kMeta, hint)) / 2.0f,
            std::min(text_y + 8.0f, h - 26.0f), t::type::kMeta, t::kOverlay0,
            hint);
}

// ── Links and @names ────────────────────────────────────────────────────────

std::vector<Shell::MessageLink> Shell::message_links(
    const tg3ds::Message& message) {
    std::vector<MessageLink> links;
    if (message.text.empty() || message.entities.empty()) return links;

    // Entity offsets are UTF-16 units; the text is UTF-8. Walking both at once
    // is the only way to cut the right characters out — a byte offset would
    // land mid-character on the first emoji or Cyrillic word.
    const auto slice = [&message](std::int32_t offset, std::int32_t length) {
        std::string out;
        std::int32_t unit = 0;
        std::size_t byte = 0;
        while (byte < message.text.size() && unit < offset + length) {
            const std::size_t start = byte;
            const auto lead = static_cast<unsigned char>(message.text[byte]);
            std::size_t width = 1;
            if ((lead & 0xF8U) == 0xF0U) width = 4;
            else if ((lead & 0xF0U) == 0xE0U) width = 3;
            else if ((lead & 0xE0U) == 0xC0U) width = 2;
            if (byte + width > message.text.size()) break;
            // Anything outside the basic plane is two UTF-16 units.
            const std::int32_t units = width == 4 ? 2 : 1;
            if (unit >= offset) out.append(message.text, start, width);
            unit += units;
            byte += width;
        }
        return out;
    };

    for (const tg3ds::MessageEntity& entity : message.entities) {
        MessageLink link;
        switch (entity.kind) {
            case tg3ds::MessageEntityKind::Url:
                link.target = slice(entity.offset, entity.length);
                link.label = link.target;
                break;
            case tg3ds::MessageEntityKind::TextUrl:
                // The address is in the entity; the text is what it was
                // written as, and both are worth showing.
                link.target = entity.data;
                link.label = slice(entity.offset, entity.length);
                break;
            case tg3ds::MessageEntityKind::Mention:
                link.target = slice(entity.offset, entity.length);
                link.label = link.target;
                break;
            case tg3ds::MessageEntityKind::MentionName:
                link.label = slice(entity.offset, entity.length);
                link.user_id = entity.related_id;
                link.target = link.label;
                break;
            default:
                continue;
        }
        if (link.target.empty()) continue;
        links.push_back(std::move(link));
        if (links.size() >= 8) break;
    }
    return links;
}

namespace {

// Case-insensitive over ASCII, which is all a Telegram username can contain.
bool same_name(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const char left =
            static_cast<char>(std::tolower(static_cast<unsigned char>(a[i])));
        const char right =
            static_cast<char>(std::tolower(static_cast<unsigned char>(b[i])));
        if (left != right) return false;
    }
    return true;
}

// The username inside a link, or nothing. Telegram's own rule: four to
// thirty-two of letters, digits and underscore, beginning with a letter.
// `t.me/name/47` names a **message** in that chat, so the segment right after
// the host is the name — the last segment is a number.
std::string username_in(const std::string& target) {
    std::string name = target;
    const std::size_t host = name.find("t.me/");
    if (host != std::string::npos) {
        name = name.substr(host + 5);
        const std::size_t slash = name.find('/');
        if (slash != std::string::npos) name = name.substr(0, slash);
        const std::size_t query = name.find_first_of("?#");
        if (query != std::string::npos) name = name.substr(0, query);
    } else if (!name.empty() && name.front() == '@') {
        name = name.substr(1);
    } else if (name.find("://") != std::string::npos ||
               name.find('.') != std::string::npos) {
        // An ordinary address, not a name.
        return {};
    }
    while (!name.empty() && (name.back() == '.' || name.back() == ',' ||
                             name.back() == ')' || name.back() == '?')) {
        name.pop_back();
    }
    if (name.size() < 4 || name.size() > 32) return {};
    if (std::isalpha(static_cast<unsigned char>(name.front())) == 0) return {};
    // Paths t.me uses for itself. They look exactly like names and resolve to
    // nothing, and a request that cannot succeed still counts against the
    // flood limit.
    for (const char* reserved : {"joinchat", "addstickers", "addemoji",
                                 "proxy", "socks", "share", "iv", "setlanguage",
                                 "addtheme", "confirmphone", "login"}) {
        if (same_name(name, reserved)) return {};
    }
    for (const char c : name) {
        const bool ok = std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                        c == '_';
        if (!ok) return {};
    }
    return name;
}

}  // namespace

bool Shell::open_dialog_by_id(std::int64_t dialog_id) {
    if (dialog_id == 0) return false;
    for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
        if (model_.dialogs[i].id != dialog_id) continue;
        if (model_.forum_open && i != model_.selected_dialog) {
            queue(UiActionType::BackToDialogs);
        }
        cursor_ = i;
        UiAction action;
        action.type = UiActionType::OpenDialogAt;
        action.dialog_index = i;
        action.dialog_id = dialog_id;
        pending_.push_back(std::move(action));
        focus_ = Focus::Conversation;
        conversation_scroll_ = 0.0f;
        focus_id_ = 0;
        return true;
    }
    return false;
}

void Shell::follow_link(const MessageLink& link) {
    // A name this account already has a chat with is the common case by far,
    // and it needs no protocol at all. Anything else is asked about:
    // `contacts.resolveUsername` answers who a name belongs to, and the answer
    // arrives a few frames later — `resolve_pump` is what acts on it.
    if (link.user_id != 0 && open_dialog_by_id(link.user_id)) return;

    const std::string name = username_in(link.target);
    if (!name.empty()) {
        for (std::size_t i = 0; i < model_.dialogs.size(); ++i) {
            // The title is what this client knows a chat by; a username is not
            // in the dialog record at all, so this matches what it can.
            if (!same_name(model_.dialogs[i].title, name)) continue;
            if (open_dialog_by_id(model_.dialogs[i].id)) return;
        }

        // Not in the list, so ask Telegram. Only one question is outstanding at
        // a time — the controller takes one and refuses the rest — and the
        // serial is remembered so an answer to an older question is ignored.
        resolve_waiting_ = name;
        resolve_serial_ = model_.resolved_serial;
        resolve_until_ms_ = now_ms() + 8000;
        UiAction action;
        action.type = UiActionType::ResolveUsername;
        action.draft = name;
        pending_.push_back(std::move(action));
        notice_ = tr("Ищу @", "Looking up @") + name + "…";
        notice_until_ms_ = now_ms() + 8000;
        return;
    }

    link_open(link.target, link.label);
}

// The answer to `ResolveUsername`, and the opening it leads to. Both halves
// live here rather than at the press, because neither can be done in the frame
// the button was pressed in: the reply is a round trip away, and the row it
// names does not exist until the model has been rebuilt around it.
void Shell::resolve_pump() {
    if (!resolve_waiting_.empty()) {
        // An **answer**, not merely a change: the serial also moves when the
        // question is asked, because asking clears the previous answer. Taking
        // the serial alone was what put "no such name" on screen a frame after
        // the request went out, for a name that existed perfectly well.
        const bool answered =
            !model_.resolved_pending &&
            (model_.resolved_dialog_id != 0 ||
             !model_.resolved_error.empty());
        if (answered && model_.resolved_serial != resolve_serial_ &&
            same_name(model_.resolved_username, resolve_waiting_)) {
            const std::string asked = resolve_waiting_;
            resolve_waiting_.clear();
            if (model_.resolved_dialog_id != 0) {
                // The controller puts a resolved peer at the head of the
                // recent-dialog order, so the row exists by the frame after
                // the answer — but the rebuild that creates it is the
                // controller's, not ours, so this waits for it rather than
                // giving up on the frame the answer arrived in.
                if (!open_dialog_by_id(model_.resolved_dialog_id)) {
                    resolve_open_id_ = model_.resolved_dialog_id;
                    resolve_open_until_ms_ = now_ms() + 5000;
                }
            } else {
                notice_ = model_.resolved_error.empty()
                              ? tr("Такого имени нет: @", "No such name: @") +
                                    asked
                              : model_.resolved_error;
                notice_until_ms_ = now_ms() + 4000;
            }
        } else if (now_ms() > resolve_until_ms_) {
            // The controller refuses a lookup while offline or under a flood
            // wait, and a refusal is silent. Saying so beats a notice that
            // never changes.
            const std::string asked = resolve_waiting_;
            resolve_waiting_.clear();
            notice_ = tr("Не удалось найти @", "Could not look up @") + asked;
            notice_until_ms_ = now_ms() + 4000;
        }
    }

    if (resolve_open_id_ != 0) {
        if (open_dialog_by_id(resolve_open_id_)) {
            resolve_open_id_ = 0;
        } else if (now_ms() > resolve_open_until_ms_) {
            resolve_open_id_ = 0;
            notice_ = tr("Чат не открылся", "The chat did not open");
            notice_until_ms_ = now_ms() + 4000;
        }
    }
}

// ── Choosing a reaction ─────────────────────────────────────────────────────

namespace {

// The set Telegram itself offers first in every client, kept for the frames
// before `messages.getAvailableReactions` has answered — and for an account
// that is offline, where asking is not possible at all.
const char* const kReactionChoices[] = {"👍", "👎", "❤", "🔥", "🎉",
                                        "😁", "😢", "🤔", "🤯", "👏"};
constexpr std::size_t kReactionChoiceCount =
    sizeof(kReactionChoices) / sizeof(kReactionChoices[0]);

}  // namespace

const std::vector<std::string>& Shell::reaction_choices() const {
    // The server's answer is the whole truth when it has arrived: it is the
    // list this account may send, in Telegram's own order.
    if (!model_.available_reactions.empty()) return model_.available_reactions;
    if (reaction_fallback_.empty()) {
        reaction_fallback_.assign(kReactionChoices,
                                  kReactionChoices + kReactionChoiceCount);
    }
    return reaction_fallback_;
}

bool Shell::reaction_input(std::uint64_t down) {
    const std::vector<std::string>& choices = reaction_choices();
    const std::size_t count = choices.size();
    if (count == 0) return true;
    if (reaction_cursor_ >= count) reaction_cursor_ = 0;

    if (down & (HidNpadButton_B | HidNpadButton_Y)) {
        reaction_pick_ = false;
        return true;
    }
    if (down & (HidNpadButton_Right | HidNpadButton_StickLRight)) {
        reaction_cursor_ = (reaction_cursor_ + 1) % count;
    }
    if (down & (HidNpadButton_Left | HidNpadButton_StickLLeft)) {
        reaction_cursor_ = (reaction_cursor_ + count - 1) % count;
    }
    if (down & HidNpadButton_A) {
        reaction_pick_ = false;
        if (model_.selected_dialog >= model_.dialogs.size()) return true;
        const std::size_t index = focus_index();
        if (index == kNoMessage) return true;
        const tg3ds::Message& message = model_.messages[index];
        const std::string chosen = choices[reaction_cursor_];

        UiAction action;
        action.type = UiActionType::ReactToMessage;
        action.dialog_index = model_.selected_dialog;
        action.dialog_id = model_.dialogs[model_.selected_dialog].id;
        action.topic_id = model_.forum_open ? model_.active_topic_id : 0;
        action.value = reaction_message_;
        // An empty emoji **removes** this account's reaction — the
        // controller's own contract — so choosing the one already set takes
        // it off rather than sending it twice.
        const bool already = std::any_of(
            message.reactions.begin(), message.reactions.end(),
            [&chosen](const tg3ds::MessageReaction& reaction) {
                return reaction.chosen && reaction.emoji == chosen;
            });
        action.draft = already ? std::string{} : chosen;
        pending_.push_back(std::move(action));
        // The controller answers a refusal in words — "This message cannot be
        // reacted to now" — and a channel that allows only some reactions is
        // exactly when that matters.
        notice_listen_until_ms_ = now_ms() + 2500;
    }
    return true;
}

void Shell::draw_reaction_picker() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;

    const std::vector<std::string>& choices = reaction_choices();
    // The server's list runs to dozens; the strip shows a window of it around
    // the cursor rather than a row narrower than its own cells.
    const float cell = 54.0f;
    const auto room = static_cast<std::size_t>(
        std::max(1.0f, (w - 80.0f) / cell));
    const std::size_t shown = std::min(room, choices.size());
    if (shown == 0) return;
    std::size_t first = 0;
    if (reaction_cursor_ >= shown) first = reaction_cursor_ - shown + 1;
    if (first + shown > choices.size()) {
        first = choices.size() - shown;
    }

    const float panel_w = cell * static_cast<float>(shown) + 16.0f;
    const float panel_h = cell + 16.0f;
    const float x = (w - panel_w) / 2.0f;
    const float y = h - panel_h - 24.0f;

    d::rounded(x - 3.0f, y - 1.0f, panel_w + 6.0f, panel_h + 8.0f, 13.0f,
               t::Color{0x00, 0x00, 0x00, 0x55});
    d::rounded(x, y, panel_w, panel_h, 10.0f, t::kCrust);
    d::ring(x, y, panel_w, panel_h, 10.0f, 1.0f, t::kSurface1);
    // A mark on each side when there is more either way, so a windowed strip
    // does not read as the whole list.
    if (first > 0) {
        d::text(x - 16.0f, y + panel_h / 2.0f - t::type::kPreview / 2.0f,
                t::type::kPreview, t::kSubtext0, "<");
    }
    if (first + shown < choices.size()) {
        d::text(x + panel_w + 6.0f, y + panel_h / 2.0f - t::type::kPreview / 2.0f,
                t::type::kPreview, t::kSubtext0, ">");
    }

    const std::size_t index = focus_index();
    for (std::size_t slot = 0; slot < shown; ++slot) {
        const std::size_t i = first + slot;
        const float cx = x + 8.0f + static_cast<float>(slot) * cell;
        const bool chosen = i == reaction_cursor_;
        if (chosen) {
            d::rounded(cx + 2.0f, y + 10.0f, cell - 4.0f, cell - 4.0f, 8.0f,
                       t::kOutgoing);
            d::ring(cx + 2.0f, y + 10.0f, cell - 4.0f, cell - 4.0f, 8.0f, 2.0f,
                    t::kMauve);
        }
        // The one already on the message, marked: pressing it takes it off.
        bool mine = false;
        if (index != kNoMessage) {
            for (const tg3ds::MessageReaction& reaction :
                 model_.messages[index].reactions) {
                if (reaction.chosen && reaction.emoji == choices[i]) {
                    mine = true;
                    break;
                }
            }
        }
        // A dot under the glyph rather than a fill behind it: a fill covered
        // the cursor's own ring, so the reaction already on the message and the
        // one the cursor is over could not both be seen.
        if (mine) {
            d::circle(cx + cell / 2.0f, y + panel_h - 12.0f, 3.0f, t::kTeal);
        }
        touch_region(cx, y, cell, cell, Touch::Reaction, i);
        const std::string glyph = choices[i];
        d::text(cx + (cell - d::measure(t::type::kTitle, glyph)) / 2.0f,
                y + 10.0f + (cell - 4.0f - t::type::kTitle) / 2.0f,
                t::type::kTitle, t::kText, glyph);
    }
}

bool Shell::take_action(UiAction& action) {
    if (pending_.empty()) return false;
    action = std::move(pending_.front());
    pending_.pop_front();

    // These are the presses the controller answers in words when it refuses
    // them. Handing one out opens a short window in which its sentence is
    // worth showing; outside the window the same field carries progress
    // nobody asked about.
    switch (action.type) {
        // These refuse **in words** and change nothing else, so their sentence
        // is the only sign anything happened.
        case UiActionType::ReactToMessage:
        case UiActionType::EditConfirmedMessage:
        case UiActionType::DeleteConfirmedMessage:
        case UiActionType::ToggleStickerFavorite:
        case UiActionType::ClearCachedHistory:
            notice_listen_until_ms_ = now_ms() + 2500;
            break;
        // Sending and forwarding are **not** here. They report their success
        // in the same field — "Forward queued · 12 messages waiting locally" —
        // and a success announced as a notice reads as an error. Their failure
        // shows where it belongs: on the message itself, which stays in the
        // conversation wearing its error.
        default:
            break;
    }
    return true;
}

// ── Drawing ──────────────────────────────────────────────────────────────────

// What a hidden picture shows instead of itself: a dark panel speckled the way
// the other clients' animated cover is, and the word for what it is. The
// speckle is derived from the message id, so it holds still between frames
// rather than crawling — a cover that flickers reads as a fault.
void Shell::draw_spoiler_cover(float x, float y, float w, float h,
                               std::int64_t seed) {
    d::rounded(x, y, w, h, 10.0f, t::kSurface1);
    auto state = static_cast<std::uint32_t>(seed * 2654435761U) | 1U;
    const int dots = static_cast<int>(w * h / 180.0f);
    for (int i = 0; i < dots && i < 600; ++i) {
        // xorshift: enough randomness for a speckle, and the same speckle
        // every frame for the same message.
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        const float dx = static_cast<float>(state % 1000) / 1000.0f * w;
        const float dy = static_cast<float>((state >> 10) % 1000) / 1000.0f * h;
        d::rect(x + dx, y + dy, 2.0f, 2.0f, t::kOverlay0);
    }
    const std::string label = tr("Спойлер", "Spoiler");
    // Y, and only Y. R was written here from a stale comment in the header —
    // it has never opened a spoiler, it steps through the sections, and in the
    // composer it sends. A hint bar that names the wrong button is worse than
    // one that names none.
    const std::string how = tr("Y — показать", "Y — reveal");
    d::text(x + (w - d::measure(t::type::kPreview, label)) / 2.0f,
            y + h / 2.0f - t::type::kPreview, t::type::kPreview, t::kText,
            label);
    d::text(x + (w - d::measure(t::type::kMeta, how)) / 2.0f,
            y + h / 2.0f + 6.0f, t::type::kMeta, t::kSubtext0, how);
}

// A thumbtack, ten pixels tall, built from a head and a needle. `cy` is the
// vertical middle of the line it sits on.
void Shell::draw_pin_mark(float x, float cy, t::Color colour) {
    d::rounded(x, cy - 6.0f, 11.0f, 5.0f, 2.0f, colour);
    d::rect(x + 4.5f, cy - 1.0f, 2.0f, 7.0f, colour);
}

void Shell::draw_chat_list(float x, float w) const {
    const float h = d::height() - t::metric::kFooterHeight;
    // The column owns everything from the top of the screen down: its header,
    // its tabs, then the rows.
    const float pane_top = 0.0f;
    const float body_top = t::metric::kListHeaderHeight;
    // A ramp, not a fill. The mockups ground every frame in one and it is the
    // single cheapest thing that stops a dark interface looking unfinished.
    d::vgradient(x, pane_top, w, h - pane_top, t::kMantle,
                 t::Color{0x15, 0x17, 0x23, 0xFF});
    draw_list_header(x, w);
    // The seam between the two panes, drawn once here rather than twice.
    d::rect(x + w - 1.0f, pane_top, 1.0f, h - pane_top, t::kSurface1);

    const bool focused = focus_ == Focus::List;
    if (focused) {
        d::rect(x, body_top, t::metric::kFocusRail, h - body_top, t::kMauve);
    }

    d::push_clip(x, body_top, w, h - body_top);

    const float row_h = t::metric::kRowHeight;
    const auto visible = static_cast<std::size_t>((h - body_top) / row_h);

    // Scroll only as far as the cursor demands, so the list holds still while
    // the cursor moves inside the visible range.
    std::size_t top = list_top_;
    if (cursor_ < top) top = cursor_;
    if (visible > 0 && cursor_ >= top + visible) top = cursor_ - visible + 1;
    const_cast<Shell*>(this)->list_top_ = top;

    float y = body_top;
    for (std::size_t index = top;
         index < model_.dialogs.size() && y < h; ++index, y += row_h) {
        const tg3ds::Dialog& dialog = model_.dialogs[index];
        // The archive's row, and every chat an open folder leaves out.
        if (dialog_hidden(dialog)) {
            y -= row_h;   // the loop's own step, undone: this row is not drawn
            continue;
        }
        const bool selected = index == cursor_;
        const bool muted = dialog_muted(dialog.id);
        touch_region(x, y, w, row_h, Touch::Dialog, index);

        if (selected) {
            // The selected row: a lifted ground and an accent ring while the
            // list has the focus; a quieter fill when the conversation has it,
            // so the open chat stays findable without competing.
            const float sel_x = x + 6.0f;
            const float sel_w = w - 12.0f;
            d::rounded(sel_x, y + 2.0f, sel_w, row_h - 4.0f, 10.0f,
                       focused ? t::kOutgoing : t::kSurface0);
            if (focused) {
                d::ring(sel_x, y + 2.0f, sel_w, row_h - 4.0f, 10.0f, 2.0f,
                        t::kMauve);
            } else {
                d::rounded(sel_x, y + 14.0f, 3.0f, row_h - 28.0f, 1.5f,
                           t::kMauve);
            }
        } else if (index + 1 < model_.dialogs.size() && index + 1 != cursor_) {
            // A hairline between rows, inset to the text column, which is what
            // lets a denser list still read as separate rows.
            d::rect(x + t::metric::kPadding + t::metric::kAvatarRadius * 2.0f +
                        13.0f,
                    y + row_h - 1.0f,
                    w - t::metric::kPadding * 2.0f -
                        t::metric::kAvatarRadius * 2.0f - 13.0f,
                    1.0f, t::Color{0x2A, 0x2D, 0x3B, 0xFF});
        }

        const float avatar_cx = x + t::metric::kPadding + t::metric::kAvatarRadius;
        const float avatar_cy = y + row_h / 2.0f;
        const t::Color disc = avatar_color(dialog.id);
        d::circle(avatar_cx, avatar_cy, t::metric::kAvatarRadius, disc);

        // draw_avatar_photo returns false until the cache has decoded the
        // image, which is most of the first second after a chat appears. The
        // disc underneath is what shows through until then — and permanently,
        // for a chat that has no photograph at all.
        const tg3ds::AvatarKey avatar_key{model_.account_id, dialog.id,
                                              dialog.photo.id};
        const bool photo_drawn =
            dialog.photo.known && avatar_key.valid() &&
            tg3ds::ui::draw_avatar_photo(avatar_key, avatar_cx, avatar_cy,
                                         t::metric::kAvatarRadius);
        if (!photo_drawn) {
            const std::string mark = initials(dialog.title);
            d::text(avatar_cx - d::measure(t::type::kName, mark) / 2.0f,
                    avatar_cy - t::type::kName * 0.72f, t::type::kName, t::kCrust,
                    mark, d::Face::Bold);
        }

        const float text_x = avatar_cx + t::metric::kAvatarRadius + 13.0f;
        const float right_edge = x + w - t::metric::kPadding;
        const float name_y = y + 11.0f;
        const float preview_y = y + 37.0f;
        float text_w = right_edge - text_x;
        float preview_w = text_w;

        // Frame 01 stacks the hour over the unread count on the right. The time
        // was in the model all along and had never been drawn — a chat list
        // without it cannot answer "when", which is half of what the list is
        // read for.
        if (!dialog.time.empty()) {
            const float time_w = d::measure(t::type::kMeta, dialog.time);
            const bool fresh = dialog.unread > 0 && !muted;
            d::text(right_edge - time_w, name_y + 2.0f, t::type::kMeta,
                    fresh ? t::kBlue : (selected ? t::kSubtext1 : t::kOverlay0),
                    dialog.time);
            text_w -= time_w + 10.0f;
            // How far our own last message got, beside its time, the way every
            // Telegram client marks it: a clock while it is local, a tick once
            // the server has it, red when it failed.
            if (dialog.preview_outgoing && !dialog.preview.empty()) {
                const float tick_x = right_edge - time_w - 18.0f;
                const float tick_cy = name_y + 2.0f + t::type::kMeta * 0.55f;
                if (dialog.preview_state == tg3ds::MessageState::Failed) {
                    d::circle(tick_x + 6.0f, tick_cy, 6.0f, t::kRed);
                    d::rect(tick_x + 5.0f, tick_cy - 4.0f, 2.0f, 5.0f, t::kCrust);
                    d::rect(tick_x + 5.0f, tick_cy + 2.0f, 2.0f, 2.0f, t::kCrust);
                } else if (dialog.preview_state ==
                           tg3ds::MessageState::Confirmed) {
                    for (int i = 0; i < 4; ++i) {
                        d::rect(tick_x + 1.0f + static_cast<float>(i),
                                tick_cy - 1.0f + static_cast<float>(i), 2.0f,
                                2.0f, t::kMauve);
                    }
                    for (int i = 0; i < 7; ++i) {
                        d::rect(tick_x + 4.0f + static_cast<float>(i),
                                tick_cy + 2.0f - static_cast<float>(i), 2.0f,
                                2.0f, t::kMauve);
                    }
                } else {
                    d::ring_circle(tick_x + 6.0f, tick_cy, 5.5f, 1.5f,
                                   t::kYellow);
                    d::rect(tick_x + 5.5f, tick_cy - 3.0f, 1.5f, 3.5f,
                            t::kYellow);
                }
                text_w -= 20.0f;
            }
        }

        // The unread badge takes its room out of the preview's, not out of the
        // pane's, so a long line is trimmed instead of running under the badge.
        if (dialog.unread > 0) {
            const std::string count =
                dialog.unread > 99 ? std::string{"99+"}
                                   : std::to_string(dialog.unread);
            const float badge_h = 21.0f;
            const float badge_w =
                std::max(badge_h, d::measure(t::type::kMeta, count) + 15.0f);
            // A muted chat still counts what it has — hiding the number would
            // lose information — but it loses the accent, which is what the
            // eye is drawn to. Grey badge, grey number: present, not shouting.
            d::rounded(right_edge - badge_w, preview_y - 2.0f, badge_w, badge_h,
                       badge_h / 2.0f, muted ? t::kSurface1 : t::kMauve);
            d::text(right_edge - badge_w +
                        (badge_w - d::measure(t::type::kMeta, count)) / 2.0f,
                    preview_y - 2.0f + (badge_h - t::type::kMeta) / 2.0f - 1.0f,
                    t::type::kMeta, muted ? t::kSubtext1 : t::kCrust, count);
            preview_w -= badge_w + 10.0f;
        } else if (muted) {
            // Nothing unread, so the badge's place says it instead — a bell
            // with a stroke through it, in the same slot the count would take.
            const float bell_x = right_edge - 16.0f;
            const float bell_y = preview_y + 3.0f;
            d::rounded(bell_x + 3.0f, bell_y, 10.0f, 9.0f, 4.0f, t::kOverlay0);
            d::rect(bell_x + 1.0f, bell_y + 9.0f, 14.0f, 2.0f, t::kOverlay0);
            // The stroke through it, a step brighter so it reads as a stroke
            // over the bell rather than as part of it — and drawn past both
            // ends, which is what makes the shape legible at this size.
            for (int i = 0; i < 18; ++i) {
                d::rect(bell_x - 1.0f + static_cast<float>(i),
                        bell_y + 12.0f - static_cast<float>(i) * 0.8f, 2.0f,
                        2.0f, t::kSubtext0);
            }
            preview_w -= 26.0f;
        }

        // A pinned chat, marked. Drawn from rectangles rather than set as a
        // glyph: ⌫, ✛ and ▶ were all tofu in these fonts, and a pin is simple
        // enough that a shape is the surer answer.
        float title_x = text_x;
        if (dialog.pinned || dialog.pin_pending) {
            draw_pin_mark(title_x, name_y + t::type::kName * 0.5f,
                          dialog.pin_pending ? t::kOverlay0 : t::kMauve);
            title_x += 16.0f;
            text_w -= 16.0f;
        }

        d::text(title_x, name_y, t::type::kName, t::kText,
                d::elide(t::type::kName, dialog.title, text_w));

        // "Вы:" and how far the message got, as the 3DS list has shown since
        // the beginning. Without it an outgoing line is indistinguishable from
        // one the other side wrote, and a failed send is invisible until the
        // chat is opened.
        float preview_x = text_x;
        if (dialog.preview_outgoing && !dialog.preview.empty()) {
            const std::string mine = tr("Вы:", "You:");
            const t::Color mark =
                dialog.preview_state == tg3ds::MessageState::Failed
                    ? t::kRed
                    : (dialog.preview_state == tg3ds::MessageState::Confirmed
                           ? t::kSubtext1
                           : t::kYellow);
            d::text(preview_x, preview_y, t::type::kPreview, mark, mine);
            const float mine_w = d::measure(t::type::kPreview, mine) + 5.0f;
            preview_x += mine_w;
            preview_w -= mine_w;
        }
        d::text(preview_x, preview_y, t::type::kPreview, t::kSubtext0,
                d::elide(t::type::kPreview, dialog.preview, preview_w));
    }

    // Nothing drawn at all: either there are no chats, or the open folder holds
    // none of the ones there are. The second says so in its own words — a
    // folder that looks like an empty account is what reads as a fault.
    const bool nothing_drawn = y <= body_top;
    if (model_.dialogs.empty() || nothing_drawn) {
        std::string empty = model_.connected ? tr("Нет чатов", "No chats")
                                             : tr("Подключение…", "Connecting…");
        if (model_.connected && folder_ != kNoFolder && !model_.dialogs.empty()) {
            empty = tr("В этой папке пока пусто", "This folder is empty here");
        }
        d::text(x + (w - d::measure(t::type::kPreview, empty)) / 2.0f,
                (body_top + h) / 2.0f, t::type::kPreview, t::kOverlay0, empty);
    }

    d::pop_clip();

    // Frame 02 drops the chat list to 60% the moment the conversation takes
    // over. One change of value says where the buttons are going to act better
    // than any caption does, and it costs a single rectangle.
    if (!focused && model_.chat_open) {
        d::rect(x, body_top, w - 1.0f, h - body_top, t::kScrim);
    }
}

void Shell::draw_conversation(float x, float w) const {
    const float h = d::height() - t::metric::kFooterHeight;
    // The pane starts at the top of the screen; its header is the first band.
    const float pane_top = 0.0f;
    const float bar_h = t::metric::kPaneHeaderHeight;
    d::vgradient(x, pane_top, w, h - pane_top, t::kGroundTop, t::kGroundBottom);

    const bool open = model_.chat_open &&
                      model_.selected_dialog < model_.dialogs.size();
    const bool focused = focus_ == Focus::Conversation;

    if (!open) {
        // Nothing open: no header pretending to be one, just the corner status
        // and a friendly empty state with the three keys that matter.
        draw_status_corner(x + w - t::metric::kPadding, bar_h / 2.0f);
        const float body_bottom = h - t::metric::kComposeHeight;
        const float cx = x + w / 2.0f;
        const float cy = (bar_h + body_bottom) / 2.0f - 40.0f;
        const float r = 46.0f;
        d::circle(cx, cy - 40.0f, r + 10.0f,
                  t::Color{t::kMauve.r, t::kMauve.g, t::kMauve.b, 0x14});
        d::circle(cx, cy - 40.0f, r, t::kOutgoing);
        d::ring_circle(cx, cy - 40.0f, r, 3.0f, t::kMauve);
        d::text(cx - d::measure(44.0f, "S", d::Face::Bold) / 2.0f,
                cy - 40.0f - 44.0f * 0.68f, 44.0f, t::kTeal, "S", d::Face::Bold);

        const std::string title = tr("Выберите чат", "Choose a chat");
        d::text(cx - d::measure(t::type::kTitle, title, d::Face::Bold) / 2.0f,
                cy + 22.0f, t::type::kTitle, t::kText, title, d::Face::Bold);
        const std::string sub =
            model_.connected
                ? tr("Переписка откроется здесь", "The conversation opens here")
                : tr("Ждём соединения с Telegram…",
                     "Waiting for Telegram to connect…");
        d::text(cx - d::measure(t::type::kPreview, sub) / 2.0f, cy + 56.0f,
                t::type::kPreview, t::kSubtext0, sub);

        struct Tip {
            const char* key;
            const char* what;
        };
        const Tip kTips[] = {
            {"A", tr("открыть чат", "open a chat")},
            {"L/R", tr("разделы", "sections")},
            {"+", tr("настройки и прокси", "settings and proxy")},
            {"-", tr("все кнопки", "all buttons")},
        };
        float total = 0.0f;
        for (const Tip& tip : kTips) {
            total += cap_width(tip.key, t::type::kLabel) * 26.0f /
                         t::metric::kKeyCapHeight +
                     8.0f + d::measure(t::type::kMeta, tip.what) + 22.0f;
        }
        total -= 22.0f;
        float tx = cx - total / 2.0f;
        const float tip_cy = cy + 112.0f;
        for (const Tip& tip : kTips) {
            tx += draw_cap(tx, tip_cy, tip.key, false, t::type::kLabel, 26.0f) +
                  8.0f;
            d::text(tx, tip_cy - t::type::kMeta * 0.66f, t::type::kMeta,
                    t::kSubtext0, tip.what);
            tx += d::measure(t::type::kMeta, tip.what) + 22.0f;
        }
        return;
    }

    d::rect(x, pane_top, w, bar_h, t::kCrust);
    d::rect(x, pane_top + bar_h - 1.0f, w, 1.0f, t::kSurface1);
    if (focused) {
        d::rect(x, bar_h, t::metric::kFocusRail, h - bar_h, t::kMauve);
    }

    // Inside a forum the topic is what the reader is in; the group's name is
    // one step back and already on the row they came through.
    std::string title = std::string{"Sporegram"};
    if (open) {
        title = model_.dialogs[model_.selected_dialog].title;
        if (model_.forum_open && !model_.active_topic_title.empty()) {
            title = model_.active_topic_title + "  ·  " + title;
        }
    }

    const float head_cy = pane_top + bar_h / 2.0f;
    float head_x = x + t::metric::kPadding + t::metric::kFocusRail;

    // Frame 02 opens this header with the button that leaves it. B means back
    // on every screen; saying so where the reader is looking costs one cap and
    // saves them hunting along the bottom bar for it.
    if (open) {
        head_x += draw_cap(head_x, head_cy, "B", false, t::type::kLabel, 24.0f) +
                  12.0f;

        // And the chat's own face, as every Telegram client puts it. A header
        // with a name and nothing else reads as a page title rather than as a
        // conversation with somebody.
        const tg3ds::Dialog& chat = model_.dialogs[model_.selected_dialog];
        const float face = 19.0f;
        d::circle(head_x + face, head_cy, face, avatar_color(chat.id));
        const tg3ds::AvatarKey key{model_.account_id, chat.id, chat.photo.id};
        if (!(chat.photo.known && key.valid() &&
              tg3ds::ui::draw_avatar_photo(key, head_x + face, head_cy, face))) {
            const std::string mark = initials(chat.title);
            d::text(head_x + face - d::measure(t::type::kMeta, mark) / 2.0f,
                    head_cy - t::type::kMeta * 0.7f, t::type::kMeta, t::kCrust,
                    mark, d::Face::Bold);
        }
        head_x += face * 2.0f + 12.0f;
    }

    // The telephone, and how it is pressed. Frame 02 draws it as an outlined
    // square in the header — which is where anyone looks for it — but the deck
    // never says which button it answers to, and on a console that is the
    // whole question. It is touch and the chat menu, so the square says so in
    // as many words rather than leaving the reader to guess.
    // The console's clock and charge, small, in the far corner.
    float head_right = draw_status_corner(x + w - t::metric::kPadding, head_cy) -
                       18.0f;
    if (open &&
        model_.dialogs[model_.selected_dialog].kind ==
            tg3ds::DialogKind::Direct) {
        const bool busy = model_.call.visible();
        const std::string word = tr("Звонок", "Call");
        const float side = 32.0f;
        const float word_w = d::measure(t::type::kLabel, word);
        const float box_w = side + word_w + 12.0f;
        const float box_x = head_right - box_w;
        const float box_y = head_cy - side / 2.0f;
        d::rounded(box_x, box_y, box_w, side, 8.0f,
                   busy ? t::kOutgoing : t::kSurface2);
        d::ring(box_x, box_y, box_w, side, 8.0f, 1.0f,
                busy ? t::kMauve : t::kSurface1);
        // A handset, drawn rather than set: ☎ is one glyph away from being a
        // tofu box in these fonts, and this one has to be recognisable.
        const float cx = box_x + side / 2.0f;
        const float r = side / 2.0f;
        const t::Color ink = busy ? t::kTeal : t::kSubtext1;
        d::rounded(cx - r * 0.60f, head_cy - r * 0.60f, r * 0.48f, r * 0.48f,
                   3.0f, ink);
        d::rounded(cx + r * 0.12f, head_cy + r * 0.12f, r * 0.48f, r * 0.48f,
                   3.0f, ink);
        d::rect(cx - r * 0.24f, head_cy - r * 0.08f, r * 0.5f, 3.0f, ink);
        d::text(box_x + side, head_cy - t::type::kLabel * 0.66f,
                t::type::kLabel, ink, word);
        touch_region(box_x, pane_top, box_w, bar_h, Touch::CallStart);
        head_right = box_x - 12.0f;
    }

    // The name, and under it what this chat is. The second line is the slot
    // frame 02 fills with "248 участников, 12 в сети" — this tree has no member
    // count for a supergroup, so it carries what it does know rather than an
    // invented number.
    const std::string kind_line =
        !open ? std::string{}
              : (model_.forum_open && !model_.active_topic_title.empty()
                     ? std::string{tr("Тема обсуждения", "Forum topic")}
                     : dialog_kind_label(model_.dialogs[model_.selected_dialog],
                                         model_.can_compose));
    const float name_w = std::max(40.0f, head_right - head_x);
    if (kind_line.empty()) {
        d::text(head_x, head_cy - t::type::kTitle * 0.66f, t::type::kTitle,
                open ? t::kText : t::kSubtext0,
                d::elide(t::type::kTitle, title, name_w));
    } else {
        d::text(head_x, head_cy - t::type::kName * 1.05f, t::type::kName,
                t::kText, d::elide(t::type::kName, title, name_w, d::Face::Bold),
                d::Face::Bold);
        const bool online = !model_.active_presence.empty() &&
                            !(model_.forum_open &&
                              !model_.active_topic_title.empty());
        const std::string second =
            online ? model_.active_presence : kind_line;
        d::text(head_x, head_cy + 4.0f, t::type::kMeta,
                online ? t::kBlue : t::kSubtext0,
                d::elide(t::type::kMeta, second, name_w));
    }

    // The photo binding used to be spelled out here. It is not any more: the
    // hint bar along the bottom says it on every screen now, and saying it
    // twice made the header noisy.

    const float body_top = pane_top + bar_h;
    const float body_bottom = h - t::metric::kComposeHeight;

    {
        d::push_clip(x, body_top, w, body_bottom - body_top);

        const Layout lay = layout();
        const float line_h = lay.line_h;

        // A jump computed elsewhere, taken now. It came out of the same
        // bubble_height arithmetic this loop uses, so it lands where it says.
        const bool jumped = scroll_pending_;
        if (jumped) {
            conversation_scroll_ = scroll_target_;
            scroll_pending_ = false;
        }

        // Laid out from the bottom up: the newest message sits against the
        // compose bar, which is where the eye goes first and where a
        // conversation is actually read from.
        float y = body_bottom - t::metric::kBubbleGap + conversation_scroll_;
        bool drawn = false;
        bool exhausted = true;
        const std::size_t selected = focus_index();
        // Rebuilt every frame: the list is the answer to "what is on screen",
        // and only this loop knows where anything ended up.
        visible_.clear();
        visible_dialog_ = model_.dialogs[model_.selected_dialog].id;
        for (std::size_t position = model_.messages.size(); position > 0;
             --position) {
            const std::size_t index = position - 1;
            // Every part of an album but the first is drawn by the first, as
            // one grid. Measuring gave them zero height for the same reason.
            if (album_anchor(index) != index) continue;
            const tg3ds::Message& message = model_.messages[index];

            // Through the same helper scroll_to_message uses. Wrapping the text
            // twice for a bubble that is actually drawn costs nothing — there
            // are three of them on screen — and it is the only way the two can
            // be guaranteed to agree.
            const float bubble_h = bubble_height(index, lay);

            y -= bubble_h;
            if (y + bubble_h < body_top) {
                // Off the top of the pane: there is more history above, so the
                // list was not exhausted on screen.
                exhausted = false;
                break;
            }

            // Scrolled up, the newest messages sit *below* the compose bar and
            // are laid out before anything visible. They must not be reported
            // as on screen — they would fill the twelve-id budget with exactly
            // the messages the user has scrolled away from — and they must not
            // be drawn, because a picture nobody can see would spend the
            // frame's one decode.
            const bool on_screen = y < body_bottom && y + bubble_h > body_top;

            if (on_screen && message.id > 0 && visible_.size() < 12) {
                visible_.push_back(message.id);
            }

            if (!on_screen) {
                y -= t::metric::kBubbleGap;
                drawn = true;
                continue;
            }

            // The cached layout from the same call the measurement used, so the
            // two cannot disagree about how many lines there are.
            static const std::vector<tg3ds::ui::RichTextLine> kNoLines;
            const std::vector<tg3ds::ui::RichTextLine>& lines =
                message.text.empty() ? kNoLines : rich_lines(index, lay);
            float text_w = 0.0f;
            for (const tg3ds::ui::RichTextLine& line : lines) {
                text_w = std::max(text_w, line.width + line.indent);
            }

            // A picture fills the bubble's width, so every photograph in a
            // conversation lines up at the same left edge and the column reads
            // as a column.
            const bool clip = media::has_video(message);
            const bool photo = media::has_photo(message) || clip;
            const float photo_w = photo ? lay.inner_w : 0.0f;
            const float photo_h =
                photo ? media::photo_height(message, photo_w) : 0.0f;

            // A sticker is square and a fixed size, and it gets no bubble at
            // all — Telegram treats it as a picture standing on its own, and a
            // box around it looks like a mistake.
            const bool sticker = media::has_sticker(message);
            const float sticker_side =
                sticker ? media::sticker_side(message, lay.inner_w) : 0.0f;

            // Voice, files and video have no picture and often no text either.
            // Without their label those messages are empty bubbles — present,
            // but saying nothing at all.
            const bool row = !photo && !sticker &&
                             (is_voice_row(message) || is_call_row(message));
            const bool label =
                !photo && !sticker && !row && !message.attachment.empty();
            // A row wants a bubble wide enough for its waveform; the width of
            // the word it replaces would have made a stub.
            const float label_w =
                label ? d::measure(t::type::kMeta, message.attachment)
                      : (row ? 280.0f : 0.0f);
            const float label_h = label ? d::line_height(t::type::kMeta)
                                        : (row ? voice_row_height() : 0.0f);

            const bool author = shows_author(index, lay);
            const float author_w =
                author ? d::measure(t::type::kMeta, message.author, d::Face::Bold)
                       : 0.0f;
            const float author_h =
                author ? d::line_height(t::type::kMeta) : 0.0f;

            // The chips' own width, so a short message with several
            // reactions still gets a bubble wide enough to hold them.
            float reactions_w = 0.0f;
            for (const tg3ds::MessageReaction& reaction : message.reactions) {
                const std::string count = std::to_string(reaction.count);
                reactions_w += reaction_glyph_width(reaction) + 5.0f +
                               d::measure(t::type::kMeta, count) + 18.0f + 5.0f;
            }

            // The stamp is part of the content: a one-word message whose
            // bubble is narrower than "21:34 ✔✔" would have the time hanging
            // out of it.
            const std::string stamp = stamp_text(message);
            const std::string failure = failure_text(message);
            const float failure_w =
                failure.empty()
                    ? 0.0f
                    : std::min(d::measure(t::type::kMeta, failure),
                               lay.inner_w);
            const float failure_h =
                failure.empty() ? 0.0f : d::line_height(t::type::kMeta);
            const float stamp_w =
                stamp.empty() ? 0.0f : d::measure(t::type::kMeta, stamp);
            const float stamp_h =
                stamp.empty() ? 0.0f : d::line_height(t::type::kMeta);

            const float content_w = std::max(
                std::max(std::max(std::max(text_w, photo_w), label_w),
                         std::max(author_w, sticker_side)),
                std::max(std::max(reactions_w, stamp_w), failure_w));
            const float bubble_w =
                content_w + t::metric::kBubblePaddingX * 2.0f;

            const float bubble_x = message.outgoing
                                       ? x + w - t::metric::kPadding - bubble_w
                                       : x + t::metric::kPadding;
            // The square corner marks the speaker: bottom-right for our own
            // messages, bottom-left for theirs.
            const unsigned corners =
                static_cast<unsigned>(d::Corner::All) &
                ~static_cast<unsigned>(message.outgoing ? d::Corner::BottomRight
                                                        : d::Corner::BottomLeft);
            // The mockups state the focus rule outright: a 3px accent outline,
            // a lifted surface fill, and never a state without it. The draw
            // layer fills shapes and does not stroke them, so the outline is a
            // larger bubble behind a smaller one.
            // The dated chip, centred across the pane above the bubble.
            const float separator_h = separator_height(index);
            float bubble_y = y;
            if (separator_h > 0.0f) {
                const std::string label = day_label(message.timestamp);
                if (!label.empty()) {
                    const float label_w2 = d::measure(t::type::kMeta, label);
                    const float chip_w = label_w2 + 24.0f;
                    const float chip_h = separator_h - 10.0f;
                    const float chip_x = x + (w - chip_w) / 2.0f;
                    d::rounded(chip_x, y + 3.0f, chip_w, chip_h, chip_h / 2.0f,
                               t::kSurface2);
                    d::text(chip_x + 12.0f,
                            y + 3.0f + (chip_h - t::type::kMeta) / 2.0f - 1.0f,
                            t::type::kMeta, t::kSubtext0, label);
                }
                bubble_y += separator_h;
            }
            const float box_h = bubble_h - separator_h;

            touch_region(x, bubble_y, w, box_h, Touch::Message, index);

            const bool focused_here = index == selected;
            if (focused_here) {
                // The mockups' focus is three things at once: a halo, a ring
                // and a lifted fill — `0 0 0 3px #9184d9, 0 0 0 14px
                // rgba(145,132,217,0.14)`. The halo is what carries across a
                // room; the ring alone disappears into a busy conversation.
                const float halo = 10.0f;
                d::bubble(bubble_x - halo, bubble_y - halo,
                          bubble_w + halo * 2.0f, box_h + halo * 2.0f,
                          t::metric::kBubbleRadius + halo, corners,
                          t::Color{t::kMauve.r, t::kMauve.g, t::kMauve.b, 0x22});
                const float edge = 4.0f;
                d::bubble(bubble_x - edge, bubble_y - edge,
                          bubble_w + edge * 2.0f, box_h + edge * 2.0f,
                          t::metric::kBubbleRadius + edge, corners, t::kMauve);
            }
            // A sticker normally carries no bubble at all, but a focused one
            // needs something for the outline to sit on — that lifted fill is
            // the other half of the same rule.
            if (!sticker || focused_here) {
                // The hairline first, as a bubble one unit larger: the draw
                // layer's ring is square-cornered on every corner, and these
                // bubbles deliberately keep one corner sharp.
                d::bubble(bubble_x - 1.0f, bubble_y - 1.0f, bubble_w + 2.0f,
                          box_h + 2.0f, t::metric::kBubbleRadius + 1.0f, corners,
                          message.outgoing ? t::kOutgoingEdge : t::kIncomingEdge);
                d::bubble(bubble_x, bubble_y, bubble_w, box_h,
                          t::metric::kBubbleRadius, corners,
                          focused_here
                              ? t::kSurface0
                              : (message.outgoing ? t::kOutgoing : t::kIncoming));
            }

            float line_y = bubble_y + t::metric::kBubblePaddingY;
            const float content_x = bubble_x + t::metric::kBubblePaddingX;

            if (author) {
                // Coloured from the name, as Telegram does, so a busy group is
                // readable by colour before it is read by name. Hashing the
                // name rather than the sender id keeps it stable even for a
                // message whose sender the local cache cannot resolve.
                d::text(content_x, line_y, t::type::kMeta,
                        author_color(message.author), message.author,
                        d::Face::Bold);
                line_y += author_h;
            }

            // A picture the sender hid. Covered rather than blurred: blurring
            // an image this size would mean decoding it first, and a decoded
            // spoiler is one `draw_photo` away from being shown by accident.
            const std::size_t album_count = album_parts(index);
            const bool hidden_media = message.media.spoiler && !show_spoilers_;
            if (album_count > 1 && !hidden_media) {
                // Two across, in the order they were sent. Each part is an
                // ordinary message with its own thumbnail, so nothing new is
                // fetched — they were simply drawn as separate bubbles before.
                const float inner = bubble_w - t::metric::kBubblePaddingX * 2.0f;
                const float cell = (inner - 4.0f) / 2.0f;
                for (std::size_t part = 0; part < album_count; ++part) {
                    const tg3ds::Message& piece = model_.messages[index + part];
                    const float cx =
                        content_x + static_cast<float>(part % 2) * (cell + 4.0f);
                    const float cy =
                        line_y + static_cast<float>(part / 2) * (cell + 4.0f);
                    const bool painted =
                        media::has_video(piece)
                            ? media::draw_video_preview(piece, cx, cy, cell, cell)
                            : media::draw_photo(piece, cx, cy, cell, cell);
                    if (!painted) {
                        d::rounded(cx, cy, cell, cell, 8.0f, t::kSurface0);
                    }
                    // A tap opens that part, not the album's first picture.
                    touch_region(cx, cy, cell, cell, Touch::Message,
                                 index + part);
                }
                line_y += album_height(index, inner);
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
            } else if (photo && hidden_media) {
                draw_spoiler_cover(content_x, line_y, photo_w, photo_h,
                                   message.id);
                line_y += photo_h;
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
            } else if (photo) {
                // False means the thumbnail has not been decoded yet — or has
                // not arrived at all, which is a state the note explains rather
                // than an error. Either way the box keeps its room, so nothing
                // reflows when the picture appears.
                const bool painted =
                    clip ? media::draw_video_preview(message, content_x, line_y,
                                                     photo_w, photo_h)
                         : media::draw_photo(message, content_x, line_y,
                                             photo_w, photo_h);
                if (!painted) {
                    d::rounded(content_x, line_y, photo_w, photo_h, 10.0f,
                               t::kSurface0);
                    const std::string note = media::transfer_note(message);
                    if (!note.empty()) {
                        d::text(content_x +
                                    (photo_w - d::measure(t::type::kMeta, note)) /
                                        2.0f,
                                line_y + photo_h / 2.0f - t::type::kMeta * 0.7f,
                                t::type::kMeta, t::kSubtext0, note);
                    }
                }
                if (clip) {
                    // A round play mark over the middle, and the length in the
                    // corner: without them a poster frame is indistinguishable
                    // from a photograph, and A would appear to do nothing.
                    const float cx = content_x + photo_w / 2.0f;
                    const float cy = line_y + photo_h / 2.0f;
                    d::circle(cx, cy, 22.0f, t::kCrust);
                    d::circle(cx, cy, 20.0f, t::kMauve);
                    // Drawn from rectangles rather than a glyph: U+25B6 is not
                    // in the loaded faces, and a tofu box in the middle of a
                    // picture is worse than none.
                    for (int i = 0; i < 9; ++i) {
                        const float half = 9.0f - static_cast<float>(i);
                        d::rect(cx - 5.0f + static_cast<float>(i), cy - half,
                                1.0f, half * 2.0f, t::kCrust);
                    }
                    const std::string length =
                        message.attachment.empty()
                            ? tr("Видео", "Video")
                            : message.attachment;
                    const float length_w = d::measure(t::type::kMeta, length);
                    d::rounded(content_x + photo_w - length_w - 18.0f,
                               line_y + photo_h - 24.0f, length_w + 12.0f,
                               18.0f, 9.0f, t::kCrust);
                    d::text(content_x + photo_w - length_w - 12.0f,
                            line_y + photo_h - 24.0f + 3.0f, t::type::kMeta,
                            t::kText, length);
                }
                line_y += photo_h;
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
            } else if (sticker) {
                // False while the file is still coming down or its first frame
                // has not been rasterised. Nothing is drawn in its place: a
                // placeholder box is exactly the bubble a sticker should not
                // have, and it appears within a frame or two anyway.
                (void)media::draw_sticker(message, content_x, line_y,
                                          sticker_side);
                line_y += sticker_side;
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
            } else if (is_voice_row(message)) {
                draw_voice_row(message, content_x, line_y, bubble_w -
                                                             t::metric::kBubblePaddingX * 2.0f);
                line_y += voice_row_height();
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
            } else if (is_call_row(message)) {
                draw_call_row(message, content_x, line_y,
                              bubble_w - t::metric::kBubblePaddingX * 2.0f);
                line_y += voice_row_height();
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
            } else if (label) {
                d::text(content_x, line_y, t::type::kMeta, t::kSubtext0,
                        message.attachment);
                line_y += label_h;
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
            }

            for (const tg3ds::ui::RichTextLine& line : lines) {
                float run_x = content_x + line.indent;
                for (const tg3ds::ui::RichTextRun& run : line.runs) {
                    // A premium emoji: a run with a document id and a fixed
                    // inline box. The box is reserved whether or not the
                    // picture has arrived, which is what stops the whole
                    // message reflowing when it does.
                    if (run.drawable_custom_emoji) {
                        const tg3ds::CustomEmojiAsset* asset =
                            tg3ds::ui::find_custom_emoji_asset(
                                model_.custom_emoji_documents,
                                run.custom_emoji_id);
                        const float side = run.width;
                        const bool painted =
                            asset != nullptr &&
                            media::draw_sticker_media(asset->media,
                                                      run.custom_emoji_id,
                                                      run_x, line_y, side);
                        if (!painted) {
                            // Its alt glyph, which is a real emoji and is what
                            // the run's text holds. Never a blank.
                            d::text(run_x, line_y, t::type::kBody, t::kText,
                                    run.text);
                        }
                        run_x += side;
                        continue;
                    }

                    const bool spoiler =
                        (run.style & tg3ds::ui::TextSpoiler) != 0;
                    if (spoiler && !show_spoilers_) {
                        d::rounded(run_x, line_y + 2.0f, run.width,
                                   line_h - 4.0f, 4.0f, t::kSurface1);
                        run_x += run.width;
                        continue;
                    }

                    // Bold, italic and monospace measured as regular text —
                    // TextMeasure carries no style, which is upstream's own
                    // contract. The drift is a few percent and the bubble's
                    // padding absorbs it; advancing by the drawn width rather
                    // than the measured one keeps runs from overlapping.
                    const d::Face face =
                        (run.style & (tg3ds::ui::TextMono | tg3ds::ui::TextPre))
                            ? d::Face::Mono
                            : ((run.style & tg3ds::ui::TextBold)
                                   ? d::Face::Bold
                                   : ((run.style & tg3ds::ui::TextItalic)
                                          ? d::Face::Italic
                                          : d::Face::Regular));
                    const t::Color colour =
                        (run.style & tg3ds::ui::TextLink)
                            ? t::kBlue
                            : ((run.style & tg3ds::ui::TextQuote)
                                   ? t::kSubtext1
                                   : t::kText);
                    const float advance = d::text(run_x, line_y, t::type::kBody,
                                                  colour, run.text, face);
                    if (run.style & tg3ds::ui::TextStrike) {
                        d::rect(run_x, line_y + line_h * 0.45f, advance, 1.0f,
                                colour);
                    }
                    if (run.style & (tg3ds::ui::TextUnderline |
                                     tg3ds::ui::TextLink)) {
                        d::rect(run_x, line_y + line_h * 0.82f, advance, 1.0f,
                                colour);
                    }
                    run_x += std::max(advance, run.width);
                }
                line_y += line_h;
            }

            // Reactions, as the mockups have them: a row of chips under the
            // message, the ones this account chose carrying the accent.
            if (!message.reactions.empty()) {
                if (!lines.empty()) line_y += t::metric::kBubbleGap;
                float chip_x = content_x;
                for (const tg3ds::MessageReaction& reaction :
                     message.reactions) {
                    const std::string count = std::to_string(reaction.count);
                    const float glyph_w = reaction_glyph_width(reaction);
                    const float inner =
                        glyph_w + 5.0f + d::measure(t::type::kMeta, count);
                    const float chip_w = inner + 18.0f;
                    d::rounded(chip_x, line_y, chip_w, kReactionChipHeight,
                               kReactionChipHeight / 2.0f,
                               reaction.chosen ? t::kMauve : t::kSurface1);
                    d::rounded(chip_x + 1.0f, line_y + 1.0f, chip_w - 2.0f,
                               kReactionChipHeight - 2.0f,
                               (kReactionChipHeight - 2.0f) / 2.0f,
                               reaction.chosen ? t::kOutgoing : t::kSurface2);
                    const float glyph_y =
                        line_y + (kReactionChipHeight - t::type::kMeta) / 2.0f;
                    const float glyph_x = chip_x + 9.0f;

                    // The document itself when it has resolved. Its box is
                    // reserved either way, so the chip does not jump.
                    bool painted = false;
                    if (reaction_is_custom(reaction)) {
                        const tg3ds::CustomEmojiAsset* asset =
                            tg3ds::ui::find_custom_emoji_asset(
                                model_.custom_emoji_documents,
                                reaction.custom_emoji_id);
                        painted = asset != nullptr &&
                                  media::draw_sticker_media(
                                      asset->media, reaction.custom_emoji_id,
                                      glyph_x,
                                      line_y + (kReactionChipHeight -
                                                kReactionEmojiSide) / 2.0f,
                                      kReactionEmojiSide);
                    }
                    if (!painted) {
                        d::text(glyph_x, glyph_y, t::type::kMeta, t::kText,
                                reaction_glyph(reaction));
                    }
                    d::text(glyph_x + glyph_w + 5.0f, glyph_y, t::type::kMeta,
                            reaction.chosen ? t::kText : t::kSubtext0, count);
                    chip_x += chip_w + 5.0f;
                }
                line_y += kReactionChipHeight;
            }

            // The bot's inline keyboard, under the message it belongs to.
            // Drawn at the bubble's full width so the rows line up with each
            // other rather than with their own text.
            if (!message.reply_markup.rows.empty()) {
                std::size_t flat = 0;
                for (const tg3ds::BotButtonRow& row :
                     message.reply_markup.rows) {
                    const std::size_t columns = std::max<std::size_t>(
                        1, row.buttons.size());
                    const float gap = 4.0f;
                    const float button_w =
                        (bubble_w - t::metric::kBubblePaddingX * 2.0f -
                         gap * static_cast<float>(columns - 1)) /
                        static_cast<float>(columns);
                    float button_x = content_x;
                    for (const tg3ds::BotButton& button : row.buttons) {
                        d::rounded(button_x, line_y, button_w,
                                   kBotButtonHeight, 5.0f, t::kSurface1);
                        d::rounded(button_x + 1.0f, line_y + 1.0f,
                                   button_w - 2.0f, kBotButtonHeight - 2.0f,
                                   4.0f, t::kSurface2);
                        const std::string text = d::elide(
                            t::type::kMeta, button.text, button_w - 12.0f);
                        d::text(button_x +
                                    (button_w - d::measure(t::type::kMeta, text)) /
                                        2.0f,
                                line_y + (kBotButtonHeight - t::type::kMeta) /
                                             2.0f - 1.0f,
                                t::type::kMeta,
                                // A button the controller will refuse is drawn
                                // dimmer rather than hidden: it is part of the
                                // message, and hiding it would make the bot's
                                // own instructions refer to nothing.
                                (button.kind == tg3ds::BotButtonKind::Text ||
                                 button.kind == tg3ds::BotButtonKind::Callback)
                                    ? t::kText
                                    : t::kOverlay0,
                                text);
                        // Packed as message * 64 + flat index: Telegram's own
                        // ceiling on a keyboard is a hundred buttons, and the
                        // menu shows the first dozen, so a tap is the way to
                        // the rest.
                        if (flat < 64) {
                            touch_region(button_x, line_y, button_w,
                                         kBotButtonHeight, Touch::BotButton,
                                         index * 64 + flat);
                        }
                        button_x += button_w + gap;
                        ++flat;
                    }
                    line_y += kBotButtonHeight + 4.0f;
                }
                line_y += 4.0f;
            }

            // The time, and for our own messages how far it got. Right-aligned
            // inside the bubble, which is where every Telegram client puts it
            // and where the eye already looks for it.
            if (!stamp.empty()) {
                d::text(bubble_x + bubble_w - t::metric::kBubblePaddingX -
                            stamp_w,
                        line_y + (stamp_h - t::type::kMeta) / 2.0f,
                        t::type::kMeta,
                        message.outgoing && message.read ? t::kBlue
                                                         : t::kOverlay0,
                        stamp);
            }

            if (!failure.empty()) {
                d::text(content_x, line_y + stamp_h, t::type::kMeta, t::kRed,
                        d::elide(t::type::kMeta, failure, lay.inner_w));
                (void)failure_h;
            }

            y -= t::metric::kBubbleGap;
            drawn = true;
        }

        // The oldest loaded bubble finished above the top edge only if the list
        // was exhausted while there was still room. That is the signal that
        // scrolling has reached the end of what has been fetched.
        reached_history_top_ = drawn && exhausted && y > body_top;

        // Held inside the content here rather than in pump(), because pump()
        // runs *before* drawing and would be working from the previous frame's
        // extent. That stale value cancelled the user's keypress in the same
        // frame it was made: scrolling up loaded more history and then snapped
        // the view straight back, so nothing ever appeared to happen.
        conversation_extent_ =
            std::max(0.0f, conversation_scroll_ + (body_top - y));

        // The extent grows a bubble at a time, because the loop stops at the
        // top edge and never measures what is above it. That is fine for a key
        // press but wrong for a jump, which already knows the exact answer — so
        // a jump is not clamped on the frame it lands.
        if (!jumped) {
            conversation_scroll_ =
                std::min(conversation_scroll_, conversation_extent_);
        }

        d::pop_clip();
    }

    // The compose row, frame 02: a button on the left, the field, and what to
    // press. Desktop Telegram has the same shape and that is the point — the
    // way in is a control on screen, not a caption in the hint bar.
    //
    // It used to read "Y — написать сообщение", which was wrong twice over: Y
    // is the message menu now, and text entry is this client's own drawn
    // keyboard rather than swkbd, because a message carries entities and the
    // system keyboard can only return characters.
    d::rect(x, body_bottom, w, t::metric::kComposeHeight, t::kCrust);
    d::rect(x, body_bottom, w, 1.0f, t::kSurface1);

    const float field_h = t::metric::kComposeHeight - 20.0f;
    const float row_y = body_bottom + 10.0f;
    const float row_cy = row_y + field_h / 2.0f;
    const float button = field_h;

    // Left: the attachment button, which on this console is the album. Drawn
    // with the key that presses it, the way every control in the deck is.
    const bool can_attach = open && model_.can_compose;
    d::rounded(x + t::metric::kPadding, row_y, button, button, button / 2.0f,
               can_attach ? t::kSurface2 : t::kMantle);
    d::ring(x + t::metric::kPadding, row_y, button, button, button / 2.0f, 1.0f,
            can_attach ? t::kSurface1 : t::kMantle);
    if (can_attach) {
        touch_region(x + t::metric::kPadding, row_y, button, button,
                     Touch::Album);
    }
    // A plus, from two bars rather than a glyph: at this size the face's own
    // "+" sits high and thin, and a control's mark should be a mark.
    {
        const float pcx = x + t::metric::kPadding + button / 2.0f;
        const t::Color ink = can_attach ? t::kMauve : t::kSurface1;
        d::rounded(pcx - 8.0f, row_cy - 1.5f, 16.0f, 3.0f, 1.5f, ink);
        d::rounded(pcx - 1.5f, row_cy - 8.0f, 3.0f, 16.0f, 1.5f, ink);
    }
    if (can_attach) {
        // The cap sits on the button's shoulder, small, the way the deck marks
        // a control that also answers to a button.
        draw_shoulder_cap(x + t::metric::kPadding + button - 11.0f,
                          row_y - 3.0f, "X");
    }

    // Right: the microphone, frame 02's own third control on this row. It is
    // the right stick's click — the hint bar names it in words, and this badge
    // is what ties those words to something on screen.
    const float mic_x = x + w - t::metric::kPadding - button;
    if (can_attach) {
        d::rounded(mic_x, row_y, button, button, button / 2.0f, t::kSurface2);
        d::ring(mic_x, row_y, button, button, button / 2.0f, 1.0f, t::kSurface1);
        const float mcx = mic_x + button / 2.0f;
        d::rounded(mcx - 4.0f, row_cy - 11.0f, 8.0f, 14.0f, 4.0f, t::kMauve);
        d::ring(mcx - 8.0f, row_cy - 4.0f, 16.0f, 14.0f, 7.0f, 2.0f, t::kMauve);
        d::rect(mcx - 1.0f, row_cy + 8.0f, 2.0f, 4.0f, t::kMauve);
        // The stick, drawn: a ring with its cap in the middle. No glyph in the
        // loaded faces says "stick", and a tofu box on a control is worse than
        // no badge at all.
        d::circle(mic_x + button - 8.0f, row_y - 1.0f, 9.5f, t::kMauve);
        d::circle(mic_x + button - 8.0f, row_y - 1.0f, 5.0f, t::kCrust);
        touch_region(mic_x, row_y, button, button, Touch::VoiceStart);
    }

    const float field_x = x + t::metric::kPadding + button + 12.0f;
    const float field_w =
        (can_attach ? mic_x - 12.0f : x + w - t::metric::kPadding) - field_x;
    d::rounded(field_x, row_y, field_w, field_h, field_h / 2.0f, t::kSurface0);
    d::ring(field_x, row_y, field_w, field_h, field_h / 2.0f, 1.0f,
            t::kSurface1);
    if (open && model_.can_compose) {
        touch_region(field_x, row_y, field_w, field_h, Touch::Compose);
    }

    // A queue that has stopped moving is otherwise invisible until someone
    // opens the one chat its head belongs to — and by then it can be sixteen
    // messages deep. Shown from every chat, ahead of everything else the field
    // might say.
    const std::string queued =
        model_.pending_outbox_count > 1
            ? (std::string{tr("В очереди: ", "Queued: ")} +
               std::to_string(model_.pending_outbox_count))
            : std::string{};

    const std::string compose_hint =
        !open                  ? std::string{}
        : !queued.empty()      ? queued
        : submission_pending_  ? std::string{tr("Отправка…", "Sending…")}
        : !model_.can_compose  ? std::string{tr("Здесь нельзя писать", "You cannot write here")}
        : !draft_.empty()      ? draft_
                               : std::string{tr("Сообщение", "Message")};
    d::text(field_x + 16.0f,
            row_y + (field_h - t::type::kPreview) / 2.0f - 1.0f,
            t::type::kPreview, draft_.empty() ? t::kOverlay0 : t::kText,
            d::elide(t::type::kPreview, compose_hint, field_w - 108.0f));

    // And the key that opens it, at the field's right edge — "Сообщение —
    // нажмите A" in the frame, as a cap rather than as a sentence.
    if (open && model_.can_compose && !submission_pending_) {
        draw_shoulder_cap(field_x + field_w - 33.0f, row_cy - 9.5f, "A");
    }
}

const std::vector<tg3ds::MessageMedia>& Shell::picker_stickers() const {
    static const std::vector<tg3ds::MessageMedia> kNone;
    switch (picker_tab_) {
        case tg3ds::StickerPickerTab::Favorites:
            return model_.favorite_stickers;
        case tg3ds::StickerPickerTab::Packs:
            return picker_in_pack_ ? model_.opened_sticker_pack : kNone;
        case tg3ds::StickerPickerTab::CustomEmoji:
            // Premium emoji are packs of documents like stickers are, and the
            // application layer keeps them in their own list.
            return picker_in_pack_ ? model_.opened_sticker_pack : kNone;
        case tg3ds::StickerPickerTab::Recent:
            return model_.recent_stickers;
    }
}

std::size_t Shell::picker_columns() const {
    // The same arithmetic the grid draws with, so a press moves exactly one
    // row. Deriving it twice from different numbers is how a cursor ends up
    // landing a column off at one screen size and not another.
    const float usable = d::width() - t::metric::kPadding * 2.0f;
    return std::max<std::size_t>(
        1, static_cast<std::size_t>(usable / kPickerCell));
}

bool Shell::picker_listing_packs() const {
    return (picker_tab_ == tg3ds::StickerPickerTab::Packs ||
            picker_tab_ == tg3ds::StickerPickerTab::CustomEmoji) &&
           !picker_in_pack_;
}

const std::vector<tg3ds::StickerPack>& Shell::picker_packs() const {
    return picker_tab_ == tg3ds::StickerPickerTab::CustomEmoji
               ? model_.installed_custom_emoji_packs
               : model_.installed_sticker_packs;
}

void Shell::set_picker_tab(tg3ds::StickerPickerTab tab) {
    picker_tab_ = tab;
    picker_cursor_ = 0;
    picker_in_pack_ = false;
    // A different list entirely: what was asked for in the last one says
    // nothing about this one.
    picker_asked_previews_.clear();

    // One request per tab per session. The controller keeps the result in the
    // model, so re-entering a tab costs nothing.
    if (tab == tg3ds::StickerPickerTab::Recent && !picker_asked_recent_) {
        picker_asked_recent_ = true;
        queue(UiActionType::LoadRecentStickers);
    } else if (tab == tg3ds::StickerPickerTab::Favorites &&
               !picker_asked_favorites_) {
        picker_asked_favorites_ = true;
        queue(UiActionType::LoadFavedStickers);
    } else if (tab == tg3ds::StickerPickerTab::Packs && !picker_asked_packs_) {
        picker_asked_packs_ = true;
        queue(UiActionType::LoadStickerPacks);
    } else if (tab == tg3ds::StickerPickerTab::CustomEmoji &&
               !picker_asked_emoji_) {
        picker_asked_emoji_ = true;
        queue(UiActionType::LoadCustomEmojiPacks);
    }
}

void Shell::move_picker_cursor(int delta) {
    const bool listing = picker_listing_packs();
    const std::size_t count =
        listing ? picker_packs().size() : picker_stickers().size();
    if (count == 0) return;

    std::size_t& cursor = listing ? picker_pack_cursor_ : picker_cursor_;
    const auto position = static_cast<long>(cursor) + delta;
    cursor = static_cast<std::size_t>(
        std::min<long>(std::max<long>(0, position),
                       static_cast<long>(count) - 1));
}

void Shell::draw_sticker_picker() const {
    // Drawn **into the composer's panel**, in the same place and at the same
    // size as the emoji sheet. It used to be a separate full-screen window,
    // which made one feature wear two shapes.
    const float w = d::width();
    const float top = composer_.sheet_top();
    const float sheet_h = composer_.sheet_height();

    const bool listing = picker_listing_packs();

    // The sets, as chips rather than as one word. A heading that read only
    // "Недавние" made the other two invisible — "где мои наборы" — even with
    // the bumpers captioned along the bottom. Frame 03b draws its own second
    // strip for exactly this reason.
    using Tab = tg3ds::StickerPickerTab;
    if (picker_tab_ != Tab::CustomEmoji) {
        static constexpr Tab kSets[] = {Tab::Recent, Tab::Favorites,
                                        Tab::Packs};
        float x = t::metric::kPadding;
        // The bumper that moves left, then the chips, then the one that moves
        // right: the strip says how it is operated.
        d::text(x, top + 6.0f, t::type::kMeta, t::kOverlay0, "ZL");
        x += d::measure(t::type::kMeta, "ZL") + 10.0f;
        for (Tab set : kSets) {
            const std::string label = picker_tab_label(set);
            const float label_w = d::measure(t::type::kMeta, label);
            const bool active = set == picker_tab_;
            if (active) {
                d::rounded(x - 7.0f, top + 2.0f, label_w + 14.0f, 20.0f, 5.0f,
                           t::kSectionGlow);
                d::rounded(x - 6.0f, top + 3.0f, label_w + 12.0f, 18.0f, 4.0f,
                           t::kSection);
            }
            d::text(x, top + 6.0f, t::type::kMeta,
                    active ? t::kText : t::kOverlay0, label);
            touch_region(x - 7.0f, top, label_w + 14.0f, 24.0f,
                         Touch::PickerSet,
                         set == Tab::Recent ? 0 : (set == Tab::Favorites ? 1 : 2));
            x += label_w + 18.0f;
        }
        d::text(x - 8.0f, top + 6.0f, t::type::kMeta, t::kOverlay0, "ZR");
        if (picker_in_pack_ && !model_.opened_sticker_pack_title.empty()) {
            const std::string title = model_.opened_sticker_pack_title;
            d::text(w - t::metric::kPadding -
                        d::measure(t::type::kMeta, title, d::Face::Regular),
                    top + 6.0f, t::type::kMeta, t::kMauve,
                    d::elide(t::type::kMeta, title, w * 0.35f));
        }
    } else {
        std::string heading = picker_tab_label(picker_tab_);
        if (picker_in_pack_ && !model_.opened_sticker_pack_title.empty()) {
            heading += "  ·  " + model_.opened_sticker_pack_title;
        }
        d::text(t::metric::kPadding, top + 6.0f, t::type::kMeta, t::kMauve,
                d::elide(t::type::kMeta, heading, w * 0.7f));
    }

    const float grid_top = top + 30.0f;
    const float grid_h = sheet_h - 30.0f;
    d::push_clip(0, grid_top, w, grid_h);

    if (listing) {
        // A pack has no picture until it is opened, so its name is what there
        // is to show. One column, because a title is a line of text.
        const std::vector<tg3ds::StickerPack>& packs = picker_packs();
        const float row_h = 36.0f;
        const auto visible = static_cast<std::size_t>(grid_h / row_h);
        std::size_t first = 0;
        if (visible > 0 && picker_pack_cursor_ >= visible) {
            first = picker_pack_cursor_ - visible + 1;
        }
        float y = grid_top;
        for (std::size_t i = first; i < packs.size() && y < grid_top + grid_h;
             ++i, y += row_h) {
            if (i == picker_pack_cursor_) {
                d::rounded(t::metric::kPadding - 6.0f, y + 1.0f,
                           w - t::metric::kPadding * 2.0f + 12.0f, row_h - 2.0f,
                           6.0f, t::kSurface0);
            }
            d::text(t::metric::kPadding, y + (row_h - t::type::kPreview) / 2.0f,
                    t::type::kPreview, i == picker_pack_cursor_ ? t::kText
                                                                : t::kSubtext0,
                    d::elide(t::type::kPreview, packs[i].title, w * 0.7f));
            const std::string count = std::to_string(packs[i].count);
            d::text(w - t::metric::kPadding - d::measure(t::type::kMeta, count),
                    y + (row_h - t::type::kMeta) / 2.0f, t::type::kMeta,
                    t::kOverlay0, count);
            touch_region(0.0f, y, w, row_h, Touch::PickerPack, i);
        }
        if (packs.empty()) {
            const bool loading =
                picker_tab_ == tg3ds::StickerPickerTab::CustomEmoji
                    ? model_.custom_emoji_packs_loading
                    : model_.sticker_packs_loading;
            d::text(t::metric::kPadding, grid_top + 10.0f, t::type::kPreview,
                    t::kOverlay0, loading ? tr("Загрузка наборов…", "Loading packs…") : tr("Наборов нет", "No packs"));
        }
        d::pop_clip();
        return;
    }

    const std::vector<tg3ds::MessageMedia>& stickers = picker_stickers();
    const_cast<Shell*>(this)->picker_visible_.clear();

    // The same cell as the emoji sheet, so the two grids line up.
    const std::size_t columns = std::max<std::size_t>(
        1, static_cast<std::size_t>((w - t::metric::kPadding * 2.0f) /
                                    kPickerCell));
    const float cell = (w - t::metric::kPadding * 2.0f) /
                       static_cast<float>(columns);
    const auto rows_visible = static_cast<std::size_t>(grid_h / kPickerCell);
    const std::size_t cursor_row = picker_cursor_ / columns;
    std::size_t first_row = 0;
    if (rows_visible > 0 && cursor_row >= rows_visible) {
        first_row = cursor_row - rows_visible + 1;
    }

    for (std::size_t i = first_row * columns; i < stickers.size(); ++i) {
        const std::size_t row = i / columns - first_row;
        const std::size_t column = i % columns;
        const float cell_x =
            t::metric::kPadding + static_cast<float>(column) * cell;
        const float cell_y = grid_top + static_cast<float>(row) * kPickerCell;
        if (cell_y + kPickerCell > grid_top + grid_h) break;

        if (i == picker_cursor_) {
            d::rounded(cell_x + 1.0f, cell_y + 1.0f, cell - 2.0f,
                       kPickerCell - 2.0f, 7.0f, t::kMauve);
            d::rounded(cell_x + 3.0f, cell_y + 3.0f, cell - 6.0f,
                       kPickerCell - 6.0f, 5.0f, t::kSurface0);
        }
        // The sticker itself. Picker documents arrive **one at a time**
        // through PreviewSticker, so a cell shows its alt emoji until its own
        // picture lands, and the grid fills in as they do.
        const float inset = 6.0f;
        if (!media::draw_sticker_media(stickers[i], 0, cell_x + inset,
                                       cell_y + inset,
                                       kPickerCell - inset * 2.0f)) {
            const std::string& alt = stickers[i].alt;
            const std::string mark = alt.empty() ? std::string{"?"} : alt;
            d::text(cell_x + (cell - d::measure(t::type::kTitle, mark)) / 2.0f,
                    cell_y + (kPickerCell - t::type::kTitle) / 2.0f,
                    t::type::kTitle, t::kText, mark);
        }
        touch_region(cell_x, cell_y, cell, kPickerCell, Touch::PickerCell, i);
        if (picker_visible_.size() < 64) {
            const_cast<Shell*>(this)->picker_visible_.push_back(stickers[i].id);
        }
    }

    if (stickers.empty()) {
        const bool loading = picker_tab_ == tg3ds::StickerPickerTab::Favorites
                                 ? model_.favorite_stickers_loading
                                 : (picker_in_pack_
                                        ? model_.opened_sticker_pack_loading
                                        : model_.stickers_loading);
        d::text(t::metric::kPadding, grid_top + 10.0f, t::type::kPreview,
                t::kOverlay0, loading ? "Загрузка…" : "Пусто");
    }
    d::pop_clip();
}

void Shell::draw_topic_list(float x, float w) const {
    const float h = d::height() - t::metric::kFooterHeight;
    // Everything in this pane is measured from under the screen's top bar.
    const float pane_top = 0.0f;
    d::rect(x, pane_top, w, h - pane_top, t::kBase);
    d::rect(x, pane_top, w, t::metric::kPaneHeaderHeight, t::kCrust);
    d::rect(x, t::metric::kPaneHeaderHeight - 1.0f, w, 1.0f, t::kSurface1);
    draw_status_corner(x + w - t::metric::kPadding,
                       t::metric::kPaneHeaderHeight / 2.0f);

    if (focus_ == Focus::Conversation) {
        d::rect(x, pane_top, t::metric::kFocusRail, h - pane_top, t::kMauve);
    }

    const std::string title =
        model_.selected_dialog < model_.dialogs.size()
            ? model_.dialogs[model_.selected_dialog].title
            : std::string{"Темы"};
    d::text(x + t::metric::kPadding + t::metric::kFocusRail,
            pane_top + (t::metric::kPaneHeaderHeight - t::type::kTitle) / 2.0f -
                2.0f,
            t::type::kTitle, t::kText,
            d::elide(t::type::kTitle, title, w * 0.55f));

    // The bindings are on the hint bar along the bottom now.
    const float top = pane_top + t::metric::kPaneHeaderHeight;
    d::push_clip(x, top, w, h - top);

    const float row_h = t::metric::kRowHeight;
    const auto visible = static_cast<std::size_t>((h - top) / row_h);

    // Scrolled from the controller's own selection: the topic cursor lives in
    // the model, because SelectForumTopicNext is also what tells it to fetch
    // the next page of topics.
    const std::size_t cursor = model_.selected_forum_topic;
    std::size_t first = topic_top_;
    if (cursor < first) first = cursor;
    if (visible > 0 && cursor >= first + visible) first = cursor - visible + 1;
    topic_top_ = first;

    float y = top;
    for (std::size_t index = first;
         index < model_.forum_topics.size() && y < h; ++index, y += row_h) {
        const tg3ds::ForumTopic& topic = model_.forum_topics[index];
        touch_region(x, y, w, row_h, Touch::Topic, index);
        if (index == cursor) {
            d::rounded(x + 6, y + 2, w - 12, row_h - 4, 8,
                       focus_ == Focus::Conversation ? t::kSurface0
                                                     : t::kIncoming);
        }

        float text_x = x + t::metric::kPadding;
        // A closed topic is read-only, which is worth knowing before opening
        // it rather than after finding the composer refuses.
        if (topic.closed || topic.pinned) {
            const std::string mark = topic.closed ? "замок" : "закреп";
            d::text(text_x, y + 14.0f, t::type::kMeta,
                    topic.closed ? t::kOverlay0 : t::kPeach, mark);
            text_x += d::measure(t::type::kMeta, mark) + 10.0f;
        }

        float text_w = x + w - text_x - t::metric::kPadding;
        if (topic.unread > 0) {
            const std::string count = std::to_string(topic.unread);
            const float badge_w = d::measure(t::type::kMeta, count) + 14.0f;
            const float badge_h = 20.0f;
            d::rounded(x + w - t::metric::kPadding - badge_w,
                       y + row_h / 2.0f - badge_h / 2.0f, badge_w, badge_h,
                       badge_h / 2.0f, t::kMauve);
            d::text(x + w - t::metric::kPadding - badge_w + 7.0f,
                    y + row_h / 2.0f - t::type::kMeta * 0.7f, t::type::kMeta,
                    t::kCrust, count);
            text_w -= badge_w + 8.0f;
        }

        d::text(text_x, y + 12.0f, t::type::kName, t::kText,
                d::elide(t::type::kName, topic.title, text_w));
        d::text(x + t::metric::kPadding, y + 36.0f, t::type::kPreview,
                t::kSubtext0,
                d::elide(t::type::kPreview, topic.preview,
                         x + w - t::metric::kPadding * 2.0f -
                             (x + t::metric::kPadding)));
    }

    if (model_.forum_topics.empty()) {
        const std::string empty =
            model_.forum_loading ? "Загрузка тем…" : "Тем нет";
        d::text(x + (w - d::measure(t::type::kPreview, empty)) / 2.0f, h / 2.0f,
                t::type::kPreview, t::kOverlay0, empty);
        // A forum the controller refused to open says why in `detail`, and
        // until now that sentence had nowhere to appear outside the login
        // screen: the pane simply sat empty, which is indistinguishable from a
        // group that has no topics.
        if (!model_.detail.empty()) {
            const bool bad = model_.phase == tg3ds::AppPhase::Error ||
                             model_.phase == tg3ds::AppPhase::NetworkUnavailable;
            d::text(x + (w - d::measure(t::type::kMeta, model_.detail)) / 2.0f,
                    h / 2.0f + 26.0f, t::type::kMeta,
                    bad ? t::kRed : t::kSubtext0,
                    d::elide(t::type::kMeta, model_.detail,
                             w - t::metric::kPadding * 2.0f));
        }
    }

    d::pop_clip();
}

void Shell::video_start(std::size_t message_index) {
    if (message_index >= model_.messages.size()) return;
    const tg3ds::Message& message = model_.messages[message_index];
    if (!media::video_ready(message)) {
        notice_ = tr("Файл ещё не скачан", "The file is not downloaded yet");
        notice_until_ms_ = now_ms() + 4000;
        return;
    }
    std::string error;
    if (!video::open(message.media.local_path, error)) {
        // The decoder's own sentence, not a guess: "no decoder for this
        // stream" and "unsupported frame size" are different problems.
        notice_ = tr("Не воспроизвести: ", "Cannot play: ") + error;
        notice_until_ms_ = now_ms() + 6000;
    }
}

void Shell::draw_photo_viewer() const {
    const float w = d::width();
    const float h = d::height() - t::metric::kFooterHeight;
    // Opaque rather than a scrim over the panes: a photograph judged against a
    // half-visible chat list behind it is a photograph nobody can judge.
    d::rect(0, 0, w, h, t::kCrust);

    const std::size_t index = focus_index();
    if (index == kNoMessage) return;   // pump() closes it on the next frame
    const tg3ds::Message& message = model_.messages[index];

    const float bar = t::metric::kBarHeight;
    const float footer = 40.0f;
    const float area_y = bar;
    const float area_h = std::max(64.0f, h - bar - footer);

    const bool clip = media::has_video(message);
    const bool painted =
        clip ? video::draw(t::metric::kPadding, area_y,
                           w - t::metric::kPadding * 2.0f, area_h)
             : media::draw_photo_full(message, t::metric::kPadding, area_y,
                                      w - t::metric::kPadding * 2.0f, area_h);
    if (!painted) {
        // A clip that has not been fetched yet, a decoder that refused it, or
        // simply the first frame not being ready: each says which.
        const std::string note = media::transfer_note(message);
        std::string waiting = note;
        if (waiting.empty() && clip) {
            waiting = video::active() ? tr("Декодирование…", "Decoding…")
                                      : (video::note().empty()
                                             ? tr("Открытие…", "Opening…")
                                             : video::note());
        }
        if (waiting.empty()) waiting = tr("Открытие…", "Opening…");
        d::text((w - d::measure(t::type::kBody, waiting)) / 2.0f,
                area_y + area_h / 2.0f, t::type::kBody, t::kSubtext0, waiting);
    }

    // The three things a finger wants here: away, back, on. Drawn as marks
    // over the edges of the picture rather than as furniture.
    {
        const float side = 46.0f;
        const float mid = area_y + area_h / 2.0f - side / 2.0f;
        const std::string left = "<";
        const std::string right = ">";
        d::rounded(4.0f, mid, side, side, 10.0f, t::kSurface0);
        d::text(4.0f + (side - d::measure(t::type::kTitle, left)) / 2.0f,
                mid + (side - t::type::kTitle) / 2.0f, t::type::kTitle,
                t::kText, left);
        touch_region(4.0f, mid, side, side, Touch::ViewerPrev);
        d::rounded(w - 4.0f - side, mid, side, side, 10.0f, t::kSurface0);
        d::text(w - 4.0f - side +
                    (side - d::measure(t::type::kTitle, right)) / 2.0f,
                mid + (side - t::type::kTitle) / 2.0f, t::type::kTitle,
                t::kText, right);
        touch_region(w - 4.0f - side, mid, side, side, Touch::ViewerNext);

        const std::string close = tr("B · Закрыть", "B · Close");
        const float bw = d::measure(t::type::kPreview, close) + 28.0f;
        d::rounded(w - t::metric::kPadding - bw, 6.0f, bw, 30.0f, 8.0f,
                   t::kSurface1);
        d::text(w - t::metric::kPadding - bw + 14.0f,
                6.0f + (30.0f - t::type::kPreview) / 2.0f, t::type::kPreview,
                t::kText, close);
        touch_region(w - t::metric::kPadding - bw, 6.0f, bw, 30.0f,
                     Touch::Dismiss);
        if (clip) {
            touch_region(t::metric::kPadding + side, area_y,
                         w - t::metric::kPadding * 2.0f - side * 2.0f, area_h,
                         Touch::ViewerPlay);
        }
    }

    // The playhead, which is the one thing a clip has that a photograph does
    // not, and the only way to tell playing from frozen.
    if (clip && video::active()) {
        const double length = video::duration();
        const double at = video::position();
        const float track_w = w - t::metric::kPadding * 2.0f;
        const float track_y = area_y + area_h + 8.0f;
        d::rounded(t::metric::kPadding, track_y, track_w, 4.0f, 2.0f,
                   t::kSurface1);
        if (length > 0.0) {
            const float done =
                track_w * static_cast<float>(std::min(1.0, at / length));
            d::rounded(t::metric::kPadding, track_y, done, 4.0f, 2.0f,
                       t::kMauve);
        }
        const auto clock = [](double seconds) {
            const int total = static_cast<int>(seconds);
            char text[16];
            std::snprintf(text, sizeof(text), "%d:%02d", total / 60,
                          total % 60);
            return std::string{text};
        };
        std::string line = clock(at);
        if (length > 0.0) line += " / " + clock(length);
        if (video::paused()) line += "  ·  " + std::string{tr("пауза", "paused")};
        if (!video::note().empty()) line += "  ·  " + video::note();
        d::text(t::metric::kPadding, track_y + 10.0f, t::type::kMeta,
                t::kOverlay0, line);
    }

    // Who sent it and when, above the picture.
    std::string header = message.outgoing
                             ? std::string{"Вы"}
                             : (message.author.empty() ? std::string{"Фото"}
                                                       : message.author);
    if (!message.time.empty()) header += " · " + message.time;
    d::text(t::metric::kPadding, (bar - t::type::kName) / 2.0f, t::type::kName,
            t::kText, d::elide(t::type::kName, header, w * 0.6f));

    // Progress stays visible while the full picture is still coming down, even
    // once the thumbnail is on screen — otherwise a soft picture looks like the
    // finished article.
    const std::string note = media::transfer_note(message);
    if (!note.empty()) {
        d::text(w - t::metric::kPadding - d::measure(t::type::kMeta, note),
                (bar - t::type::kMeta) / 2.0f, t::type::kMeta, t::kSubtext0,
                note);
    }

    // The caption, then the way out.
    const float footer_y = h - footer + (footer - t::type::kPreview) / 2.0f;
    if (!message.text.empty()) {
        d::text(t::metric::kPadding, footer_y, t::type::kPreview, t::kText,
                d::elide(t::type::kPreview, message.text, w * 0.65f));
    }
    // The bindings are **not** repeated here. This line predates the hint bar,
    // and once that existed the viewer was saying the same thing twice, six
    // pixels apart — and saying it in stale words, because the arrows step
    // through clips now as well as photographs.
}

namespace {

// The sections the application layer actually has, in its own order, with the
// mockups' Russian labels. `dialog_section_label` exists but answers in
// English, and these are what the design asks for.
struct Section {
    tg3ds::DialogSection value;
    const char* ru;
    const char* en;
};
constexpr Section kSections[] = {
    {tg3ds::DialogSection::All, "Все", "All"},
    {tg3ds::DialogSection::Private, "Личные", "Private"},
    {tg3ds::DialogSection::Groups, "Группы", "Groups"},
    {tg3ds::DialogSection::Channels, "Каналы", "Channels"},
};
constexpr std::size_t kSectionCount =
    sizeof(kSections) / sizeof(kSections[0]);

// The console's own clock, as the mockups show it in the corner.
std::string wall_clock() {
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
    if (localtime_r(&now, &parts) == nullptr) return {};
    char buffer[8] = {};
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d", parts.tm_hour,
                  parts.tm_min);
    return buffer;
}

// Battery, when the service answered. Reported as a percentage or not at all —
// a made-up number in the corner of the screen is worse than an empty corner.
std::string battery_charge() {
    std::uint32_t percent = 0;
    if (R_FAILED(psmGetBatteryChargePercentage(&percent))) return {};
    return std::to_string(percent) + "%";
}

}  // namespace

// Where the archive sits in the strip: one past the last real section. It is
// **not** a `DialogSection` — the application layer models it as a folder you
// open, a row in the list with `DialogKind::Folder` — but a row that behaves
// like a chat and then needs a different button to leave is exactly what read
// as strange. Here it is the fifth chip, and L/R reach it like any other.
std::size_t Shell::section_position() const {
    if (model_.archive_open) return kSectionCount;
    if (folder_ != kNoFolder && folder_ < model_.dialog_folders.size()) {
        return kSectionCount + 1 + folder_;
    }
    for (std::size_t i = 0; i < kSectionCount; ++i) {
        if (kSections[i].value == model_.dialog_section) return i;
    }
    return 0;
}

// Four sections, the archive, and one chip per folder the account keeps.
std::size_t Shell::strip_length() const {
    return kSectionCount + 1 + model_.dialog_folders.size();
}

// What a folder holds. Telegram states it two ways at once: chats named
// outright, and whole classes of chat taken in by a flag. Both are honoured
// here, minus whatever the folder excludes.
//
// One flag cannot be: `bots`. Nothing in a dialog row says whether the person
// on the other end is a bot — the model has no such field — and admitting every
// private chat on that flag would file people as bots. A folder built that way
// still shows the chats it names, which is how most folders are built.
bool Shell::dialog_in_folder(const tg3ds::Dialog& dialog) const {
    if (folder_ == kNoFolder || folder_ >= model_.dialog_folders.size()) {
        return true;
    }
    const tg3ds::AppModel::DialogFolder& folder = model_.dialog_folders[folder_];
    const auto names = [&dialog](const std::vector<std::int64_t>& list) {
        return std::find(list.begin(), list.end(), dialog.id) != list.end();
    };
    if (names(folder.exclude)) return false;

    bool by_class = false;
    switch (dialog.kind) {
        case tg3ds::DialogKind::Direct:
        case tg3ds::DialogKind::Saved:
            by_class = folder.contacts || folder.non_contacts;
            break;
        case tg3ds::DialogKind::Group:
            by_class = folder.groups;
            break;
        case tg3ds::DialogKind::Channel:
            by_class = folder.broadcasts;
            break;
        case tg3ds::DialogKind::Folder:
            return false;
    }
    if (!by_class && !names(folder.include)) return false;

    if (folder.exclude_muted && dialog_muted(dialog.id)) return false;
    if (folder.exclude_read && dialog.unread == 0) return false;
    return true;
}

bool Shell::dialog_hidden(const tg3ds::Dialog& dialog) const {
    // The archive is a chip in the bar above, so its row here would be the same
    // destination twice — and the row is the one that then needs a different
    // button to come back from, which is what made it feel odd.
    if (dialog.kind == tg3ds::DialogKind::Folder) return true;
    return !dialog_in_folder(dialog);
}

void Shell::go_to_section(std::size_t position) {
    if (position >= strip_length()) return;
    if (position == section_position()) return;

    // The controller refuses to change section while a conversation is open
    // (`controller.cpp:1645`), so leaving it is part of the action rather than
    // something to work around. Queued first, and both are dispatched in order.
    if (model_.chat_open || model_.forum_open) {
        queue(UiActionType::BackToDialogs);
        focus_ = Focus::List;
        focus_id_ = 0;
    }
    // Leaving the archive is its own action, and it has to go first: a section
    // change while the archive is open would be applied to the archive's list.
    if (model_.archive_open) queue(UiActionType::BackToInbox);

    // A folder is a filter over the whole list, so leaving one means going back
    // to every chat — otherwise the section that was showing when the folder
    // was chosen would still be narrowing what the folder can hold.
    folder_ = kNoFolder;

    if (position == kSectionCount) {
        // Into the archive. Opening its **row** was the old way, and from
        // "Личные", "Группы" or "Каналы" there is no row: `dialog_in_section`
        // puts a folder in the "Все" section and in no other, so R from
        // "Каналы" searched the list, found nothing and did nothing at all.
        // `OpenArchive` needs no row.
        //
        // One action, not two. `OpenArchive` puts the section back to
        // everything itself — queueing that separately first sent a dialogs
        // page request in between, and a page comes back without the pinned
        // chats in it.
        queue(UiActionType::OpenArchive);
    } else if (position > kSectionCount) {
        folder_ = position - kSectionCount - 1;
        // The folder decides what is shown from here on, so the section under
        // it goes back to everything: a folder of channels seen through the
        // "Личные" section would be empty and look broken.
        if (model_.dialog_section != tg3ds::DialogSection::All) {
            UiAction action;
            action.type = UiActionType::SetDialogSection;
            action.value =
                static_cast<std::int32_t>(tg3ds::DialogSection::All);
            pending_.push_back(std::move(action));
        }
    } else {
        UiAction action;
        action.type = UiActionType::SetDialogSection;
        action.value = static_cast<std::int32_t>(kSections[position].value);
        pending_.push_back(std::move(action));
    }
    cursor_ = 0;
    list_top_ = 0;
}

void Shell::cycle_section(int delta) {
    const auto next = static_cast<long>(section_position()) + delta;
    if (next < 0 || next >= static_cast<long>(strip_length())) return;
    go_to_section(static_cast<std::size_t>(next));
}

float Shell::draw_status_corner(float right, float cy) {
    // The console's own status, small: the clock and the charge. It used to
    // own a third of a full-width bar; here it is a corner of the
    // conversation's header and asks for nothing more.
    float x = right;
    const std::string charge = battery_charge();
    if (!charge.empty()) {
        const float pct_w = d::measure(t::type::kLabel, charge);
        x -= pct_w;
        d::text(x, cy - t::type::kLabel * 0.66f, t::type::kLabel, t::kSubtext0,
                charge);
        // A battery, drawn: a body, a nub and a fill in proportion.
        const float bw = 20.0f;
        const float bh = 10.0f;
        x -= bw + 8.0f;
        d::ring(x, cy - bh / 2.0f, bw, bh, 2.5f, 1.5f, t::kOverlay0);
        d::rect(x + bw, cy - 2.5f, 2.0f, 5.0f, t::kOverlay0);
        const int percent = std::atoi(charge.c_str());
        const float fill = std::max(0.0f, std::min(1.0f, percent / 100.0f));
        d::rect(x + 3.0f, cy - bh / 2.0f + 3.0f, (bw - 6.0f) * fill, bh - 6.0f,
                percent <= 15 ? t::kRed : t::kSubtext0);
        x -= 12.0f;
    }
    const std::string clock = wall_clock();
    if (!clock.empty()) {
        const float clock_w = d::measure(t::type::kMeta, clock);
        x -= clock_w;
        d::text(x, cy - t::type::kMeta * 0.66f, t::type::kMeta, t::kSubtext1,
                clock);
    }
    return x;
}

void Shell::draw_list_header(float x, float w) const {
    const float band = t::metric::kPaneHeaderHeight;
    const float strip = t::metric::kTabStripHeight;
    d::rect(x, 0.0f, w, band + strip, t::kCrust);
    d::rect(x, band + strip - 1.0f, w, 1.0f, t::kSurface1);

    // ── Who, and whether the line is up ─────────────────────────────────────
    const float pad = t::metric::kPadding + t::metric::kFocusRail;
    const float mark = 34.0f;
    const float mark_cx = x + pad + mark / 2.0f;
    const float mark_cy = band / 2.0f;
    d::circle(mark_cx, mark_cy, mark / 2.0f, t::kOutgoing);
    d::ring_circle(mark_cx, mark_cy, mark / 2.0f, 2.0f, t::kMauve);
    d::text(mark_cx - d::measure(t::type::kName, "S", d::Face::Bold) / 2.0f,
            mark_cy - t::type::kName * 0.68f, t::type::kName, t::kTeal, "S",
            d::Face::Bold);

    // The "+" pill on the right: the settings, said where the eye already is.
    const std::string gear = tr("Настройки", "Settings");
    const float pill_h = 28.0f;
    const float gear_w = d::measure(t::type::kLabel, gear);
    const float pill_w = 22.0f + 8.0f + gear_w + 14.0f;
    const float pill_x = x + w - t::metric::kPadding - pill_w;
    const float pill_y = mark_cy - pill_h / 2.0f;
    d::rounded(pill_x, pill_y, pill_w, pill_h, pill_h / 2.0f, t::kSurface2);
    d::ring(pill_x, pill_y, pill_w, pill_h, pill_h / 2.0f, 1.0f, t::kSurface1);
    draw_cap(pill_x + 4.0f, mark_cy, "+", false, t::type::kLabel, 22.0f);
    d::text(pill_x + 4.0f + 22.0f + 8.0f, mark_cy - t::type::kLabel * 0.66f,
            t::type::kLabel, t::kSubtext1, gear);
    touch_region(pill_x, 0.0f, pill_w + t::metric::kPadding, band,
                 Touch::OpenSettings);

    const float text_x = x + pad + mark + 12.0f;
    const float text_w = pill_x - 12.0f - text_x;
    // With one account the product; with several, which of them this is —
    // and once the account has a name, the name is the more useful answer.
    const std::string who = model_.account_name.empty()
                                ? std::string{"Sporegram"}
                                : model_.account_name;
    d::text(text_x, mark_cy - 21.0f, t::type::kName, t::kText,
            d::elide(t::type::kName, who, text_w, d::Face::Bold),
            d::Face::Bold);

    const bool via_proxy = tg3ds::platform::current_proxy().enabled();
    std::string state;
    t::Color dot = t::kYellow;
    if (model_.connected) {
        state = via_proxy ? tr("Подключено · через прокси",
                               "Connected · via proxy")
                          : tr("Подключено", "Connected");
        dot = t::kGreen;
    } else if (model_.phase == tg3ds::AppPhase::NetworkUnavailable) {
        state = tr("Нет сети", "No network");
        dot = t::kRed;
    } else {
        state = via_proxy ? tr("Подключение через прокси…",
                               "Connecting via proxy…")
                          : tr("Подключение…", "Connecting…");
    }
    if (folder_ != kNoFolder && folder_ < model_.dialog_folders.size() &&
        !model_.dialog_folders[folder_].title.empty()) {
        state += "  ·  " + model_.dialog_folders[folder_].title;
    }
    d::circle(text_x + 4.0f, mark_cy + 12.0f, 4.0f, dot);
    d::text(text_x + 14.0f, mark_cy + 12.0f - t::type::kLabel * 0.7f,
            t::type::kLabel, t::kSubtext0,
            d::elide(t::type::kLabel, state, text_w - 14.0f));

    // ── The section tabs, bracketed by the bumpers that move along them ─────
    const float cy = band + strip / 2.0f - 1.0f;
    const float cap_h = 22.0f;
    const float left_cap_x = x + t::metric::kPadding;
    const float l_w = draw_cap(left_cap_x, cy, "L", false, t::type::kLabel, cap_h);
    const float r_w = cap_width("R", t::type::kLabel) * cap_h /
                      t::metric::kKeyCapHeight;
    const float right_cap_x = x + w - t::metric::kPadding - r_w;
    draw_cap(right_cap_x, cy, "R", false, t::type::kLabel, cap_h);

    const float strip_x = left_cap_x + l_w + 8.0f;
    const float strip_end = right_cap_x - 8.0f;
    const std::size_t here = section_position();
    const std::size_t chips = strip_length();
    const float tab_pad = 10.0f;
    const float size = t::type::kMeta;

    std::vector<std::string> labels(chips);
    std::vector<float> widths(chips, 0.0f);
    for (std::size_t i = 0; i < chips; ++i) {
        if (i == kSectionCount) {
            labels[i] = tr("Архив", "Archive");
        } else if (i < kSectionCount) {
            labels[i] = tr(kSections[i].ru, kSections[i].en);
        } else {
            const tg3ds::AppModel::DialogFolder& folder =
                model_.dialog_folders[i - kSectionCount - 1];
            labels[i] = folder.title.empty() ? tr("Папка", "Folder")
                                              : folder.title;
        }
        widths[i] = d::measure(size, labels[i]) + tab_pad * 2.0f;
    }

    // Scroll by the least that keeps the active tab in view; a small fade
    // mark on either side says there is more.
    std::size_t first = 0;
    float run = 0.0f;
    for (std::size_t i = 0; i <= here && i < chips; ++i) run += widths[i] + 2.0f;
    while (first < here && strip_x + run > strip_end) {
        run -= widths[first++] + 2.0f;
    }
    float tx = strip_x;
    d::push_clip(strip_x - 2.0f, band, strip_end - strip_x + 4.0f, strip);
    for (std::size_t i = first; i < chips; ++i) {
        const float tab_w = widths[i];
        if (tx >= strip_end) break;
        const bool active = i == here;
        const float tab_h = 26.0f;
        const float tab_y = cy - tab_h / 2.0f;
        if (active) {
            d::rounded(tx, tab_y, tab_w, tab_h, tab_h / 2.0f, t::kOutgoing);
            d::ring(tx, tab_y, tab_w, tab_h, tab_h / 2.0f, 1.5f, t::kMauve);
        }
        d::text(tx + tab_pad, cy - size * 0.68f, size,
                active ? t::kText : t::kSubtext0, labels[i]);
        touch_region(tx, band, tab_w, strip, Touch::Section, i);
        tx += tab_w + 2.0f;
    }
    d::pop_clip();
    if (first > 0) {
        d::rect(strip_x - 4.0f, cy - 6.0f, 2.0f, 12.0f, t::kMauve);
    }
    if (tx > strip_end) {
        d::rect(strip_end + 2.0f, cy - 6.0f, 2.0f, 12.0f, t::kMauve);
    }
}

void Shell::draw_hint_bar(const Hint* left, std::size_t left_count,
                          const Hint* right, std::size_t right_count) const {
    const float w = d::width();
    const float h = d::height();
    const float top = h - t::metric::kFooterHeight;

    // The bar sits on the mockups' own footer ground — the base darkened, not
    // the panel colour — with a hairline above it. On this ground elevation is
    // an edge, never a stack of shadows.
    d::rect(0, top, w, t::metric::kFooterHeight,
            t::Color{t::kGroundBottom.r, t::kGroundBottom.g, t::kGroundBottom.b,
                     0xE6});
    d::rect(0, top, w, 1.0f, t::kSurface1);

    const float cy = top + t::metric::kFooterHeight / 2.0f;

    // One hint: a key cap, then its caption. A caption whose binding is the
    // live one on this screen is a step brighter, so the bar reads as an
    // ordered list of choices rather than as a row of equals.
    const auto draw_one = [&](const Hint& hint, float x) {
        const std::string key = hint.key;
        const float cap_w = draw_cap(x, cy, key, hint.accent, t::type::kHint);
        const float caption_x = x + cap_w + t::metric::kCapGap;
        d::text(caption_x, cy - t::type::kHint * 0.66f, t::type::kHint,
                hint.accent ? t::kCapText : t::kSubtext0, hint.caption);
        return caption_x + d::measure(t::type::kHint, hint.caption);
    };

    // Measured before drawing: the right-hand group is flushed right, and at
    // this size a bar of five hints and a bar of two no longer both fit.
    const auto width_of = [&](const Hint& hint) {
        return cap_width(hint.key, t::type::kHint) + t::metric::kCapGap +
               d::measure(t::type::kHint, hint.caption);
    };

    // What the left-hand group needs, and what is left for the right one. Both
    // groups are truncated rather than overlapped — a caption drawn over
    // another caption is unreadable in a way that a missing one is not, and the
    // ones at the front are the ones that matter.
    float needed = 0.0f;
    std::size_t left_shown = 0;
    const float budget = w - t::metric::kPadding * 2.0f;
    for (std::size_t i = 0; i < left_count; ++i) {
        const float step = width_of(left[i]) + (i > 0 ? t::metric::kHintGap : 0.0f);
        if (needed + step > budget) break;
        needed += step;
        ++left_shown;
    }

    float x = t::metric::kPadding;
    for (std::size_t i = 0; i < left_shown; ++i) {
        x = draw_one(left[i], x) + t::metric::kHintGap;
    }

    if (right_count > 0) {
        // Dropped from the end until the group fits in what the left one left,
        // so a narrow screen loses "− Подсказки" before it loses "↑↓ Чат".
        std::size_t shown = right_count;
        float total = 0.0f;
        while (shown > 0) {
            total = 0.0f;
            for (std::size_t i = 0; i < shown; ++i) {
                total += width_of(right[i]);
                if (i + 1 < shown) total += t::metric::kHintGap;
            }
            if (x + total <= w - t::metric::kPadding) break;
            --shown;
        }
        float rx = w - t::metric::kPadding - total;
        for (std::size_t i = 0; i < shown; ++i) {
            rx = draw_one(right[i], rx) + t::metric::kHintGap;
        }
    }
}

void Shell::draw_notice() const {
    if (notice_.empty() || now_ms() >= notice_until_ms_) return;
    const float w = d::width();
    const float bar = t::metric::kFooterHeight;
    const float h = d::height() - bar;
    const float row = 34.0f;
    const float y = h - row - 8.0f;

    const std::string text = d::elide(t::type::kPreview, notice_,
                                      w - t::metric::kPadding * 6.0f);
    const float text_w = d::measure(t::type::kPreview, text);
    const float panel_w = text_w + t::metric::kPadding * 3.0f;
    const float x = (w - panel_w) / 2.0f;

    const bool bad = model_.phase == tg3ds::AppPhase::Error ||
                     model_.phase == tg3ds::AppPhase::NetworkUnavailable;
    // A toast with its own elevation: it floats over a conversation, and
    // without an edge and a shadow it read as a stray line of text in it.
    d::rounded(x - 2.0f, y, panel_w + 4.0f, row + 5.0f, row / 2.0f,
               t::Color{0x00, 0x00, 0x00, 0x55});
    d::rounded(x, y, panel_w, row, row / 2.0f, t::kCrust);
    d::ring(x, y, panel_w, row, row / 2.0f, 1.0f, bad ? t::kRed : t::kSurface1);
    d::text(x + t::metric::kPadding * 1.5f,
            y + row / 2.0f - t::type::kPreview * 0.66f, t::type::kPreview,
            bad ? t::kRed : t::kSubtext1, text);
}

void Shell::draw_exit_confirm() const {
    const float w = d::width();
    const float h = d::height();
    const bool logout = logout_confirm_;
    // The screen behind stays visible and dimmed: this is a question about
    // leaving it, not a screen of its own. It used to be painted out
    // completely, because the draw layer had no way to lay one colour over
    // another — and a question that hides what it is about is a worse question.
    d::rect(0, 0, w, h, t::Color{0x0B, 0x0C, 0x13, 0xCC});

    std::string title = tr("Выйти из Sporegram?", "Quit Sporegram?");
    std::string body = tr("Сессия останется — в следующий раз вход не нужен.", "The session stays — no sign-in next time.");
    if (delete_chat_confirm_) {
        title = tr("Удалить чат?", "Delete this chat?");
        body = delete_chat_both_
                   ? tr("Он исчезнет и у собеседника. Отменить нельзя.",
                        "It goes from the other side too. This cannot be undone.")
                   : tr("Вся переписка будет удалена. Отменить нельзя.",
                        "The whole conversation goes. This cannot be undone.");
    } else if (logout) {
        title = tr("Выйти из аккаунта?", "Sign out?");
        body = tr("Сессия будет закрыта, данные с карты удалены.",
                  "The session is closed and the card's data removed.");
    }
    const float panel_w =
        std::min(w - 80.0f, std::max(360.0f, std::max(d::measure(t::type::kTitle, title),
                                     d::measure(t::type::kPreview, body)) +
                              t::metric::kPadding * 4.0f));
    const float panel_h = 172.0f;
    const float x = (w - panel_w) / 2.0f;
    const float y = (h - panel_h) / 2.0f;

    // The mockups' top elevation: ambient darkness, a hairline, the panel.
    d::rounded(x - 4.0f, y - 2.0f, panel_w + 8.0f, panel_h + 10.0f, 16.0f,
               t::Color{0x00, 0x00, 0x00, 0x66});
    d::rounded(x, y, panel_w, panel_h, 12.0f, t::kCrust);
    d::ring(x, y, panel_w, panel_h, 12.0f, 1.0f, t::kSurface1);
    d::text(x + (panel_w - d::measure(t::type::kTitle, title)) / 2.0f,
            y + 26.0f, t::type::kTitle, t::kText, title);
    d::text(x + (panel_w - d::measure(t::type::kPreview, body)) / 2.0f,
            y + 66.0f, t::type::kPreview, t::kSubtext0,
            d::elide(t::type::kPreview, body, panel_w - 32.0f));

    // The two answers, each wearing the button that gives it. The destructive
    // one is red rather than the accent: the accent is "the thing to press",
    // and on this panel the thing to press is often "нет".
    struct Answer {
        const char* key;
        const char* label;
        bool affirmative;
    };
    const Answer kAnswers[] = {
        {"A",
         delete_chat_confirm_ ? tr("Удалить", "Delete")
                              : (logout ? tr("Выйти", "Sign out")
                                        : tr("Выйти", "Quit")),
         true},
        {"B", delete_chat_confirm_ ? tr("Отмена", "Cancel")
                                   : tr("Остаться", "Stay"),
         false}};
    const float button_h = 42.0f;
    const float button_w = (panel_w - t::metric::kPadding * 2.0f - 12.0f) / 2.0f;
    float button_x = x + t::metric::kPadding;
    for (const Answer& answer : kAnswers) {
        const float by = y + panel_h - button_h - 18.0f;
        const bool destructive = answer.affirmative &&
                                 (delete_chat_confirm_ || logout_confirm_);
        const t::Color fill = answer.affirmative
                                  ? (destructive ? t::kRed : t::kMauve)
                                  : t::kSurface2;
        draw_key_button(button_x, by, button_w, button_h, answer.key,
                        answer.label, fill,
                        answer.affirmative ? t::kCrust : t::kCapText,
                        !answer.affirmative);
        touch_region(button_x, by, button_w, button_h,
                     answer.affirmative ? Touch::ExitYes : Touch::ExitNo);
        button_x += button_w + 12.0f;
    }
}

void Shell::emit_hints(std::vector<Hint>& primary, std::vector<Hint>& secondary,
                       const Hint* left, std::size_t left_count,
                       const Hint* right, std::size_t right_count) {
    for (std::size_t i = 0; i < left_count; ++i) primary.push_back(left[i]);
    for (std::size_t i = 0; i < right_count; ++i) secondary.push_back(right[i]);
}

bool Shell::help_available() const {
    if (locked_ || passcode_stage_ != 0) return false;
    if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) return false;
    // Minus already means something on these: a new line, the caption, quit.
    if (composer_.open() || album_open_) return false;
    if (proxy_screen_open_) return true;
    if (showing_login() || showing_startup()) return false;
    return true;
}

void Shell::draw_footer() const {
    std::vector<Hint> primary;
    std::vector<Hint> secondary;
    footer_hints(primary, secondary);
    const bool help = help_available();

    if (!hints_visible_) {
        // Hiding the bar must not hide the way back to it: one cap stays in
        // the corner, and minus still opens the full list.
        const float cy = d::height() - 18.0f;
        draw_cap(d::width() - t::metric::kPadding - 22.0f, cy, "-", false,
                 t::type::kLabel, 22.0f);
        if (help) {
            touch_region(d::width() - 60.0f, d::height() - 40.0f, 60.0f, 40.0f,
                         Touch::HelpOpen);
        }
        return;
    }
    if (!help) {
        // Screens where minus is taken keep their whole bar, as before.
        draw_hint_bar(primary.data(), primary.size(), secondary.data(),
                      secondary.size());
        return;
    }
    // At most four: the ones that do this screen's work first, then the most
    // useful navigation, and on the right a single way to all the rest.
    constexpr std::size_t kShown = 4;
    std::vector<Hint> shown;
    for (const Hint& hint : primary) {
        if (shown.size() < kShown) shown.push_back(hint);
    }
    for (const Hint& hint : secondary) {
        if (shown.size() < kShown && primary.size() < 3) shown.push_back(hint);
    }
    const Hint kMore[] = {{"-", tr("Все кнопки", "All buttons")}};
    draw_hint_bar(shown.data(), shown.size(), kMore, 1);
    const float w = d::width();
    const float top = d::height() - t::metric::kFooterHeight;
    const float more_w = cap_width("-", t::type::kHint) + t::metric::kCapGap +
                         d::measure(t::type::kHint, kMore[0].caption) + 24.0f;
    touch_region(w - t::metric::kPadding - more_w, top, more_w + 16.0f,
                 t::metric::kFooterHeight, Touch::HelpOpen);
}

void Shell::draw_help() const {
    std::vector<Hint> primary;
    std::vector<Hint> secondary;
    footer_hints(primary, secondary);
    // Everywhere minus opens this, it also closes it.
    secondary.push_back({"-", tr("Закрыть этот список", "Close this list")});

    const float w = d::width();
    const float h = d::height();
    d::rect(0, 0, w, h, t::Color{0x0B, 0x0C, 0x13, 0xC8});
    touch_region(0, 0, w, h, Touch::HelpClose);

    // Two columns, and they mean something: what this screen does on the
    // left, how to move about on the right.
    const bool two = !primary.empty();
    const std::size_t rows = std::max(primary.size(), secondary.size());
    const float row_h = 40.0f;
    const float col_w = 330.0f;
    const float pad = 28.0f;
    const float panel_w = two ? col_w * 2.0f + pad * 3.0f : col_w + pad * 2.0f;
    const float head_h = 84.0f;
    const float kicker_h = 26.0f;
    const float panel_h =
        head_h + kicker_h + row_h * static_cast<float>(rows) + 58.0f;
    const float x = (w - panel_w) / 2.0f;
    const float y = std::max(12.0f, (h - panel_h) / 2.0f);

    d::rounded(x - 4.0f, y - 2.0f, panel_w + 8.0f, panel_h + 10.0f, 18.0f,
               t::Color{0x00, 0x00, 0x00, 0x66});
    d::rounded(x, y, panel_w, panel_h, 14.0f, t::kCrust);
    d::ring(x, y, panel_w, panel_h, 14.0f, 1.0f, t::kSurface1);

    d::text(x + pad, y + 18.0f, t::type::kTitle, t::kText,
            tr("Кнопки", "Buttons"), d::Face::Bold);
    d::text(x + pad, y + 50.0f, t::type::kMeta, t::kSubtext0,
            tr("Что делает каждая кнопка на этом экране",
               "What each button does on this screen"));
    d::rect(x + pad, y + head_h - 6.0f, panel_w - pad * 2.0f, 1.0f,
            t::kSurface1);

    const auto column = [&](const std::vector<Hint>& list, float cx,
                            const char* kicker) {
        d::text(cx, y + head_h + 4.0f, t::type::kLabel, t::kOverlay0, kicker,
                d::Face::Bold);
        float cap_col = 0.0f;
        for (const Hint& hint : list) {
            cap_col = std::max(cap_col, cap_width(hint.key, t::type::kMeta) *
                                            28.0f / t::metric::kKeyCapHeight);
        }
        for (std::size_t i = 0; i < list.size(); ++i) {
            const float cy = y + head_h + kicker_h + row_h * static_cast<float>(i) +
                             row_h / 2.0f;
            const Hint& hint = list[i];
            draw_cap(cx, cy, hint.key, hint.accent, t::type::kMeta, 28.0f);
            const float text_x = cx + cap_col + 14.0f;
            d::text(text_x, cy - t::type::kPreview * 0.66f, t::type::kPreview,
                    hint.accent ? t::kText : t::kSubtext1,
                    d::elide(t::type::kPreview, hint.caption,
                             cx + col_w - text_x));
        }
    };
    if (two) {
        column(primary, x + pad, tr("НА ЭТОМ ЭКРАНЕ", "ON THIS SCREEN"));
        d::rect(x + pad + col_w + pad / 2.0f, y + head_h + 4.0f, 1.0f,
                kicker_h + row_h * static_cast<float>(rows) - 8.0f,
                t::kSurface1);
        column(secondary, x + pad * 2.0f + col_w,
               tr("НАВИГАЦИЯ", "NAVIGATION"));
    } else {
        column(secondary, x + pad, tr("НАВИГАЦИЯ", "NAVIGATION"));
    }

    const std::string close = tr("B или −  —  закрыть", "B or −  —  close");
    d::text(x + (panel_w - d::measure(t::type::kMeta, close)) / 2.0f,
            y + panel_h - 34.0f, t::type::kMeta, t::kOverlay0, close);
}

void Shell::footer_hints(std::vector<Hint>& primary,
                         std::vector<Hint>& secondary) const {
    if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
        const Hint kLeft[] = {
            {"A",
             delete_chat_confirm_
                 ? tr("Удалить чат", "Delete the chat")
                 : (logout_confirm_ ? tr("Выйти из аккаунта", "Sign out")
                                    : tr("Выйти", "Quit")),
             true},
            {"B", delete_chat_confirm_ ? tr("Отмена", "Cancel")
                                       : tr("Остаться", "Stay")}};
        emit_hints(primary, secondary, kLeft, 2, nullptr, 0);
        return;
    }
    if (composer_.open()) {
        if (composer_.formatting()) {
            const Hint kLeft[] = {{"A", tr("Применить", "Apply"), true},
                                             {"B", tr("Отмена", "Cancel")}};
            emit_hints(primary, secondary, kLeft, 2, nullptr, 0);
            return;
        }
        if (composer_.emoji_sheet()) {
            const Hint kSheet[] = {{"A", tr("Вставить", "Insert"), true},
                                              {"X", tr("Стереть", "Erase")},
                                              {"Y", tr("Пробел", "Space")},
                                              {"B", tr("Вернуться к буквам", "Back to letters")}};
            const Hint kRight[] = {{"L/R", tr("Вкладка", "Tab")},
                                              {"ZL/ZR", tr("Категория", "Category")}};
            emit_hints(primary, secondary, kSheet, 4, kRight, 2);
            return;
        }
        const Hint kLeft[] = {
            // Send first, and in the accent: it is the one binding a reader
            // hunts for on this screen, and it used to sit fourth in a row of
            // five identical grey caps.
            {"R",
             editing_message_id_ != 0 ? tr("Сохранить", "Save")
                                      : tr("Отправить", "Send"),
             true},
            {"A", tr("Напечатать", "Type"), true},
            {"Y", tr("Пробел", "Space")},
            {"X", tr("Стереть", "Erase")},
            {"B", tr("Свернуть клавиатуру", "Hide keyboard")}};
        const Hint kSel[] = {{"+", tr("Формат", "Format")},
                                        {"ZL/ZR", tr("Выделить", "Select")},
                                        {"-", tr("Новая строка", "New line")},
                                        {"L стик", tr("Курсор", "Cursor")}};
        const Hint kPlain[] = {{"ZL/ZR", tr("Выделить", "Select")},
                                          {"-", tr("Новая строка", "New line")},
                                          {"L стик", tr("Курсор", "Cursor")}};
        if (composer_.has_selection()) {
            emit_hints(primary, secondary, kLeft, 5, kSel, 4);
        } else {
            emit_hints(primary, secondary, kLeft, 5, kPlain, 3);
        }
        return;
    }

    if (reaction_pick_) {
        const Hint kLeft[] = {{"A", tr("Поставить", "React"), true},
                              {"B", tr("Отмена", "Cancel")}};
        const Hint kRight[] = {{"< >", tr("Выбор", "Choose")}};
        emit_hints(primary, secondary, kLeft, 2, kRight, 1);
        return;
    }
    if (link_open_) {
        const Hint kQr[] = {{"B", tr("Закрыть", "Close")}};
        emit_hints(primary, secondary, kQr, 1, nullptr, 0);
        return;
    }
    if (forward_open_) {
        const Hint kLeft[] = {{"A", tr("Переслать сюда", "Forward here"), true},
                              {"Y", forward_anonymous_
                                        ? tr("Показать имя", "Show sender")
                                        : tr("Скрыть имя", "Hide sender")},
                              {"B", tr("Отмена", "Cancel")}};
        const Hint kRight[] = {{"↑↓", tr("Чат", "Chat")}};
        emit_hints(primary, secondary, kLeft, 3, kRight, 1);
        return;
    }
    if (profile_open_) {
        const bool muted = dialog_muted(profile_dialog_);
        const Hint kLeft[] = {
            {"A", tr("Позвонить", "Call"), true},
            {"Y", tr("Звук", "Sound")},
            {"B", tr("Назад", "Back")}};
        emit_hints(primary, secondary, kLeft, 3, nullptr, 0);
        return;
    }
    if (chat_menu_open_) {
        const Hint kLeft[] = {{"A", tr("Выполнить", "Run"), true},
                              {"B", tr("Отмена", "Cancel")}};
        const Hint kRight[] = {{"↑↓", tr("Пункт", "Row")}};
        emit_hints(primary, secondary, kLeft, 2, kRight, 1);
        return;
    }
    if (proxy_screen_open_ || (settings_open_ && settings_section_ == 1)) {
        const Hint kLeft[] = {{"A", tr("Изменить", "Change"), true},
                              {"X", tr("Сохранить", "Save"), true},
                              {"B", proxy_screen_open_ ? tr("Ко входу", "To sign-in")
                                                       : tr("К чатам", "To chats")}};
        const Hint kRight[] = {{"< >", tr("Значение", "Value")},
                               {"↑↓", tr("Строка", "Row")},
                               {"L/R", tr("Соседний раздел", "Next section")}};
        emit_hints(primary, secondary, kLeft, 3, kRight,
                   proxy_screen_open_ ? 2u : 3u);
        return;
    }
    if (settings_open_) {
        // About has no rows, so naming A, the arrows and the cursor there
        // would be three captions for three dead buttons.
        if (settings_section_ == kSettingsSectionCount - 1) {
            const Hint kAbout[] = {{"< >", tr("Выбрать код", "Choose a code"),
                                    true},
                                   {"B", tr("К чатам", "To chats")}};
            const Hint kAboutRight[] = {
                {"L/R", tr("Соседний раздел", "Next section")}};
            emit_hints(primary, secondary, kAbout, 2, kAboutRight, 1);
            return;
        }
        const Hint kLeft[] = {{"A", tr("Изменить", "Change"), true},
                                         {"B", tr("К чатам", "To chats")}};
        const Hint kRight[] = {{"L/R", tr("Соседний раздел", "Next section")},
                                          {"< >", tr("Значение", "Value")},
                                          {"↑↓", tr("Строка", "Row")}};
        emit_hints(primary, secondary, kLeft, 2, kRight, 3);
        return;
    }
    if (album_open_) {
        const Hint kLeft[] = {{"A", tr("Отправить", "Send"), true},
                                         {"X", tr("Выбрать несколько", "Select several")},
                                         {"Y", tr("Как файл", "As file")},
                                         {"B", tr("Назад в чат", "Back to chat")}};
        const Hint kRight[] = {{"L/R", tr("Игра", "Game")},
                                          {"ZL/ZR", tr("Вид", "Kind")},
                                          {"-", tr("Подпись", "Caption")}};
        emit_hints(primary, secondary, kLeft, 4, kRight, 3);
        return;
    }

    // Which bindings are live depends on where the focus is, and the mockups
    // insist the answer is always on screen. The panes stop above this bar —
    // see layout() — so nothing is covered by it.
    if (picker_open_) {
        const bool premium =
            picker_tab_ == tg3ds::StickerPickerTab::CustomEmoji;
        const bool listing = picker_listing_packs();
        // A does three different things here — opens a pack, inserts a premium
        // emoji, sends a sticker — so it gets three captions rather than one
        // that is right a third of the time.
        const Hint kPack[] = {{"A", tr("Открыть набор", "Open pack"), true},
                                         {"B", tr("Вернуться к буквам", "Back to letters")}};
        const Hint kPremium[] = {{"A", tr("Вставить в текст", "Insert in text"), true},
                                            {"X", tr("Стереть", "Erase")},
                                            {"B", tr("К наборам", "To packs")}};
        const Hint kSticker[] = {{"A", tr("Отправить стикер", "Send sticker"), true},
                                            {"Y", tr("В избранное", "Favourite")},
                                            {"X", tr("Стереть", "Erase")},
                                            {"B", tr("Вернуться к буквам", "Back to letters")}};
        const Hint kInPack[] = {{"A", tr("Отправить стикер", "Send sticker"), true},
                                           {"Y", tr("В избранное", "Favourite")},
                                           {"X", tr("Стереть", "Erase")},
                                           {"B", tr("К наборам", "To packs")}};
        // The bumpers move between the three sticker sets. Inside the premium
        // tab there is only one list, so claiming they do something there
        // would be a caption for a dead button.
        const Hint kRight[] = {{"L/R", tr("Вкладка", "Tab")},
                                          {"ZL/ZR", tr("Наборы", "Packs")}};
        const Hint kRightPremium[] = {{"L/R", tr("Вкладка", "Tab")}};
        const Hint* right = premium ? kRightPremium : kRight;
        const std::size_t right_count = premium ? 1u : 2u;
        if (listing) {
            emit_hints(primary, secondary, kPack, 2, right, right_count);
        } else if (premium) {
            emit_hints(primary, secondary, kPremium, 3, right, right_count);
        } else if (picker_in_pack_) {
            emit_hints(primary, secondary, kInPack, 4, right, right_count);
        } else {
            emit_hints(primary, secondary, kSticker, 4, right, right_count);
        }
        return;
    }
    if (viewer_open_) {
        const std::size_t viewing = focus_index();
        if (viewing != kNoMessage && media::has_video(model_.messages[viewing])) {
            const Hint kClip[] = {
                {"A",
                 video::paused() ? tr("Продолжить", "Play")
                                 : tr("Пауза", "Pause"),
                 true},
                {"Y", tr("Действия", "Actions"), true},
                {"B", tr("Закрыть", "Close")}};
            const Hint kClipRight[] = {{"L/R", tr("−10 / +10 с", "−10 / +10 s")},
                                       {"< >", tr("Другое медиа", "Other media")}};
            emit_hints(primary, secondary, kClip, 3, kClipRight, 2);
            return;
        }
        const Hint kLeft[] = {{"Y", tr("Действия", "Actions"), true},
                              {"B", tr("Закрыть", "Close")}};
        // "Фото" was true when this viewer only ever held one; it takes clips
        // now, and the arrows step through both.
        const Hint kRight[] = {{"< >", tr("Другое медиа", "Other media")}};
        emit_hints(primary, secondary, kLeft, 2, kRight, 1);
        return;
    }
    if (showing_topics()) {
        const Hint kLeft[] = {{"A", tr("Открыть тему", "Open topic"), true},
                                         {"B", tr("К чатам", "To chats")}};
        const Hint kRight[] = {{"↑↓", tr("Тема", "Topic")},
                                          {"L/R", tr("Разделы", "Sections")}};
        emit_hints(primary, secondary, kLeft, 2, kRight, 2);
        return;
    }
    if (focus_ == Focus::List) {
        // Ordered by what a reader reaches for, because a bar this size is
        // truncated from the end on a narrow screen rather than overlapped.
        const Hint kLeft[] = {{"A", tr("Открыть", "Open"), true},
                                         {"Y", tr("Меню чата", "Chat menu"), true},
                                         {"→", tr("К переписке", "To conversation")},
                                         {"+", tr("Настройки", "Settings")},
                                         {"B", tr("Выйти", "Quit")}};
        const Hint kRight[] = {{"↑↓", tr("Чат", "Chat")},
                                          {"L/R", tr("Разделы", "Sections")},
                                          {"ZL/ZR", tr("Непрочитанное", "Unread")}};
        emit_hints(primary, secondary, kLeft, 5, kRight, 3);
        return;
    }

    // In a conversation. A opens the selected picture only when there is one,
    // so the hint says so only then — a caption for a binding that does
    // nothing is worse than none.
    const Hint kRight[] = {{"↑↓", tr("Сообщение", "Message")},
                                      {"ZL/ZR", tr("Страница", "Page")},
                                      {"←", tr("К чатам", "To chats")}};
    if (actions_open_) {
        const Hint kMenu[] = {{"A", tr("Выполнить", "Run"), true},
                                         {"B", tr("Отмена", "Cancel")}};
        const Hint kMenuRight[] = {{"↑↓", tr("Пункт", "Row")}};
        emit_hints(primary, secondary, kMenu, 2, kMenuRight, 1);
        return;
    }
    // Frame 02's own list, and it no longer depends on what is focused: A
    // writes, Y opens the menu of the focused message, X is the album. A
    // channel accepts none of the three, and says so instead of listing them.
    // Shorter than it was: the microphone and the album now stand on the
    // compose row as controls with their own caps on them, the way the deck
    // draws them, so the bar no longer has to carry the same two bindings in
    // words. What is left is what has nowhere else to be said.
    const Hint kWrite[] = {{"A", tr("Написать", "Write"), true},
                                      {"Y", tr("Действия", "Actions"), true},
                                      {"X", tr("Альбом", "Album")},
                                      {tr("Стик R", "R stick"),
                                       tr("Голосовое", "Voice")},
                                      {"B", tr("К чатам", "To chats")}};
    const Hint kReadOnly[] = {{"Y", tr("Действия с сообщением", "Message actions"), true},
                                         {"B", tr("К списку чатов", "To chat list")}};
    if (voice_open_) {
        const Hint kVoice[] = {{"A", tr("Отправить", "Send"), true},
                               {"B", tr("Отмена", "Cancel")}};
        emit_hints(primary, secondary, kVoice, 2, nullptr, 0);
        return;
    }
    if (transcript_open_) {
        const Hint kText[] = {{"B", tr("Закрыть", "Close")}};
        emit_hints(primary, secondary, kText, 1, nullptr, 0);
        return;
    }
    if (showing_call()) {
        // Frame 04's own row, minus the two controls this console cannot
        // perform, and with the incoming case having its own two answers.
        if (!model_.call.active()) {
            const Hint kDone[] = {{"A/B", tr("Закрыть", "Close"), true}};
            emit_hints(primary, secondary, kDone, 1, nullptr, 0);
            return;
        }
        if (model_.call.phase == tg3ds::calls::CallPhase::Incoming) {
            const Hint kRing[] = {{"A", tr("Ответить", "Answer"), true},
                                  {"B", tr("Отклонить", "Decline")}};
            emit_hints(primary, secondary, kRing, 2, nullptr, 0);
            return;
        }
        const Hint kCall[] = {{"A", tr("Переключить", "Toggle"), true},
                              {"B", tr("Свернуть звонок в чат",
                                       "Put the call away")}};
        const Hint kCallRight[] = {{"< >", tr("Выбор", "Choose")}};
        emit_hints(primary, secondary, kCall, 2, kCallRight, 1);
        return;
    }
    if (model_.can_compose) {
        emit_hints(primary, secondary, kWrite, 5, kRight, 3);
    } else {
        emit_hints(primary, secondary, kReadOnly, 2, kRight, 3);
    }
}

bool Shell::showing_login() const {
    // Deliberately not "account_id == 0": that is also true while a valid
    // session is still being read, and showing the login surface there would
    // flash a QR screen at a user who is already signed in.
    return is_auth_phase(model_.phase) ||
           model_.phase == tg3ds::AppPhase::SessionUnavailable ||
           model_.phase == tg3ds::AppPhase::SessionRevoked;
}

// Before the first sync there are no chats to list and no conversation to
// show — but there is a session loading, which is not the same as no account.
bool Shell::showing_startup() const {
    return !showing_login() && model_.account_id == 0 && model_.dialogs.empty();
}

void Shell::draw_api_setup(float qr_x, float qr_top, float qr_side) const {
    const float w = d::width();
    const float h = d::height();

    if (!setup_qr_encoded_) {
        setup_qr_encoded_ = true;
        std::string error;
        setup_qr_ok_ = tg3ds::ui::encode_qr_payload("https://my.telegram.org/apps",
                                                    setup_qr_, error);
    }

    // The code is smaller than the login one: here it is a convenience beside
    // the instructions, not the thing the screen is for.
    const float side = qr_side * 0.62f;
    const float x = qr_x + (qr_side - side) / 2.0f;
    const float y = qr_top + 8.0f;
    if (setup_qr_ok_) {
        const float quiet = side * 0.06f;
        d::rect(x - quiet, y - quiet, side + quiet * 2.0f, side + quiet * 2.0f,
                t::Color{0xFF, 0xFF, 0xFF, 0xFF});
        const float module = side / static_cast<float>(tg3ds::ui::QrCode::kSize);
        for (int my = 0; my < tg3ds::ui::QrCode::kSize; ++my) {
            for (int mx = 0; mx < tg3ds::ui::QrCode::kSize; ++mx) {
                if (!setup_qr_.dark(mx, my)) continue;
                d::rect(x + static_cast<float>(mx) * module,
                        y + static_cast<float>(my) * module, std::ceil(module),
                        std::ceil(module), t::Color{0x11, 0x11, 0x1B, 0xFF});
            }
        }
    }

    const std::string title =
        tr("Нужен свой ключ Telegram", "You need your own Telegram key");
    d::text((w - d::measure(t::type::kTitle, title)) / 2.0f, y + side + 22.0f,
            t::type::kTitle, t::kText, title);

    // Numbered, because this is the only screen in the client that asks the
    // reader to do something outside the console.
    const char* const kSteps[] = {
        tr("1.  Откройте my.telegram.org  →  API development tools",
           "1.  Open my.telegram.org  →  API development tools"),
        tr("2.  Создайте приложение — название любое",
           "2.  Create an application — any name will do"),
        tr("3.  Впишите api_id и api_hash в файл на карте:",
           "3.  Write api_id and api_hash into this file on the card:"),
    };
    float line_y = y + side + 58.0f;
    for (const char* step : kSteps) {
        d::text((w - d::measure(t::type::kPreview, step)) / 2.0f, line_y,
                t::type::kPreview, t::kSubtext1, step);
        line_y += 26.0f;
    }

    const std::string path = "/switch/ayugram-nx/api.txt";
    d::text((w - d::measure(t::type::kBody, path, d::Face::Mono)) / 2.0f,
            line_y + 4.0f, t::type::kBody, t::kTeal, path, d::Face::Mono);
    line_y += 34.0f;

    const std::string example = "api_id=123456    api_hash=0123…cdef";
    d::text((w - d::measure(t::type::kMeta, example, d::Face::Mono)) / 2.0f,
            line_y, t::type::kMeta, t::kOverlay0, example, d::Face::Mono);
    line_y += 28.0f;

    const std::string restart =
        tr("4.  Перезапустите Sporegram", "4.  Restart Sporegram");
    d::text((w - d::measure(t::type::kPreview, restart)) / 2.0f, line_y,
            t::type::kPreview, t::kSubtext1, restart);

    // Why the client asks this at all. Without it the requirement reads as an
    // arbitrary hurdle rather than as the reason the download is safe to run.
    const std::string why =
        tr("Ключ в скачанном файле достаётся за секунды — поэтому его там нет",
           "A key inside a downloaded binary is extracted in seconds — so there "
           "is none in this one");
    d::text((w - d::measure(t::type::kMeta, why)) / 2.0f, h - 58.0f,
            t::type::kMeta, t::kOverlay0, why);

    const std::string leave =
        tr("Y  —  настроить прокси      + или -  —  выйти из приложения",
           "Y  —  set up a proxy      + or -  —  quit the application");
    d::text((w - d::measure(t::type::kMeta, leave)) / 2.0f, h - 30.0f,
            t::type::kMeta, t::kOverlay0, leave);
}

void Shell::draw_login() const {
    const float w = d::width();
    const float h = d::height();
    d::vgradient(0, 0, w, h, t::kGroundTop, t::kGroundBottom);

    // The wordmark, then the code, then what to do with it — read top to bottom
    // in the order the user needs them.
    const std::string brand = "Sporegram";
    {
        const float mark = 30.0f;
        const float brand_w = d::measure(t::type::kTitle, brand, d::Face::Bold);
        float bx = (w - (mark + 12.0f + brand_w)) / 2.0f;
        const float bcy = h * 0.10f + t::type::kTitle * 0.5f;
        d::ring_circle(bx + mark / 2.0f, bcy, mark / 2.0f, 2.0f, t::kMauve);
        d::text(bx + (mark - d::measure(t::type::kPreview, "S", d::Face::Bold)) /
                         2.0f,
                bcy - t::type::kPreview * 0.66f, t::type::kPreview, t::kMauve,
                "S", d::Face::Bold);
        bx += mark + 12.0f;
        d::text(bx, h * 0.10f, t::type::kTitle, t::kText, brand, d::Face::Bold);
    }

    // The language, on the one screen where it matters most and was
    // unreachable: the settings need an account, and somebody who cannot read
    // this screen cannot get one. Both names are shown in their own language,
    // so neither reader has to recognise a word in the other's.
    {
        const float chip_h = 30.0f;
        const float chip_y = 14.0f;
        float chip_x = w - t::metric::kPadding;
        static const char* const kNames[] = {"Русский", "English"};
        for (int index = 1; index >= 0; --index) {
            const bool chosen =
                (index == 0) == (language() == Lang::Ru);
            const std::string label = kNames[index];
            const float label_w = d::measure(t::type::kPreview, label);
            const float chip_w = label_w + 26.0f;
            chip_x -= chip_w + 8.0f;
            d::rounded(chip_x, chip_y, chip_w, chip_h, 8.0f,
                       chosen ? t::kOutgoing : t::kSurface2);
            d::ring(chip_x, chip_y, chip_w, chip_h, 8.0f, chosen ? 2.0f : 1.0f,
                    chosen ? t::kMauve : t::kSurface1);
            d::text(chip_x + 13.0f,
                    chip_y + chip_h / 2.0f - t::type::kPreview * 0.66f,
                    t::type::kPreview, chosen ? t::kText : t::kSubtext0, label);
            touch_region(chip_x, chip_y, chip_w, chip_h, Touch::Language,
                         static_cast<std::size_t>(index));
        }
        // The bumpers that move between them, in the shape every other button
        // on every other screen wears.
        chip_x -= 10.0f + cap_width("L/R", t::type::kLabel);
        draw_cap(chip_x, chip_y + chip_h / 2.0f, "L/R", false, t::type::kLabel,
                 24.0f);
    }

    // The proxy, top left, opposite the language: the other thing a reader
    // may need before a sign-in can even begin. The button says what is set,
    // so a failing login can be traced to it at a glance.
    {
        const float bh = 34.0f;
        const float by = 12.0f;
        const float bx = t::metric::kPadding;
        const bool on = tg3ds::platform::current_proxy().enabled();
        const std::string label = tr("Прокси", "Proxy");
        const tg3ds::platform::ProxyConfig live = tg3ds::platform::current_proxy();
        const std::string state = on ? tg3ds::platform::proxy_summary(live)
                                     : std::string{tr("без прокси", "no proxy")};
        const float cap = 24.0f;
        const float label_w = d::measure(t::type::kPreview, label, d::Face::Bold);
        const float state_w =
            std::min(d::measure(t::type::kMeta, state), w * 0.30f);
        const float bw = 8.0f + cap + 10.0f + label_w + 12.0f + 10.0f + 12.0f +
                         state_w + 16.0f;
        d::rounded(bx, by, bw, bh, bh / 2.0f, t::kSurface2);
        d::ring(bx, by, bw, bh, bh / 2.0f, 1.5f, on ? t::kGreen : t::kMauve);
        float cx = bx + 8.0f;
        cx += draw_cap(cx, by + bh / 2.0f, "Y", true, t::type::kLabel, cap) +
              10.0f;
        d::text(cx, by + bh / 2.0f - t::type::kPreview * 0.68f, t::type::kPreview,
                t::kText, label, d::Face::Bold);
        cx += label_w + 12.0f;
        d::circle(cx + 4.0f, by + bh / 2.0f, 4.0f, on ? t::kGreen : t::kOverlay0);
        cx += 22.0f;
        d::text(cx, by + bh / 2.0f - t::type::kMeta * 0.66f, t::type::kMeta,
                on ? t::kSubtext1 : t::kSubtext0,
                d::elide(t::type::kMeta, state, state_w));
        touch_region(bx, by, bw, bh, Touch::ProxyOpen);
    }

    const float qr_top = h * 0.20f;
    const float qr_side = std::min(w, h) * 0.46f;
    const float qr_x = (w - qr_side) / 2.0f;

    // No credentials on the card: this build ships without any, and a QR that
    // is never going to arrive is not what a first run should show. The screen
    // becomes the setup instructions instead, with the address as a code so
    // nobody has to type a URL with a gamepad.
    if (!api_configured_) {
        draw_api_setup(qr_x, qr_top, qr_side);
        return;
    }

    tg3ds::ui::QrCode qr;
    std::string error;
    const bool have_qr = model_.phase == tg3ds::AppPhase::AuthQr &&
                         !model_.auth_qr_url.empty() &&
                         tg3ds::ui::encode_login_qr(model_.auth_qr_url, qr, error);

    if (have_qr) {
        // A quiet zone is part of the specification, not decoration: without a
        // light margin many scanners will not find the symbol at all.
        const float quiet = qr_side * 0.06f;
        d::rect(qr_x - quiet, qr_top - quiet, qr_side + quiet * 2.0f,
                qr_side + quiet * 2.0f, t::Color{0xFF, 0xFF, 0xFF, 0xFF});
        const float module = qr_side / static_cast<float>(tg3ds::ui::QrCode::kSize);
        for (int y = 0; y < tg3ds::ui::QrCode::kSize; ++y) {
            for (int x = 0; x < tg3ds::ui::QrCode::kSize; ++x) {
                if (!qr.dark(x, y)) continue;
                // Ceil the module size so neighbouring dark cells meet; a
                // fractional gap between them reads as noise to a scanner.
                d::rect(qr_x + static_cast<float>(x) * module,
                        qr_top + static_cast<float>(y) * module,
                        std::ceil(module), std::ceil(module),
                        t::Color{0x11, 0x11, 0x1B, 0xFF});
            }
        }
    } else if (model_.phase == tg3ds::AppPhase::AuthPassword ||
               model_.phase == tg3ds::AppPhase::AuthPasswordLoading) {
        d::rounded(qr_x, qr_top + qr_side * 0.35f, qr_side, qr_side * 0.3f, 14.0f,
                   t::kSurface0);
        const std::string mask = "••••••••";
        d::text((w - d::measure(t::type::kTitle, mask)) / 2.0f,
                qr_top + qr_side * 0.35f + qr_side * 0.08f, t::type::kTitle,
                t::kOverlay0, mask);
    } else {
        d::rounded(qr_x, qr_top, qr_side, qr_side, 12.0f, t::kMantle);
    }

    const std::string status = auth_status(model_.phase);
    d::text((w - d::measure(t::type::kBody, status)) / 2.0f,
            qr_top + qr_side + 28.0f, t::type::kBody, t::kText, status);

    const std::string hint =
        showing_login()
            ? tr("Telegram → Настройки → Устройства → Подключить устройство",
                 "Telegram → Settings → Devices → Link Desktop Device")
            : tr("Загрузка сессии…  A — войти заново",
                 "Loading the session…  A — sign in again");
    d::text((w - d::measure(t::type::kPreview, hint)) / 2.0f,
            qr_top + qr_side + 56.0f, t::type::kPreview, t::kSubtext0, hint);

    // Three lines along the bottom, each with a band of its own. They were
    // stacked six pixels apart at a thirteen-pixel type size, which put the
    // caption added above straight on top of the controller's own message —
    // the English one that says what the login is waiting for.
    std::string diagnostic = phase_name_impl(model_.phase);
    if (!model_.status.empty()) diagnostic += " · " + model_.status;
    d::text((w - d::measure(t::type::kMeta, diagnostic)) / 2.0f, h - 74.0f,
            t::type::kMeta, t::kOverlay0, diagnostic);

    if (!model_.detail.empty()) {
        // detail carries both progress ("Preparing your chats") and failures,
        // so the phase decides the colour. Red for everything made a perfectly
        // healthy startup read as broken.
        const bool bad = model_.phase == tg3ds::AppPhase::Error ||
                         model_.phase == tg3ds::AppPhase::NetworkUnavailable;
        d::text((w - d::measure(t::type::kMeta, model_.detail)) / 2.0f,
                h - 52.0f, t::type::kMeta, bad ? t::kRed : t::kSubtext0,
                model_.detail);
    }

    // "Ни одного состояния без подписи внизу" — and until now this screen had
    // no way out written on it, or in fact at all.
    std::size_t others = 0;
    for (std::size_t i = 0; i < account_list_.size(); ++i) {
        if (static_cast<int>(i) != account_ && account_list_[i].used) ++others;
    }
    const std::string leave =
        others > 0
            ? tr("Y  —  прокси      ZL/ZR  —  другой аккаунт      + или -  —  выйти",
                 "Y  —  proxy      ZL/ZR  —  another account      + or -  —  quit")
            : tr("Y  —  настроить прокси      + или -  —  выйти из приложения",
                 "Y  —  set up a proxy      + or -  —  quit the application");
    d::text((w - d::measure(t::type::kMeta, leave)) / 2.0f, h - 28.0f,
            t::type::kMeta, t::kOverlay0, leave);
    if (others > 0) {
        // Which slot this screen is signing in to, so the switch above means
        // something: "Слот 2 · Schmeb".
        std::string who = std::string{tr("Слот ", "Slot ")} +
                          std::to_string(account_ + 1);
        if (static_cast<std::size_t>(account_) < account_list_.size() &&
            !account_list_[static_cast<std::size_t>(account_)].name.empty()) {
            who += "  ·  " + account_list_[static_cast<std::size_t>(account_)].name;
        }
        d::text(w - 24.0f - d::measure(t::type::kMeta, who), 62.0f,
                t::type::kMeta, t::kSubtext0, who);
    }
}

void Shell::draw() const {
    // Opens the cache's frame: it releases slots that went unseen, revives
    // failed ones on an epoch bump, and resets everything when the account
    // changes. Must run before the first draw_avatar_photo of the frame.
    tg3ds::ui::begin_avatar_frame(model_.account_id, model_.avatar_cache_prefix,
                                  model_.avatar_epoch);
    // The same contract for pictures, and the same reason: it must run before
    // the first draw_photo, and exactly once per frame.
    media::begin_frame();
    // Rebuilt every frame alongside everything else drawing derives: a region
    // from a screen that is no longer up must never be tappable.
    touch_regions_.clear();
    // The album's thumbnails keep their own slots and their own one-per-frame
    // budget, for the same reason the conversation's do.
    album::begin_frame();

    if (locked_ || passcode_stage_ != 0) {
        draw_passcode();
        if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
        draw_exit_confirm();
    }
        return;
    }
    if (proxy_screen_open_) {
        draw_proxy_screen();
        draw_notice();
        draw_footer();
        if (help_open_) draw_help();
        if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
            draw_exit_confirm();
        }
        return;
    }
    if (showing_login() || showing_startup()) {
        draw_login();
        draw_notice();
        // Drawn here as well as at the end of draw(): this branch returns
        // first, so without it the exit question was asked and never shown —
        // the buttons worked and looked dead.
        if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
        draw_exit_confirm();
    }
        return;
    }
    if (link_open_) {
        draw_link();
        draw_notice();
        draw_footer();
        if (help_open_) draw_help();
        return;
    }
    if (forward_open_) {
        draw_forward();
        draw_notice();
        draw_footer();
        if (help_open_) draw_help();
        if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
        draw_exit_confirm();
    }
        return;
    }
    if (profile_open_) {
        draw_profile();
        draw_notice();
        draw_footer();
        if (help_open_) draw_help();
        if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
        draw_exit_confirm();
    }
        return;
    }
    if (settings_open_) {
        draw_settings();
        draw_notice();
        draw_footer();
        if (help_open_) draw_help();
        if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
        draw_exit_confirm();
    }
        return;
    }
    if (album_open_) {
        draw_album();
        draw_notice();
        draw_footer();
        if (help_open_) draw_help();
        return;
    }
    const float w = d::width();
    const float list_w = std::round(w * t::metric::kListPaneFraction);
    draw_chat_list(0.0f, list_w);
    if (showing_topics()) {
        draw_topic_list(list_w, w - list_w);
    } else {
        draw_conversation(list_w, w - list_w);
    }
    if (chat_menu_open_) draw_chat_menu();
    // The keyboard's keys and the emoji grid are the composer's geometry, so
    // it hands them over as it draws rather than having them guessed at here.
    composer_.set_hit_sink(
        [this](float kx, float ky, float kw, float kh, std::size_t index) {
            touch_region(kx, ky, kw, kh, Touch::Key, index);
        },
        [this](float cx, float cy, float cw, float ch, std::size_t index) {
            touch_region(cx, cy, cw, ch, Touch::EmojiCell, index);
        });
    composer_.draw();
    draw_notice();
    draw_footer();
    // Over the panes rather than instead of them: draw_conversation is what
    // reports which messages are on screen, and the controller stops fetching
    // thumbnails the moment that report goes quiet.
    if (viewer_open_) draw_photo_viewer();
    // After the viewer, not before it: the menu can be opened over an open
    // picture, and drawn first it would have been covered by the very thing it
    // is a menu for.
    if (actions_open_) draw_actions_menu();
    if (picker_open_) draw_sticker_picker();
    if (reaction_pick_) draw_reaction_picker();
    if (voice_open_) draw_voice();
    if (transcript_open_) draw_transcript();
    if (showing_call()) draw_call();
    if (help_open_) draw_help();
    // Last of all: it is a question about everything underneath it.
    if (exit_confirm_ || logout_confirm_ || delete_chat_confirm_) {
        draw_exit_confirm();
    }
}

}  // namespace sporegram::ui
