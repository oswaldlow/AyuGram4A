// Sporegram — the Switch interface shell.
//
// Two panes: the chat list on the left, the open conversation on the right,
// both live at once. That is the arrangement a 16:9 screen wants, and it is why
// this is a new interface rather than a reshaped 3DS one — there a single view
// owned both panels, and the list and the conversation were never on screen
// together.
//
// The shell talks to the application through the contract AppController already
// exposes: it reads AppModel and emits UiAction. Nothing below the interface
// changed for this, which is the whole reason a new interface was affordable.

#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <functional>
#include <string>
#include <vector>

#include "tg3ds/model.hpp"
#include "tg3ds/platform/proxy.hpp"
#include "tg3ds/ui/event.hpp"
#include "composer.hpp"
#include "strings.hpp"
#include "theme.hpp"
#include "tg3ds/ui/preferences.hpp"
#include "tg3ds/ui/qr_code.hpp"
#include "tg3ds/ui/rich_text.hpp"

namespace sporegram::ui {

// The phase by name, for the log. Shared with the shell's own diagnostic line.
const char* phase_label(tg3ds::AppPhase phase);

class Shell {
   public:
    explicit Shell(const tg3ds::AppModel& model);

    // `down` and `held` are libnx button masks; the shell does not know about
    // the touchscreen yet, and docked there is none.
    void handle_input(std::uint64_t down, std::uint64_t held);

    // The touchscreen, in design units. `pressed` and `released` are edges,
    // not levels. Handheld only — docked there is no panel, and the entry
    // point simply never calls this.
    //
    // Touch does not get its own layout: drawing registers the rectangles it
    // has already computed, and a tap looks up what it landed on. Two copies
    // of the same geometry would drift apart the first time either changed.
    void handle_touch(float x, float y, bool pressed, bool released);
    void pump();

    // Called from another thread while a system applet holds the foreground, so
    // the connection keeps being serviced. The shell has the model but not the
    // controller, so the entry point supplies this.
    void set_keep_alive(std::function<void()> keep_alive) {
        keep_alive_ = std::move(keep_alive);
    }

    // Tells the controller a system applet owns the screen, so it keeps the
    // session marked online while HID is dead underneath the keyboard.
    void set_native_input_sink(std::function<void(bool)> sink) {
        native_input_ = std::move(sink);
    }

    // Drawing is the one place a fault leaves nothing behind: it runs inside a
    // frame, takes the process with it, and the last thing on the card is the
    // stage before. This hands the stages out so they can be recorded.
    void set_trace(std::function<void(const std::string&)> trace) {
        trace_ = std::move(trace);
    }
    bool take_action(tg3ds::ui::UiAction& action);

    // Must be called after every dispatch, with whether the controller accepted
    // it — `model.durable_submission_serial` changing is the only signal there
    // is. Skipping it either double-sends or latches the composer shut forever.
    void complete_action(const tg3ds::ui::UiAction& action, bool accepted);
    void draw() const;
    bool should_exit() const { return exit_requested_; }
    // True when the shell ended the frame loop to rebuild the controller on
    // the same account — after the proxy changed during sign-in, when there
    // is no live session for a plain Reconnect to act on.
    bool restart_requested() const { return restart_requested_; }

    // Which account this run is for, and how many slots there are. The entry
    // point owns the directories and the switching; the shell only names them
    // and asks.
    void set_account(int account, int slots) {
        account_ = account;
        account_slots_ = slots;
    }

    // What is in each slot. Only the entry point knows: a slot is a directory,
    // and this run opens exactly one of them — so the name of whoever is signed
    // in elsewhere has to be handed over rather than looked up.
    struct AccountSlot {
        // Empty until that account has run at least once since the name
        // started being recorded. `used` is the harder fact: a session file
        // exists, so the slot is taken even when the name is not known yet.
        std::string name;
        bool used = false;
    };
    void set_account_slots(std::vector<AccountSlot> slots) {
        account_list_ = std::move(slots);
    }
    // The active slot's name, once the model has one. Called while running,
    // because the name arrives after the connection does.
    void note_account_name(int slot, std::string name) {
        if (slot < 0 || static_cast<std::size_t>(slot) >= account_list_.size()) {
            return;
        }
        AccountSlot& entry = account_list_[static_cast<std::size_t>(slot)];
        // A name is proof the slot is taken; clearing the name is not proof
        // of the opposite — the caller says so separately, because only it
        // knows whether the session went with it.
        if (!name.empty()) entry.used = true;
        entry.name = std::move(name);
    }
    // Removes another slot's session and name from the card. The entry point
    // owns the directories, so it supplies this.
    void set_forget_slot(std::function<void(int)> forget) {
        forget_slot_ = std::move(forget);
    }
    // -1 unless a different account has been asked for.
    int requested_account() const { return requested_account_; }

    // Whether `session.tgs` is encrypted on the card, and the reason when it
    // is not. The entry point derives the key, so only it knows.
    void set_session_protection(bool encrypted, std::string reason) {
        session_encrypted_ = encrypted;
        session_key_note_ = std::move(reason);
    }

    // Whether this installation has usable Telegram application credentials.
    // A released build ships without any, so the very first screen a new user
    // sees has to be the one that explains where to get them — not a QR code
    // that will never arrive. Only the entry point reads `api.txt`, so only it
    // knows.
    void set_api_configured(bool configured) { api_configured_ = configured; }

    // One row of a settings section. Public only because the section tables
    // are file-scope constants in shell.cpp — they describe the screen, not
    // the shell's state.
    struct SettingsRow {
        // Both languages, resolved when the row is drawn rather than when the
        // table is built. These tables live at namespace scope, so a `tr()`
        // inside them ran once during static initialisation — before any
        // preference had been read — and froze the whole settings screen in
        // Russian no matter what was later chosen.
        const char* label_ru;
        const char* label_en;
        const char* caption_ru;
        const char* caption_en;
        // How it changes: a switch, a choice cycled with left/right, or an
        // action taken with A.
        enum class Kind { Toggle, Choice, Action } kind;

        const char* label() const { return tr(label_ru, label_en); }
        const char* caption() const { return tr(caption_ru, caption_en); }
    };

   private:
    enum class Focus { List, Conversation };

    // What a rectangle on screen stands for. Registered while drawing, read
    // when a finger lifts.
    enum class Touch {
        None,
        Dialog,       // index: the dialog
        Topic,        // index: the topic row on screen
        Message,      // index: into model_.messages
        Compose,      // open the keyboard
        Album,        // the attachment button
        Key,          // index: row * 16 + column of the drawn keyboard
        EmojiCell,    // index: into the composer's visible grid
        PickerCell,   // index: into the picker's current list
        PickerPack,   // index: into the pack list
        PickerSet,    // index: 0 recent, 1 favourites, 2 packs
        PanelTab,     // index: 0 letters, 1 emoji, 2 stickers, 3 premium
        SettingsSection,
        SettingsRow,
        AboutCode,    // index: which of the About page's three codes to show
        AlbumCell,
        AlbumGame,
        ActionRow,    // index: into the open action menu
        BotButton,    // index: message * 64 + flat button index
        ExitYes,
        ExitNo,
        MuteToggle,
        ChatMenuRow,
        Section,      // index: the chat-list section chip
        ForwardTarget,
        ForwardAnon,
        CallControl,  // index: into the call screen's control row
        CallStart,    // the telephone in the conversation's header
        // Screens that had no touch at all until the controls pass: every one
        // of them could only be left with a button, which on a machine with a
        // touchscreen reads as the screen being stuck.
        Reaction,     // index: into the reaction strip
        VoiceStart,   // the microphone on the compose row
        VoiceSend,
        VoiceCancel,
        Dismiss,      // the transcript, the link: one way out
        ViewerPlay,
        ViewerPrev,
        ViewerNext,
        Language,     // the login screen's Русский / English
        LoginAction,  // start, refresh the code, enter the password
        OpenSettings, // the "+" pill in the chat list's header
        HelpOpen,     // the footer's "− Все кнопки"
        HelpClose,    // anywhere on the button overlay
        ProxyRow,     // index: a row of the proxy editor
        ProxyOpen,    // the login screen's "Y Прокси" button
        ProxyBack,    // the standalone proxy editor's back cap
    };
    struct TouchRegion {
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        Touch target = Touch::None;
        std::size_t index = 0;
    };
    void touch_region(float x, float y, float w, float h, Touch target,
                      std::size_t index = 0) const;
    // The last region registered that contains the point — last wins, so a
    // control drawn over a pane beats the pane underneath it.
    const TouchRegion* touch_hit(float x, float y) const;
    void touch_activate(const TouchRegion& region);
    mutable std::vector<TouchRegion> touch_regions_;
    // Where the finger went down, so a drag can be told from a tap, and how
    // far it has moved since the last frame, which is the scroll.
    float touch_start_x_ = 0.0f;
    float touch_start_y_ = 0.0f;
    float touch_last_y_ = 0.0f;
    bool touch_dragged_ = false;
    // Leftover drag distance that has not yet amounted to a whole list row.
    float touch_carry_ = 0.0f;

    // Login owns the whole screen: there is nothing to put beside it, and a
    // QR code that has to be read by a phone camera wants the room.
    bool showing_login() const;
    bool showing_startup() const;
    void draw_login() const;

    // The chat column's own header: who is signed in, the connection state,
    // and under it the section tabs with their L and R key caps. There is no
    // bar across the whole screen any more — the panes start at the top.
    void draw_list_header(float x, float w) const;
    // The console's clock and battery, small, flushed right against `right`.
    // Answers the x it ended at on the left.
    static float draw_status_corner(float right, float cy);
    void cycle_section(int delta);
    // The strip is the four sections, then the archive, then the account's own
    // folders; this is the position of whichever is showing, and the way to any
    // of them.
    std::size_t section_position() const;
    void go_to_section(std::size_t position);
    std::size_t strip_length() const;

    // ── The account's chat folders ─────────────────────────────────────────
    //
    // `messages.getDialogFilters` gives the folders and what each one holds;
    // the *filtering* is this object's, because the application layer has no
    // notion of a folder beyond the archive. Which chat is in which folder is
    // therefore decided here, from what a dialog row actually says about
    // itself.
    static constexpr std::size_t kNoFolder = static_cast<std::size_t>(-1);
    std::size_t folder_ = kNoFolder;
    std::uint64_t folders_asked_ms_ = 0;
    bool dialog_in_folder(const tg3ds::Dialog& dialog) const;
    // A row the list does not draw and the cursor steps over: the archive's own
    // row, and anything the open folder leaves out.
    bool dialog_hidden(const tg3ds::Dialog& dialog) const;

    // A voice message, an audio file and a call are rows with a shape, not
    // sentences. The height is shared by the measuring pass and the drawing
    // pass, which is the rule a bubble lives or dies by.
    // ── Albums ─────────────────────────────────────────────────────────────
    //
    // Telegram groups the parts of an album under one `grouped_id`. They are
    // separate messages on the wire, and this client drew them as separate
    // bubbles because the field was not parsed at all. The **first** part of a
    // run carries the whole album: it measures and draws the grid, and every
    // other part measures and draws nothing.
    std::size_t album_anchor(std::size_t index) const;
    std::size_t album_parts(std::size_t anchor) const;
    static constexpr std::size_t kMaxAlbumParts = 10;
    float album_height(std::size_t anchor, float inner_w) const;

    static bool is_voice_row(const tg3ds::Message& message);
    static bool is_call_row(const tg3ds::Message& message);
    static float voice_row_height();
    void draw_voice_row(const tg3ds::Message& message, float x, float y,
                        float w) const;
    void draw_call_row(const tg3ds::Message& message, float x, float y,
                       float w) const;

    // The mark a pinned chat wears, in the list and in the forward picker.
    static void draw_pin_mark(float x, float cy, sporegram::theme::Color colour);
    // What a hidden picture shows in its place.
    static void draw_spoiler_cover(float x, float y, float w, float h,
                                   std::int64_t seed);
    void draw_chat_list(float x, float w) const;
    void draw_conversation(float x, float w) const;
    // A forum supergroup has no single history: opening it lands on a list of
    // topics, and only opening one of those gives a conversation. Without this
    // the pane sat on "pick a chat" while the topics were already loaded, which
    // read as a group that would not open.
    void draw_topic_list(float x, float w) const;
    // One key cap and what it does. The mockups treat this as a contract: the
    // same button means the same thing on every screen, and every screen says
    // so along the bottom.
    struct Hint {
        const char* key;
        const char* caption;
        // True for the binding that does this screen's work — writing a
        // message, opening a chat, answering a call. Those caps are drawn in
        // the accent and the rest in grey, which is what lets a reader find the
        // button without reading every caption in the bar.
        bool accent = false;
    };
    // Every binding of the screen in front of the reader, in two groups: the
    // ones that do this screen's work (`primary`, drawn first) and the ones
    // that navigate. The footer shows the first few primaries; the "Кнопки"
    // overlay behind minus shows them all. One list per context, so the two
    // can never disagree.
    void footer_hints(std::vector<Hint>& primary,
                      std::vector<Hint>& secondary) const;
    static void emit_hints(std::vector<Hint>& primary,
                           std::vector<Hint>& secondary, const Hint* left,
                           std::size_t left_count, const Hint* right,
                           std::size_t right_count);
    // Whether minus is free to open the overlay on this screen. The composer
    // gives it to a new line, the album to the caption and the login screen to
    // quitting, so those keep the full bar instead.
    bool help_available() const;
    void draw_help() const;
    bool help_open_ = false;
    // The message menu's own input, shared by the conversation and the media
    // viewer. True when it consumed the press.
    bool actions_menu_input(std::uint64_t down);
    void draw_notice() const;
    void draw_exit_confirm() const;

    // A website or a mini-app, as a QR code.
    //
    // This console has no browser, and a mini-app needs one — hosting a web
    // view is a project of its own, not a feature. What it *can* do is hand
    // the address to the phone in the user's other hand, which is how the
    // login already works. The QR encoder says so itself: login and message
    // links share the same implementation, and it rejects a too-long address
    // honestly rather than truncating it into something that scans to nowhere.
    void draw_link() const;
    bool link_input(std::uint64_t down);
    void link_open(std::string url, std::string title);

    // Who this chat is: `LoadPeerProfile` fills `model_.peer_profile` with the
    // title, username, about, member counts and the rest. A screen of its own
    // rather than a panel, because a channel with a description and an admin
    // count has more to say than fits beside a conversation.
    void draw_profile() const;
    bool profile_input(std::uint64_t down);
    void profile_open(std::size_t dialog_index);

    // Chat-level actions, frame 01's "Y — Прочитать · Закрепить · Архив". Only
    // the two this client can honour: who the chat is, and whether it makes a
    // sound. Reading, pinning and archiving have no action in the application
    // layer.
    // Forwarding needs a destination, so it is a screen: the chat list again,
    // with the message being sent shown above it and a switch for Telegram's
    // "Hide sender name".
    void draw_forward() const;
    bool forward_input(std::uint64_t down);
    // Destination rows in the order they are drawn: pinned chats first, the
    // archive's own row not at all. Values are dialog indexes.
    std::vector<std::size_t> forward_order() const;
    void forward_open();
    void forward_send();

    void draw_chat_menu() const;
    bool chat_menu_input(std::uint64_t down);
    // Info, sound, pin. Both the drawing and the cursor read this, so they
    // cannot disagree about how many rows there are.
    // Info, sound, pin, delete — plus, for a chat with a person, a call at the
    // top. A call could be started from the telephone in the conversation's
    // header and from the profile screen, and neither is a button press from
    // the list: "фиг ты поймёшь куда нажимать" was exactly right about it.
    static constexpr std::size_t kChatMenuRows = 4;
    bool chat_menu_has_call() const;
    std::size_t chat_menu_count() const;
    // Deleting a conversation cannot be undone, so it is asked about — the
    // same shape the exit and the logout questions use.
    bool delete_chat_confirm_ = false;
    std::int64_t delete_chat_id_ = 0;
    bool delete_chat_both_ = false;
    void pin_dialog(std::size_t dialog_index);

    // Muting is **local**. There is no notification action in the application
    // layer and no Telegram-side setting this client can write, so this
    // silences the sound *this console* makes and nothing else — it does not
    // reach the account or any other device. Said plainly on the screen,
    // because a mute that the user believes is account-wide is worse than none.
    bool dialog_muted(std::int64_t dialog_id) const;
    void toggle_mute(std::int64_t dialog_id);
    void load_muted();
    void save_muted();

    // Frame 08's "Код-пароль при выходе из сна — четыре кнопки в любом
    // порядке вместо цифр". A console has no number pad and `swkbd` would put
    // the password on screen in a system overlay; a sequence of face and
    // shoulder buttons is what this machine actually has.
    void draw_passcode() const;
    bool passcode_input(std::uint64_t down);
    void passcode_store();
    bool passcode_matches(const std::vector<std::uint8_t>& entered) const;
    // Which of the eight buttons this press is, or -1.
    static int passcode_button(std::uint64_t down);
    void draw_footer() const;
    void draw_hint_bar(const Hint* left, std::size_t left_count,
                       const Hint* right, std::size_t right_count) const;

    // Standing on the topic list rather than in a conversation.
    bool showing_topics() const {
        return model_.forum_open && !model_.chat_open;
    }

    // The sticker picker. A grid of the stickers' own emoji rather than of the
    // stickers themselves, because the application layer resolves picker
    // documents **one at a time** through PreviewSticker — there is no bulk
    // thumbnail fetch, so a grid of pictures would be a grid of holes. The
    // selection is previewed large, which is the one the layer will fetch.
    void draw_sticker_picker() const;
    void move_picker_cursor(int delta);
    void set_picker_tab(tg3ds::StickerPickerTab tab);
    // The list the current tab is showing, and its length.
    const std::vector<tg3ds::MessageMedia>& picker_stickers() const;
    // Both tabs that browse packs — stickers and premium emoji — show a list
    // of packs first and the documents of one second. These two answer which
    // list is in front of the cursor, so the navigation does not have to
    // re-derive it at every call site.
    bool picker_listing_packs() const;
    // Columns in the sticker grid, derived from the width the grid is
    // actually drawn at so navigation and drawing cannot disagree.
    std::size_t picker_columns() const;
    const std::vector<tg3ds::StickerPack>& picker_packs() const;

    // The console's album, frame 03c: the screenshots and clips this machine
    // took, grouped by the game that made them, as a source of things to send.
    // Full screen — it has three columns of its own.
    void draw_album() const;
    bool album_input(std::uint64_t down);
    void album_open();
    void album_send();
    void album_send_next();
    // How many cells across the album grid is drawn at, from the width it
    // actually gets, so navigation and drawing cannot disagree.
    std::size_t album_columns() const;
    // The shots the game filter and the kind tabs leave visible.
    std::vector<std::size_t> album_visible() const;

    // Settings, frames 06-13: two columns, the sections on the left and the
    // rows of one on the right, changed in place with A rather than through a
    // nested screen. Only the rows something actually implements are here —
    // privacy, sessions and chat folders have no application layer behind them
    // at all, and a switch that does nothing is worse than a missing one.
    void draw_settings() const;
    bool settings_input(std::uint64_t down);
    void settings_open();
    void settings_apply_retention();
    // The rows of the open section. Built in one place so input and drawing
    // cannot disagree about what row 3 is.
    // The About page. Its three symbols never change, so they are encoded the
    // first time the page is drawn and kept — a QR is Reed–Solomon over the
    // payload, and three of them per frame for a page that is static would be
    // the most expensive thing in the interface.
    // The first screen of a release build that has no credentials on the card.
    void draw_api_setup(float qr_x, float qr_top, float qr_side) const;
    void draw_about(float x, float y, float w, float h) const;
    // Which of the three is shown large. A page with three small codes on it
    // had no room for any of them; one at a time, chosen with the arrows.
    std::size_t about_cursor_ = 0;
    mutable bool about_encoded_ = false;
    mutable tg3ds::ui::QrCode about_qr_[3];
    mutable bool about_qr_ok_[3] = {false, false, false};

    std::size_t settings_rows(const SettingsRow*& rows) const;
    std::string settings_value(std::size_t row) const;
    void settings_activate(std::size_t row, int delta);

    // Full screen, over the panes rather than instead of them: the conversation
    // is still drawn underneath so it keeps reporting what is on screen for the
    // media viewport.
    void draw_photo_viewer() const;
    // Opens the player on a message's own file, once it is on the card. The
    // download is the same one a photograph uses; only what happens to the
    // finished file differs.
    void video_start(std::size_t message_index);
    // The message the player was last asked to open, so a refusal is not
    // retried sixty times a second while the viewer stays on it.
    std::int64_t video_started_ = 0;

    void move_cursor(int delta);
    // Focus inside the conversation. The mockups move it over messages, not
    // over pictures: the same focus that opens a photograph is the one Y acts
    // on, so it cannot be a photo-only cursor.
    void move_focus(int delta);
    // "Прыжок к следующему непрочитанному", frame 01's bumpers. Wraps, and
    // falls back to a plain step when nothing is unread — a button that does
    // nothing at all reads as broken.
    void jump_unread(int delta);
    bool message_has_spoiler(std::size_t index) const;
    void queue(tg3ds::ui::UiActionType type);

    // Where the selected picture is in `model_.messages` right now. Resolved
    // from its id on every use rather than stored: the vector shifts under us
    // whenever a page of older history arrives at the front.
    static constexpr std::size_t kNoMessage = static_cast<std::size_t>(-1);
    std::size_t focus_index() const;

    // The conversation pane's geometry, derived once so measurement and drawing
    // cannot disagree about it. They have to agree exactly: scrolling to a
    // message is arithmetic over bubble heights, and a formula that differs by
    // a pixel per bubble lands somewhere else entirely.
    struct Layout {
        float pane_x;
        float pane_w;
        float inner_w;
        float line_h;
        float body_top;
        float body_bottom;
        // A group is the only place a sender's name belongs: in a private chat
        // it is the chat's own title, and it changes the bubble's height, so
        // measurement has to know it too.
        bool group;
    };
    Layout layout() const;
    float bubble_height(std::size_t index, const Layout& l) const;
    // A dated chip stands above the first message of each day. Its height is
    // part of the bubble's box, so measurement and drawing cannot disagree —
    // every caller already goes through bubble_height.
    bool starts_day(std::size_t index) const;
    float separator_height(std::size_t index) const;
    bool shows_author(std::size_t index, const Layout& l) const;

    // The message's text laid out into styled runs. This replaces plain
    // wrapping and is what brings bold, italic, monospace, links, quotes,
    // spoilers **and premium emoji** at once: a custom emoji is a run with a
    // document id, given a fixed inline box so the wrap does not reflow when
    // its picture arrives late. Cached per message with a byte budget, so
    // measuring and drawing the same frame costs one layout, not two.
    const std::vector<tg3ds::ui::RichTextLine>& rich_lines(
        std::size_t index, const Layout& l) const;

    // Puts that message inside the visible band with the least movement that
    // will do it. Exact, not iterative: the earlier version stepped toward the
    // target a bubble per frame and was bounded by how far the draw loop had
    // laid the history out, so a picture further up than the pane was never
    // reached at all.
    void scroll_to_message(std::size_t index);

    const tg3ds::AppModel& model_;
    std::deque<tg3ds::ui::UiAction> pending_;

    Focus focus_ = Focus::List;
    std::size_t cursor_ = 0;
    // Index of the first row drawn. Kept rather than derived so the list does
    // not jump when the model's dialog count changes under the cursor.
    std::size_t list_top_ = 0;
    // The same, for the topic list. Mutable because the topic cursor lives in
    // the model and only drawing knows how many rows fit beside it.
    mutable std::size_t topic_top_ = 0;
    // Mutable because drawing is the only place that knows how tall the
    // content actually is, and therefore the only place that can hold the
    // scroll inside it honestly.
    mutable float conversation_scroll_ = 0.0f;
    // Set while drawing, read in pump(): drawing is the only place that knows
    // where the oldest loaded message ended up, because it is the only place
    // that measures the bubbles.
    mutable bool reached_history_top_ = false;
    // How far up the content actually goes, so scrolling cannot run off into
    // empty space above the first message.
    mutable float conversation_extent_ = 0.0f;

    // The picture the user has picked out, by message id. Zero is no selection;
    // local outbox messages are never selected, because they have no server id
    // to resolve them by and nothing to download.
    std::int64_t focus_id_ = 0;
    bool viewer_open_ = false;

    // The action list the mockups put behind Y. Which entries exist depends on
    // the message: the application layer edits and deletes only our own
    // messages, and reactions are gated on the chat allowing them.
    // Frame 02's Y menu. Opening a photograph and uncovering a spoiler are
    // here rather than on A, because A means one thing in a conversation —
    // "Сообщение — нажмите A" — and Y means "the context menu of whatever has
    // focus". Two buttons, two meanings, on every screen.
    enum class ActionKind { OpenPhoto, Play, Transcribe, Reveal, Reply, React,
                            Edit, Delete, Forward, Retry, Drop, Link,
                            BotButton,
                            // AyuGram NX: the saved earlier texts of a message.
                            EditHistory };
    // One entry of the Y menu. A bot button is an action of the focused
    // message like any other, so it belongs here rather than in a focus mode
    // of its own — and `index` is what tells one button from another.
    struct MenuItem {
        ActionKind kind = ActionKind::Reply;
        std::size_t index = 0;
    };
    // Six fixed entries plus the inline keyboard. Telegram allows a hundred
    // buttons; a menu that long is unusable on a pad, so the rest are reachable
    // by touch on the bubble.
    static constexpr std::size_t kMaxActions = 18;
    // The words for one row, written against the enum rather than its ordinal.
    static const char* action_label(ActionKind kind);
    std::size_t available_actions(MenuItem* out) const;
    void draw_actions_menu() const;
    // `on_message` names the message to act on; without it the action goes to
    // whatever the focus is on. A tap has to name it: the finger knows which
    // bubble it landed on, and the focus may be somewhere else entirely.
    void perform_action(MenuItem item, std::size_t on_message = kNoMessage);

    // The inline keyboard under a bubble. Its height is part of the bubble's
    // box, like the reactions and the stamp, so measurement and drawing agree.
    float bot_rows_height(const tg3ds::Message& message) const;
    // Every button of a message, flattened in the order the controller counts
    // them — `choices[0]` is an index into this, across all rows.
    static std::vector<const tg3ds::BotButton*> flat_bot_buttons(
        const tg3ds::Message& message);

    // The links and @names a message carries, in the order they appear.
    // Telegram counts entity offsets in UTF-16 and the text is UTF-8, so the
    // slice has to walk both — getting that wrong quotes the wrong half of a
    // sentence.
    struct MessageLink {
        std::string label;   // what is shown in the menu
        std::string target;  // a URL, or "@name"
        std::int64_t user_id = 0;
    };
    static std::vector<MessageLink> message_links(const tg3ds::Message& message);
    // Opens what a link points at: a chat already in the list when it names
    // one, a `contacts.resolveUsername` when it names someone this account has
    // never written to, and the QR screen for an ordinary address.
    void follow_link(const MessageLink& link);
    // Puts the conversation for this dialog id on screen, or answers false
    // because no row carries it.
    bool open_dialog_by_id(std::int64_t dialog_id);
    // The half of the lookup that cannot happen at the press: the reply, and
    // the row it names once the model has been rebuilt around it.
    void resolve_pump();
    std::string resolve_waiting_;
    std::uint64_t resolve_serial_ = 0;
    std::uint64_t resolve_until_ms_ = 0;
    std::int64_t resolve_open_id_ = 0;
    std::uint64_t resolve_open_until_ms_ = 0;
    bool actions_open_ = false;
    std::size_t action_cursor_ = 0;
    // A scroll position computed away from drawing, applied on the next frame.
    // Drawing is what owns `conversation_scroll_`, so a jump is handed to it
    // rather than written behind its back.
    mutable bool scroll_pending_ = false;
    float scroll_target_ = 0.0f;
    // Ids of the messages that were on screen, gathered while drawing. The
    // controller fetches thumbnails for exactly what this names and falls back
    // to the newest twelve when told nothing, which is the wrong twelve the
    // moment anyone scrolls.
    mutable std::vector<std::int64_t> visible_;
    // Which conversation the list above belongs to. Without it, the frame right
    // after a chat is opened publishes the previous chat's ids under the new
    // chat's id, and the controller prefetches nothing at all.
    mutable std::int64_t visible_dialog_ = 0;
    // The newest incoming message already reported as read, so the report goes
    // out when it advances rather than on every frame.
    std::int64_t read_reported_ = 0;
    std::int64_t read_reported_dialog_ = 0;
    std::vector<std::int64_t> published_visible_;
    // The picture a download has already been asked for, so the request is made
    // once rather than on every frame the viewer is open.
    std::int64_t download_requested_ = 0;

    bool picker_open_ = false;
    tg3ds::StickerPickerTab picker_tab_ = tg3ds::StickerPickerTab::Recent;
    std::size_t picker_cursor_ = 0;
    // The Packs tab is two levels: a list of packs, then the stickers in one.
    bool picker_in_pack_ = false;
    std::size_t picker_pack_cursor_ = 0;
    // Asked for once per tab per picker session: each is a network round trip,
    // and the model keeps the answer.
    bool picker_asked_recent_ = false;
    bool picker_asked_favorites_ = false;
    bool picker_asked_packs_ = false;
    bool picker_asked_emoji_ = false;
    // The document a preview has been requested for, so the request follows the
    // cursor rather than repeating every frame.
    std::int64_t picker_previewed_ = 0;
    // Every document asked for, with when. A single "last asked" slot stopped
    // the grid dead at the first document whose fetch failed; asking each one
    // exactly **once** then went too far the other way — the controller takes
    // one request at a time and drops the rest, so a chance missed was a
    // picture lost for good. Each is asked again after a pause until it has a
    // picture, which converges without ever spinning.
    std::vector<std::pair<std::int64_t, std::uint64_t>> picker_asked_previews_;
    // Ids of the picker cells on screen, gathered while drawing. The preview
    // request walks these so the grid fills in, rather than fetching only
    // whatever the cursor happens to be on.
    std::vector<std::int64_t> picker_visible_;

    // The static sticker a file request is outstanding for, and the messages
    // already asked about. One at a time: `DownloadMedia` is an explicit
    // request and preempts the controller's own media scan.
    std::int64_t sticker_download_ = 0;
    std::vector<std::int64_t> sticker_asked_;

    // ── Proxy ──────────────────────────────────────────────────────────────
    //
    // A draft edited in place, applied only by the save row: the transport
    // keeps the route it was opened with, so half-typed settings must never
    // reach set_proxy. The same editor is a settings section and, before
    // there is an account, a screen of its own reached from the login.
    enum class ProxyRowId { Enabled, Type, Host, Port, Username, Password,
                            Secret, PasteLink, LoadFile, Save };
    std::size_t proxy_rows(ProxyRowId* out) const;
    std::string proxy_row_label(ProxyRowId id) const;
    std::string proxy_row_caption(ProxyRowId id) const;
    std::string proxy_row_value(ProxyRowId id) const;
    SettingsRow::Kind proxy_row_kind(ProxyRowId id) const;
    void proxy_activate(std::size_t row, int delta);
    void proxy_load_draft();
    void proxy_save();
    bool proxy_input(std::uint64_t down);
    // The status card and the rows, inside the rectangle given; shared by the
    // settings section and the standalone screen.
    void draw_proxy_panel(float x, float y, float w, float h) const;
    void draw_proxy_screen() const;
    // One settings-style row: label, caption under it, value on the right.
    void draw_row_card(float x, float y, float w, float h,
                       const std::string& label, const std::string& caption,
                       const std::string& value, SettingsRow::Kind kind,
                       bool focused) const;
    std::string proxy_status_line() const;
    tg3ds::platform::ProxyConfig proxy_draft_;
    // The type is remembered separately from on/off, so switching the proxy
    // off and on again does not forget what kind it was.
    tg3ds::platform::ProxyType proxy_draft_type_ =
        tg3ds::platform::ProxyType::MtProto;
    bool proxy_draft_on_ = false;
    bool proxy_draft_loaded_ = false;
    bool proxy_dirty_ = false;
    std::size_t proxy_cursor_ = 0;
    mutable std::size_t proxy_top_ = 0;
    bool proxy_screen_open_ = false;
    bool restart_requested_ = false;

    // ── Settings (frames 06-13) ─────────────────────────────────────────────
    bool settings_open_ = false;
    mutable std::size_t settings_top_ = 0;
    std::size_t settings_section_ = 0;
    std::size_t settings_cursor_ = 0;
    tg3ds::ui::UiPreferences preferences_;
    std::string preferences_path_;
    bool preferences_loaded_ = false;
    bool retention_sent_ = false;
    // Frame 10's "Анимация стикеров и эмодзи", ours to honour, so it lives here
    // rather than in the shared preference record, which has no field for it.
    //
    // Frame 06's rumble and left-stick cursor were here too and are gone: both
    // were a flag nothing outside the settings screen ever read, so the switches
    // reported a state the client did not have.
    bool animate_stickers_ = true;

    // ── The console album (frame 03c) ───────────────────────────────────────
    bool album_open_ = false;
    // "Скриншоты · Видеоклипы · Всё подряд".
    int album_kind_ = 2;
    std::size_t album_game_ = 0;     // index into album::games()
    std::size_t album_cursor_ = 0;   // index into album_visible()
    // The scroll follows the cursor while drawing, which is the only place
    // that knows how many rows fit — hence mutable, like the other
    // measurements drawing derives.
    mutable std::size_t album_top_ = 0;
    // Paths, because the visible order changes with the filters and an index
    // would then point at a different picture.
    std::vector<std::string> album_chosen_;
    bool album_as_file_ = false;
    bool album_caption_game_ = false;
    // One `ComposeAttachment` is in flight at a time — the controller accepts
    // no more — so the rest of a multi-shot send waits here and the next goes
    // out from complete_action.
    std::deque<std::string> album_queue_;
    bool album_scan_requested_ = false;

    mutable tg3ds::ui::RichTextDocumentCache rich_;
    // A spoiler hidden with no way to open it would make part of a message
    // permanently unreadable, which is worse than the surprise it protects.
    // One switch for the whole conversation, and it lives in the **Y menu** —
    // "on R" was written here and was never true: R steps through the sections
    // and sends from the composer. The comment outlived the binding and then
    // put the wrong button on screen.
    bool show_spoilers_ = false;
    // Frame 00's minus: the hint bar can be put away. The panes take the room
    // back, which is the point of hiding it.
    bool hints_visible_ = true;
    // The last media diagnostic written, so the same line is never written
    // twice. Tracing per frame is what made the log useless before.
    mutable std::string media_report_;
    // The controller explains every refusal in `status` and `detail` — "This
    // message cannot be reacted to now", "This message is no longer editable".
    // Those sentences used to be written and thrown away, which is what made
    // every rejection look like the interface simply ignoring the button.
    mutable std::string notice_;
    mutable std::uint64_t notice_until_ms_ = 0;
    // Until when the controller's `status` is an answer to something pressed
    // rather than its own narration. See take_action.
    mutable std::uint64_t notice_listen_until_ms_ = 0;
    // Counts pumps, so the animation diagnostic can go on a timer instead of
    // on change — its frame number moves every frame.
    mutable std::uint64_t report_tick_ = 0;

    bool exit_requested_ = false;
    int account_ = 0;
    int account_slots_ = 1;
    std::function<void(int)> forget_slot_;
    int forget_armed_row_ = -1;
    std::int64_t forget_armed_until_ms_ = 0;
    std::vector<AccountSlot> account_list_;
    // The account rows carry names rather than the numbers they used to, so
    // their label and their second line are built per frame instead of coming
    // from the section's own table.
    std::string settings_label(std::size_t row) const;
    std::string settings_caption(std::size_t row) const;
    int requested_account_ = -1;
    bool session_encrypted_ = false;
    std::string session_key_note_;
    // True until the entry point says otherwise, so a build that bakes its
    // credentials in — and never calls the setter — behaves exactly as before.
    bool api_configured_ = true;
    // The setup screen's one code: a link to my.telegram.org, so nobody has to
    // type a URL with a gamepad. Encoded once, like the About page's three.
    mutable tg3ds::ui::QrCode setup_qr_;
    mutable bool setup_qr_ok_ = false;
    mutable bool setup_qr_encoded_ = false;
    // B on the chat list — the top of the screen stack — asks before quitting.
    // Without it the only way out was `+`, which the deck gives to the
    // settings, and quitting by accident loses the place in every chat.
    bool exit_confirm_ = false;
    // Logging out closes the session on Telegram's side and deletes every
    // local trace of it, so it is asked about first.
    bool logout_confirm_ = false;
    // Choosing a reaction rather than always sending one. The set comes from
    // `messages.getAvailableReactions` — asked for once, when the picker is
    // first opened — and falls back to the common ten while the answer is on
    // its way or when the account is offline. A chat may still refuse one of
    // them, and that refusal arrives in words.
    bool reaction_pick_ = false;
    std::size_t reaction_cursor_ = 0;
    std::int32_t reaction_message_ = 0;
    // When the set may next be asked for, so a refusal turns into a later
    // attempt rather than into never asking again.
    std::uint64_t reactions_asked_ms_ = 0;
    void draw_reaction_picker() const;
    bool reaction_input(std::uint64_t down);
    // The list the picker is showing this frame: the server's, or the built-in
    // one. Returned by value is too much for a draw call, so both readers go
    // through this.
    const std::vector<std::string>& reaction_choices() const;
    mutable std::vector<std::string> reaction_fallback_;
    std::string link_url_;
    std::string link_title_;
    bool link_open_ = false;
    // ── The peer profile and the chat menu ─────────────────────────────────
    bool profile_open_ = false;
    // Asked for once per opening: LoadPeerProfile is a network round trip.
    std::int64_t profile_requested_ = 0;
    // Whose profile the screen is showing. Not an index: the list reorders as
    // messages arrive, and an index would start describing someone else.
    std::int64_t profile_dialog_ = 0;
    // Where that chat is right now, or kNoMessage.
    std::size_t profile_index() const;
    bool chat_menu_open_ = false;
    std::size_t chat_menu_cursor_ = 0;
    std::vector<std::int64_t> muted_;

    // ── A call, frame 04 ───────────────────────────────────────────────────
    //
    // The whole call layer came across and is platform-neutral — signalling,
    // the key exchange and its four-emoji fingerprint, the relay, RTP, Opus,
    // the jitter buffer. This is its screen, laid out as the frame draws it:
    // the encryption key on the left, whom you are speaking to in the middle,
    // one row of controls along the bottom with the focus starting on the
    // microphone.
    //
    // Two of the frame's five controls this console cannot have: it has no
    // camera, and nothing to share a screen from. They are left out rather
    // than drawn as buttons that refuse.
    std::size_t call_cursor_ = 0;
    // B puts the call away without ending it — the frame's "Свернуть звонок в
    // чат". The call itself is the controller's and carries on.
    bool call_minimised_ = false;
    std::uint64_t call_revision_seen_ = 0;
    // The language, switched and remembered. On the login screen it is the
    // only way in for a reader who has no account yet.
    void choose_language(bool russian);
    bool showing_call() const;
    void draw_call() const;
    bool call_input(std::uint64_t down);
    void call_start(std::size_t dialog_index);

    // ── Listening to speech and music ──────────────────────────────────────
    //
    // The same ffmpeg player the clips use: a voice message is an Ogg Opus
    // file. Keyed by **message id**, never an index — a page of older history
    // arriving shifts every index along, and the player would then be playing
    // somebody else's sentence.
    std::int64_t audio_play_id_ = 0;
    std::int64_t audio_download_id_ = 0;
    std::string audio_error_;
    void stop_playback();
    void playback_pump();

    // Telegram's transcription, on a screen of its own. Not under the bubble:
    // a bubble's height is measured in one pass and drawn in another, and text
    // that appears in the second without being in the first is exactly how a
    // conversation starts overlapping itself.
    bool transcript_open_ = false;
    std::uint64_t transcript_serial_ = 0;
    void draw_transcript() const;
    bool transcript_input(std::uint64_t down);
    void transcript_pump();

    // ── A voice message ────────────────────────────────────────────────────
    //
    // This console has no microphone of its own: what records is a headset in
    // the jack or a USB one, and when there is neither the screen says so
    // rather than appearing to record silence. A press starts and a press
    // stops — not a held button — because the screen it opens is what makes
    // the state obvious, and holding a shoulder for a minute is not something
    // to ask of anyone.
    bool voice_open_ = false;
    std::string voice_path_;
    // Wall time, not the encoder's clock: when the device produces nothing the
    // encoder's clock never starts, and "nothing has arrived for two seconds"
    // is exactly the case that has to be noticed.
    std::uint64_t voice_started_ms_ = 0;
    void voice_start();
    void voice_send();
    void voice_cancel();
    bool voice_input(std::uint64_t down);
    void draw_voice() const;

    // ── Forwarding ─────────────────────────────────────────────────────────
    bool forward_open_ = false;
    // The message being forwarded, by id: the history shifts under us when a
    // page of older messages arrives.
    std::int32_t forward_message_id_ = 0;
    std::size_t forward_cursor_ = 0;
    mutable std::size_t forward_top_ = 0;
    bool forward_anonymous_ = false;
    // Unread across every chat but the open one, as of the last pump. -1 until
    // the first count, so starting up with unread messages is not announced as
    // if they had just arrived.
    int unread_seen_ = -1;
    // ── The application passcode ───────────────────────────────────────────
    // Locked until the right sequence is entered. Separate from the session
    // file's encryption on purpose: forgetting this must not destroy the
    // account, so it gates the screen and nothing else.
    bool locked_ = false;
    // What has been pressed so far, and what is being asked.
    std::vector<std::uint8_t> passcode_entry_;
    std::vector<std::uint8_t> passcode_first_;
    // 0 none, 1 entering the new code, 2 repeating it, 3 unlocking.
    int passcode_stage_ = 0;
    std::string passcode_message_;
    // Salt and SHA-256 of the stored code, or empty when there is none. The
    // code itself is never kept.
    std::vector<std::uint8_t> passcode_salt_;
    std::vector<std::uint8_t> passcode_hash_;
    // StartLogin is sent once per run of the auth flow, not once per frame.
    mutable bool login_requested_ = false;
    std::function<void()> keep_alive_;
    std::function<void(bool)> native_input_;
    // Text typed but not yet accepted. Kept across a rejection so a refused
    // send does not silently discard what the user wrote.
    std::string draft_;
    bool submission_pending_ = false;

    // Opens the on-screen composer. Not `swkbd`: a message carries entities —
    // bold, a spoiler, a premium emoji — and the system keyboard can only hand
    // back characters. See composer.hpp.
    void compose_text(std::int32_t reply_to = 0);
    // Which message the open composer is editing, or zero when it is writing a
    // new one. The same panel does both: an edit is a message with formatting,
    // and that is exactly what this composer exists for.
    std::int32_t editing_message_id_ = 0;
    void compose_edit(std::size_t message_index);
    void submit_composer();
    // What a composer key amounted to — the pad and the touchscreen both come
    // through here, so a key cannot work on one and not the other. Tapping
    // "Отправить" used to do nothing for exactly that reason: the touch path
    // called the composer and dropped its answer.
    void apply_composer_result(Composer::Result result);
    mutable Composer composer_;
    std::function<void(const std::string&)> trace_;
    void note(const std::string& stage) const {
        if (trace_) trace_(stage);
    }
};

}  // namespace sporegram::ui
