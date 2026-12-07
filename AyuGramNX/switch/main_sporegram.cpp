// Sporegram — entry point.
//
// Replaces both upstream's 3DS front end and the citro2d compatibility layer
// that preceded this interface. Nothing from source/ui/ is linked: the views
// there compose two stacked 400x240 panels, and reshaping them into one wide
// screen turned out to cost more than writing an interface that was meant for
// it. What is kept is everything below the interface — MTProto, the controller,
// storage, calls — which never depended on the screen's shape and is already
// proven on hardware.

#include <switch.h>

#include <SDL2/SDL.h>

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

#include "ayu/ayu.hpp"
#include "ime/input_method.hpp"
#include "tg3ds/app/controller.hpp"
#include "tg3ds/client_credentials.hpp"
#include "tg3ds/mtproto/crypto.hpp"
#include "tg3ds/session.hpp"
#include "ui/draw.hpp"
#include "ui/log.hpp"
#include "ui/album.hpp"
#include "ui/media.hpp"
#include "ui/sound.hpp"
#include "ui/video.hpp"
#include "ui/shell.hpp"
#include "tg3ds/platform/proxy.hpp"
#include "ui/theme.hpp"

namespace {

constexpr const char* kDataDir = "sdmc:/switch/ayugram-nx";

// ── Several accounts ────────────────────────────────────────────────────────
//
// Each one owns a directory: its session, its caches, its drafts, its outbox.
// Nothing is shared, because the controller derives every one of those names
// by appending a suffix to the two paths it is given — so separating the paths
// separates everything, with no changes below the interface at all.
//
// The active account is a number in a file. Switching writes it and restarts
// the controller, which is a fresh connection and a fresh model; two live
// controllers would mean two MTProto sessions on a console whose heap is
// already the tight resource here.
constexpr const char* kActiveFile = "sdmc:/switch/ayugram-nx/active-account";
constexpr int kMaxAccounts = 4;

int read_active_account() {
    std::FILE* file = std::fopen(kActiveFile, "rb");
    if (file == nullptr) return 0;
    int value = 0;
    const int read = std::fscanf(file, "%d", &value);
    std::fclose(file);
    if (read != 1 || value < 0 || value >= kMaxAccounts) return 0;
    return value;
}

void write_active_account(int account) {
    std::FILE* file = std::fopen(kActiveFile, "wb");
    if (file == nullptr) return;
    std::fprintf(file, "%d", account);
    std::fclose(file);
}

// Account 0 keeps the original paths, so an existing installation carries on
// exactly as it was rather than waking up logged out.
std::string account_dir(int account) {
    return account == 0 ? std::string(kDataDir)
                        : std::string(kDataDir) + "/account" +
                              std::to_string(account);
}
// The controller builds every cache name by appending a suffix to the
// runtime-state path: 64 avatar slots, one file per downloaded photo or
// document, the dialog backup, its own error log. Pointing that one path at a
// subdirectory keeps all of them out of the folder the user actually opens,
// which otherwise fills with dozens of runtime-state.tgs.* files.
constexpr const char* kCacheDir = "sdmc:/switch/ayugram-nx/cache";
std::string session_path_for(int account) {
    return account_dir(account) + "/session.tgs";
}
std::string runtime_path_for(int account) {
    return account == 0 ? std::string(kCacheDir) + "/runtime-state.tgs"
                        : account_dir(account) + "/cache/runtime-state.tgs";
}

// Who is signed in to a slot, in one short file beside that slot's session.
//
// The settings list showed four rows reading "Аккаунт 2 … переключиться",
// which says neither who is in a slot nor how many slots are taken. The name
// cannot be read out of another account's session — one run opens exactly one
// of them, and opening a second would mean a second MTProto session on a heap
// that is already the tight resource. So each run writes its own name down,
// and the list reads the four small files.
//
// Nothing secret goes in here: it is the display name Telegram already shows
// to everyone this account writes to. The session itself stays encrypted and
// bound to the console.
std::string card_path_for(int account) {
    return account_dir(account) + "/account.txt";
}

std::string read_account_card(int account) {
    std::FILE* file = std::fopen(card_path_for(account).c_str(), "rb");
    if (file == nullptr) return {};
    char buffer[128] = {};
    const std::size_t read = std::fread(buffer, 1, sizeof(buffer) - 1, file);
    std::fclose(file);
    std::string name(buffer, read);
    // Written with no newline, but a file edited by hand may have one.
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
        name.pop_back();
    }
    return name;
}

void write_account_card(int account, const std::string& name) {
    std::FILE* file = std::fopen(card_path_for(account).c_str(), "wb");
    if (file == nullptr) return;
    // Truncated rather than refused: a name longer than the row can show is
    // still better in the list than no name at all.
    const std::size_t length = std::min<std::size_t>(name.size(), 127);
    (void)std::fwrite(name.data(), 1, length, file);
    std::fclose(file);
}

// ── The application's Telegram credentials ──────────────────────────────────
//
// Not compiled in. A released build carries no api_id/api_hash at all, because
// a compiled-in api_hash is a plain 32-character string that `strings` finds in
// one pass — and then the key belongs to whoever downloaded the file, while the
// account it is registered to is still ours. Each user brings their own from
// https://my.telegram.org/apps in a file they own:
//
//     sdmc:/switch/ayugram-nx/api.txt
//
// The shapes that file can take are `parse_credentials`' business, and the host
// suite covers them. This half only reads the bytes, and writes a commented
// template when there is nothing there — typing a file from scratch on a
// console is the step people give up at.
constexpr const char* kCredentialsFile = "sdmc:/switch/ayugram-nx/api.txt";

constexpr const char* kCredentialsTemplate =
    "# Sporegram needs its own Telegram application credentials.\n"
    "# 1. Open https://my.telegram.org  ->  API development tools\n"
    "# 2. Create an application. Any name will do.\n"
    "# 3. Fill in the two values below and restart Sporegram.\n"
    "#\n"
    "# Sporegram нужны свои ключи Telegram.\n"
    "# 1. Откройте https://my.telegram.org  ->  API development tools\n"
    "# 2. Создайте приложение, название любое.\n"
    "# 3. Впишите два значения ниже и перезапустите Sporegram.\n"
    "\n"
    "api_id=\n"
    "api_hash=\n";

// Written only when nothing is there: a file that exists but is wrong is the
// user's work in progress, and overwriting it would be the worst moment to do
// so.
void write_credentials_template() {
    if (std::FILE* probe = std::fopen(kCredentialsFile, "rb")) {
        std::fclose(probe);
        return;
    }
    std::FILE* file = std::fopen(kCredentialsFile, "wb");
    if (file == nullptr) return;
    (void)std::fwrite(kCredentialsTemplate, 1,
                      std::strlen(kCredentialsTemplate), file);
    std::fclose(file);
    sporegram::log::line("api.txt: template written");
}

// True when the application can sign in at all. The shell draws a setup screen
// when it cannot, so it has to be told.
bool load_api_credentials() {
    std::FILE* file = std::fopen(kCredentialsFile, "rb");
    std::string text;
    if (file != nullptr) {
        char buffer[4096] = {};
        const std::size_t read = std::fread(buffer, 1, sizeof(buffer) - 1, file);
        std::fclose(file);
        text.assign(buffer, read);
    }

    std::int32_t id = 0;
    std::string hash;
    tg3ds::client_config::parse_credentials(text, id, hash);
    if (tg3ds::client_config::set_runtime_credentials(id, hash)) {
        // The id is the public half of the pair and is worth recording; the
        // hash never goes anywhere near the log, the status line or the screen.
        sporegram::log::line("api.txt: accepted, api_id " + std::to_string(id));
        return true;
    }

    // A build that baked its own credentials in still works; the file is an
    // override, not a requirement.
    if (tg3ds::client_config::credentials_configured()) {
        sporegram::log::line("api.txt: unused — this build has credentials");
        return true;
    }
    sporegram::log::line(std::string("api.txt: ") +
                         (text.empty() ? "absent"
                          : id <= 0    ? "no usable api_id"
                                       : "api_hash is not 32 hex characters"));
    write_credentials_template();
    return false;
}

// Telegram told us this slot's session was closed (from the phone, usually).
// The session file stays — it is the key to the slot's cached chats — so the
// fact is written down beside it, and the slot reads as empty everywhere until
// somebody signs in to it again.
std::string revoked_path_for(int account) {
    return account_dir(account) + "/revoked";
}
bool slot_revoked(int account) {
    struct stat info {};
    return stat(revoked_path_for(account).c_str(), &info) == 0;
}
void mark_slot_revoked(int account, bool revoked) {
    if (!revoked) {
        (void)std::remove(revoked_path_for(account).c_str());
        return;
    }
    if (std::FILE* file = std::fopen(revoked_path_for(account).c_str(), "wb")) {
        std::fclose(file);
    }
}
bool slot_has_session(int account) {
    struct stat info {};
    return stat(session_path_for(account).c_str(), &info) == 0 &&
           info.st_size > 0 && !slot_revoked(account);
}
// Settings → Accounts → Y Y: everything that says "somebody is signed in
// here". The slot's chat cache stays on the card; it is unreadable without the
// session and is overwritten by whoever signs in next.
void forget_slot(int account) {
    const std::string session = session_path_for(account);
    for (const std::string& path :
         {session, session + ".bak", session + ".tmp", card_path_for(account),
          revoked_path_for(account)}) {
        (void)std::remove(path.c_str());
    }
}
const std::string kLogPath = std::string(kDataDir) + "/log.txt";

// Painted when the fonts fail to load. A blank screen is indistinguishable from
// a hang, and without text there is nothing else to say.
void report_startup_failure(SDL_Renderer* renderer) {
    for (int frame = 0; frame < 300 && appletMainLoop(); ++frame) {
        SDL_SetRenderDrawColor(renderer, 0xF3, 0x8B, 0xA8, 0xFF);  // Catppuccin red
        SDL_RenderClear(renderer);
        SDL_RenderPresent(renderer);
    }
}

// The key that binds `session.tgs` to this console.
//
// What it defends against: the card comes out, goes into a computer or another
// console, and the authorisation key in that file is the account. What it does
// not defend against: someone using this same console, which is what the
// passcode is for.
//
// **The serial number alone is not enough.** Atmosphère blanks or spoofs it as
// a matter of routine, and every console reporting the same blank string would
// derive the same key — which is not encryption, it is obfuscation with extra
// steps. So the device id from `spl` comes first, the serial is only mixed in,
// and a result that looks degenerate is rejected outright rather than used.
//
// Rejected means the session stays in plaintext and says so. Pretending to
// encrypt is worse than not encrypting: it invites the user to keep a card
// somewhere they otherwise would not.

// Whether a serial looks like a real one rather than a spoof. Blank, all
// zeros, and a single repeated character are the shapes Atmosphère's spoofing
// and a failed read produce.
bool serial_is_real(const char* text, std::size_t length) {
    if (length < 8) return false;
    bool has_digit = false;
    bool has_other = false;
    for (std::size_t i = 0; i < length; ++i) {
        const char c = text[i];
        if (c == '0') continue;
        if (c >= '1' && c <= '9') has_digit = true;
        has_other = true;
    }
    (void)has_other;
    // A serial that is nothing but zeros and letters with no non-zero digit is
    // the blanked one ("XAW00000000000").
    return has_digit;
}

// Why the session is or is not encrypted, in one line for the log and the
// interface. Empty means it is.
std::string g_session_key_note;

bool derive_session_key(std::array<std::uint8_t, 32>& key) {
    std::vector<std::uint8_t> material;
    static constexpr char kTag[] = "sporegram/session-at-rest/v1";
    material.insert(material.end(), kTag, kTag + sizeof(kTag) - 1);

    // 1. The device id. This is the real per-console value and it is not part
    //    of what serial spoofing touches.
    bool bound = false;
    if (R_SUCCEEDED(splInitialize())) {
        std::uint64_t device_id = 0;
        const Result rc = splGetConfig(SplConfigItem_DeviceId, &device_id);
        splExit();
        if (R_SUCCEEDED(rc) && device_id != 0) {
            for (int shift = 0; shift < 64; shift += 8) {
                material.push_back(
                    static_cast<std::uint8_t>((device_id >> shift) & 0xFFU));
            }
            bound = true;
        }
    }

    // 2. The serial, only if it looks like one. Mixed in rather than relied
    //    on: two consoles never share a device id, but they very often share a
    //    spoofed serial.
    if (R_SUCCEEDED(setsysInitialize())) {
        SetSysSerialNumber serial{};
        const Result rc = setsysGetSerialNumber(&serial);
        setsysExit();
        if (R_SUCCEEDED(rc)) {
            const std::size_t length = strnlen(serial.number,
                                               sizeof(serial.number));
            if (serial_is_real(serial.number, length)) {
                material.insert(material.end(), serial.number,
                                serial.number + length);
                bound = true;
            } else {
                g_session_key_note =
                    "серийный номер скрыт или обнулён";
            }
        }
    }

    if (!bound) {
        // Nothing machine-specific to bind to. A key stored next to the file
        // it protects would defend against nothing — whoever copies the folder
        // copies the key with it — so there is no fallback worth inventing.
        g_session_key_note =
            g_session_key_note.empty()
                ? std::string{"консоль не сообщила идентификатор"}
                : g_session_key_note;
        return false;
    }

    tg3ds::mtproto::Sha256Digest digest{};
    if (!tg3ds::mtproto::sha256_digest(material.data(), material.size(),
                                       digest)) {
        g_session_key_note = "не удалось вычислить ключ";
        return false;
    }
    std::copy(digest.begin(), digest.end(), key.begin());
    g_session_key_note.clear();
    return true;
}

}  // namespace

int main(int, char**) {
    // romfs carries the fonts. Without it the interface draws shapes and no
    // text, which reads as a broken renderer rather than a missing file.
    if (R_FAILED(romfsInit())) return EXIT_FAILURE;

    // AyuGram NX: ghost mode, saved history and filters, and where the
    // keyboard's dictionaries are. mkdir first: the settings file is the
    // first thing written on a fresh card.
    mkdir(kDataDir, 0777);
    ayu::load_config(std::string(kDataDir) + "/ayugram.ini");
    sporegram::ime::set_data_paths("romfs:/ime/dict_pinyin.dat",
                                   std::string(kDataDir) + "/pinyin_user.dat",
                                   "romfs:/ime/SKK-JISYO.L.utf8");

    // Before the controller exists, because the first thing it does is read
    // the session. A console that will not give up its serial simply keeps the
    // old plaintext behaviour rather than failing to start — losing the ability
    // to log in at all would be a worse outcome than a readable file.
    // Best-effort: a console that will not open an audio device simply has no
    // notification sound, which is not a reason to refuse to start.
    (void)sporegram::ui::sound::init();

    static std::array<std::uint8_t, 32> session_key{};
    const bool session_encrypted = derive_session_key(session_key);
    if (session_encrypted) {
        tg3ds::set_session_at_rest_key(&session_key);
    }

    // Nothing below creates this, and every store the client keeps — session,
    // runtime state, drafts, cache — is a file inside it. On a console that has
    // never run Sporegram the directory does not exist, and every save fails
    // for a reason that reads like corruption rather than a missing folder.
    // Errors are ignored on purpose: the usual one is "already exists".
    (void)mkdir("sdmc:/switch", 0777);
    (void)mkdir(kDataDir, 0777);
    (void)mkdir(kCacheDir, 0777);

    // The battery percentage in the top bar, which the mockups show beside the
    // clock. Failure is not fatal and not worth reporting: the bar simply
    // leaves the charge out rather than inventing a number.
    const bool have_battery = R_SUCCEEDED(psmInitialize());

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        if (have_battery) psmExit();
        romfsExit();
        return EXIT_FAILURE;
    }

    SDL_Window* window =
        SDL_CreateWindow("Sporegram", SDL_WINDOWPOS_CENTERED,
                         SDL_WINDOWPOS_CENTERED, 1920, 1080, SDL_WINDOW_SHOWN);
    SDL_Renderer* renderer =
        window != nullptr
            ? SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED |
                                                 SDL_RENDERER_PRESENTVSYNC)
            : nullptr;
    if (renderer == nullptr) {
        if (window != nullptr) SDL_DestroyWindow(window);
        SDL_Quit();
        romfsExit();
        return EXIT_FAILURE;
    }

    int width = 0, height = 0;
    SDL_GetRendererOutputSize(renderer, &width, &height);

    if (!sporegram::draw::init(renderer, width, height)) {
        report_startup_failure(renderer);
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        romfsExit();
        return EXIT_FAILURE;
    }

    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    // The touchscreen needs the same kind of announcement the pad does, and it
    // was never made: libnx says of it "must be called when TouchScreen is
    // being used", and without it `hidGetTouchScreenStates` reports nothing
    // for ever. Every touch target in this interface — the chat rows, the
    // keyboard's keys, a bot's buttons, the section chips — was therefore
    // unreachable by finger since the first build. Not a fault in any of them:
    // the input never arrived.
    hidInitializeTouchScreen();

    sporegram::log::open(kLogPath);
    sporegram::log::line("graphics up");
    // The controller's own diagnostics, which on this console had nowhere to
    // go. Several failures report themselves through this and nothing else —
    // a local queue that cannot be saved stops every send without changing a
    // phase, a status or an error.
    tg3ds::app::set_app_trace_sink([](const std::string& line) {
        sporegram::log::line("app: " + line);
    });
    sporegram::log::line(session_encrypted
                             ? "session encrypted at rest"
                             : "session NOT encrypted: " + g_session_key_note);

    // Before any controller exists: the credentials identify the application,
    // not the account, so they are read once and outlive every account switch.
    const bool api_configured = load_api_credentials();

    // The proxy, shared by every account and read before the first
    // controller exists: in a network where Telegram is blocked the very first
    // connection — the sign-in — already needs it. The settings screen writes
    // the same file.
    {
        tg3ds::platform::ProxyConfig proxy;
        if (tg3ds::platform::load_proxy_file("sdmc:/switch/ayugram-nx/proxy.txt",
                                             proxy)) {
            tg3ds::platform::set_proxy(proxy);
            sporegram::log::line("proxy: " +
                                 tg3ds::platform::proxy_summary(proxy));
        } else {
            sporegram::log::line("proxy: none");
        }
    }

    // One account at a time. Switching ends the inner loop, destroys the
    // controller — which closes its MTProto session and flushes its state —
    // and builds a new one against the other account's directory. Two live
    // controllers would be two connections and two caches on a console whose
    // heap is the tight resource here.
    int active_account = read_active_account();
    bool switching = true;
    while (switching) {
        switching = false;
        (void)mkdir(account_dir(active_account).c_str(), 0777);
        (void)mkdir((account_dir(active_account) + "/cache").c_str(), 0777);
        sporegram::log::line("account " + std::to_string(active_account));

    try {
        tg3ds::app::AppController controller(session_path_for(active_account),
                                             runtime_path_for(active_account));
        sporegram::log::line("controller constructed");

        // Constructing the controller does not start it. Without these two it
        // sits in Starting forever — pumped every frame, advancing never, which
        // is exactly what the log showed: one phase line and then nothing for
        // forty-three seconds.
        controller.initialize();
        controller.enable_background_work();
        // Nothing here suspends the way a 3DS shell-close does, so the
        // application is in the foreground for its whole life.
        controller.set_foreground(true);
        sporegram::log::line("controller initialised");

        sporegram::ui::Shell shell(controller.model());
        // Which account this is, so the settings can show the list with the
        // current one marked and ask for another.
        shell.set_account(active_account, kMaxAccounts);
        // And who is in each of the four, read from the cards beside their
        // sessions. A slot with a session but no card is one that was added
        // before names started being written down — the list says so rather
        // than calling it empty.
        std::vector<sporegram::ui::Shell::AccountSlot> slots(kMaxAccounts);
        for (int slot = 0; slot < kMaxAccounts; ++slot) {
            slots[static_cast<std::size_t>(slot)].name = read_account_card(slot);
            // A name card alone is not an account: it outlives a session
            // that was closed or deleted, and listed it as "signed in".
            slots[static_cast<std::size_t>(slot)].used = slot_has_session(slot);
            if (!slots[static_cast<std::size_t>(slot)].used) {
                slots[static_cast<std::size_t>(slot)].name.clear();
            }
        }
        shell.set_account_slots(slots);
        shell.set_forget_slot([&slots](int slot) {
            forget_slot(slot);
            if (slot >= 0 && slot < kMaxAccounts) {
                slots[static_cast<std::size_t>(slot)] = {};
            }
            sporegram::log::line("account slot " + std::to_string(slot) +
                                 " removed from the console");
        });
        // The name for this slot arrives with the connection, not at startup,
        // so it is written when it appears and when it changes — never every
        // frame, which would be a card write per frame.
        std::string recorded_name =
            slots[static_cast<std::size_t>(active_account)].name;
        // Whether the file on the card is readable, and why. Shown in the
        // settings: a user who believes the session is encrypted when it is
        // not will treat the card as safe when it is not.
        shell.set_session_protection(session_encrypted, g_session_key_note);
        // Whether this installation can sign in at all. Without it the login
        // screen would sit on a QR that is never going to arrive.
        shell.set_api_configured(api_configured);
        shell.set_keep_alive([&controller] { controller.pump(); });
        shell.set_native_input_sink([&controller](bool active) {
            // Presence, not input: HID is dead while an applet holds the
            // screen, and without this the session would look idle to Telegram
            // for as long as someone spends typing.
            controller.set_foreground(true, true);
            controller.set_native_input(active);
            controller.pump();
        });

        // The controller keeps its own default retention until told otherwise,
        // so a saved preference is only honoured if it is dispatched at start.
        {
            tg3ds::ui::UiAction retention;
            retention.type = tg3ds::ui::UiActionType::SetHistoryRetention;
            retention.value = 0;  // forever, until a settings screen exists
            controller.dispatch(retention);
        }

        controller.set_foreground(true);
        // Tracing is installed, but the per-row notes are compiled out: only
        // the sparse ones survive, and those fire a handful of times per chat
        // rather than dozens per frame.
        shell.set_trace([](const std::string& stage) {
            sporegram::log::line("ui: " + stage);
        });

        // Every phase change, once. The interesting question after a crash is
        // always "how far did it get", and a phase is the coarsest answer that
        // still distinguishes the steps.
        auto last_phase = controller.model().phase;
        std::string last_status;
        std::string last_detail;
        sporegram::log::line(std::string("phase ") +
                             sporegram::ui::phase_label(last_phase) + " — " +
                             controller.model().detail);

        // The first frames, step by step. A hard fault takes the process with
        // it and leaves no exception to catch, so the only way to find out
        // which call died is to have said so on the card beforehand. Bounded to
        // three frames: after that the interesting failures are elsewhere and
        // the noise would bury them.
        int frame = 0;
        const auto trace = [&frame, &controller](const char* stage) {
            // Start-up, and again through sign-in: those are the two windows
            // where a fault has been seen, and tracing everything in between
            // would bury both.
            const auto phase = controller.model().phase;
            (void)phase;
            if (frame < 3) {
                sporegram::log::line(std::string("frame ") +
                                     std::to_string(frame) + " " + stage);
            }
        };

        // Touch state across frames: a press, a drag and a release are three
        // different things and only the edges matter.
        bool was_touching = false;
        float last_touch_x = 0.0f;
        float last_touch_y = 0.0f;

        while (appletMainLoop() && !shell.should_exit() &&
               !controller.should_exit()) {
            trace("begin");
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT) {
                    sporegram::log::line("SDL_QUIT");
                    goto finished;
                }
            }

            // Docking changes the surface. Recomputing every frame costs
            // nothing and removes the need to notice the transition at all.
            int now_width = 0, now_height = 0;
            SDL_GetRendererOutputSize(renderer, &now_width, &now_height);
            if (now_width != width || now_height != height) {
                width = now_width;
                height = now_height;
                sporegram::draw::resize(width, height);
            }

            trace("input");
            padUpdate(&pad);
            shell.handle_input(padGetButtonsDown(&pad), padGetButtons(&pad));

            // The touchscreen, which exists only in handheld. One finger: this
            // is a pointer, not a gesture surface, and every target it reaches
            // is also reachable with the pad.
            HidTouchScreenState touch{};
            const bool touching =
                hidGetTouchScreenStates(&touch, 1) != 0 && touch.count > 0;
            // Once per run, the first time the panel reports a finger. Whether
            // the touchscreen reaches this program at all has now been guessed
            // at twice; this answers it from the console. Docked there is no
            // panel, so silence here is also an answer.
            static bool touch_seen = false;
            if (touching && !touch_seen) {
                touch_seen = true;
                sporegram::log::line(
                    "touch: first contact at " +
                    std::to_string(touch.touches[0].x) + "," +
                    std::to_string(touch.touches[0].y));
            }
            if (touching || was_touching) {
                // libnx reports physical pixels; the interface works in design
                // units, and draw::scale is the one conversion between them.
                const float scale = sporegram::draw::scale();
                const float tx = static_cast<float>(touch.touches[0].x) / scale;
                const float ty = static_cast<float>(touch.touches[0].y) / scale;
                shell.handle_touch(touching ? tx : last_touch_x,
                                   touching ? ty : last_touch_y,
                                   touching && !was_touching,
                                   !touching && was_touching);
                if (touching) {
                    last_touch_x = tx;
                    last_touch_y = ty;
                }
            }
            was_touching = touching;
            shell.pump();

            // The phase **and** the sentence. A send never changes the
            // phase: it goes "Forwarding message" → "Message forwarded", or
            // "Send failed" with the reason, all while the client stays Ready.
            // Logging only phase changes made every one of those invisible,
            // which is why a forward that was accepted and then went nowhere
            // left no trace at all.
            const auto& model = controller.model();
            // The name for this slot, once Telegram has told us. Written on
            // change only: the settings list of the *other* accounts is read
            // from these files, and this is the only moment this run knows
            // what to put in its own.
            if (!model.account_name.empty() &&
                model.account_name != recorded_name) {
                recorded_name = model.account_name;
                write_account_card(active_account, recorded_name);
                shell.note_account_name(active_account, recorded_name);
                sporegram::log::line("account card: slot " +
                                     std::to_string(active_account) + " is " +
                                     recorded_name);
            }
            if (model.phase != last_phase || model.status != last_status ||
                model.detail != last_detail) {
                // Signed out: the controller deletes the session itself, and
                // the card has to go with it or the slot keeps a name for an
                // account that is no longer there. Checked on a phase change
                // rather than per frame — this is a stat on the card.
                if (model.phase == tg3ds::AppPhase::SessionRevoked &&
                    !slot_revoked(active_account)) {
                    mark_slot_revoked(active_account, true);
                    sporegram::log::line("account slot " +
                                         std::to_string(active_account) +
                                         " revoked by Telegram");
                }
                if ((model.phase == tg3ds::AppPhase::Ready ||
                     model.phase == tg3ds::AppPhase::Connected) &&
                    slot_revoked(active_account)) {
                    mark_slot_revoked(active_account, false);
                    slots[static_cast<std::size_t>(active_account)].used = true;
                    shell.set_account_slots(slots);
                }
                if (!recorded_name.empty() &&
                    (model.phase == tg3ds::AppPhase::SessionRevoked ||
                     model.phase == tg3ds::AppPhase::SessionUnavailable) &&
                    !slot_has_session(active_account)) {
                    (void)std::remove(card_path_for(active_account).c_str());
                    recorded_name.clear();
                    slots[static_cast<std::size_t>(active_account)].name.clear();
                    slots[static_cast<std::size_t>(active_account)].used = false;
                    shell.set_account_slots(slots);
                    sporegram::log::line("account card: slot " +
                                         std::to_string(active_account) +
                                         " cleared");
                }
                last_phase = model.phase;
                last_status = model.status;
                last_detail = model.detail;
                std::string line = std::string("phase ") +
                                   sporegram::ui::phase_label(last_phase) +
                                   " · account " + std::to_string(model.account_id) +
                                   " · dialogs " + std::to_string(model.dialogs.size());
                if (!model.status.empty()) line += " · " + model.status;
                if (!model.detail.empty()) line += " — " + model.detail;
                sporegram::log::line(line);
            }

            trace("dispatch");
            tg3ds::ui::UiAction action;
            while (shell.take_action(action)) {
                // durable_submission_serial moving is the only acknowledgement
                // a send gets. The shell needs it to know whether to clear the
                // draft or hand it back.
                const auto before = controller.model().durable_submission_serial;
                controller.dispatch(action);
                shell.complete_action(
                    action,
                    controller.model().durable_submission_serial != before);
            }
            trace("controller.pump");
            controller.pump();

            trace("draw");
            SDL_SetRenderDrawColor(renderer, sporegram::theme::kCrust.r,
                                   sporegram::theme::kCrust.g,
                                   sporegram::theme::kCrust.b, 0xFF);
            SDL_RenderClear(renderer);
            shell.draw();
            trace("present");
            SDL_RenderPresent(renderer);
            trace("end");
            ++frame;
        }
        sporegram::log::line(shell.should_exit()      ? "shell asked to exit"
                             : controller.should_exit() ? "controller asked to exit"
                                                        : "applet loop ended");

        // Asked for a different account: remember it and go round again. The
        // controller is destroyed on the way out of this scope, which is what
        // makes the switch a clean one.
        if (shell.requested_account() >= 0 &&
            shell.requested_account() != active_account) {
            active_account = shell.requested_account();
            write_active_account(active_account);
            switching = true;
        } else if (shell.restart_requested()) {
            // The proxy changed during sign-in: the same account, a fresh
            // controller, and a first connection over the new route.
            sporegram::log::line("restarting the controller for the proxy");
            switching = true;
        }
    } catch (const std::exception& failure) {
        // Reaching here means an exception escaped, which on this console would
        // otherwise be an instant reboot to the home menu with nothing to show
        // for it. The message is the whole point.
        sporegram::log::line(std::string("EXCEPTION: ") + failure.what());
    } catch (...) {
        sporegram::log::line("EXCEPTION: unknown");
    }
    }   // while (switching)

finished:
    sporegram::log::line("shutting down");
    // Before the renderer goes: these hold SDL textures of their own, and
    // destroying them after their renderer is a use-after-free.
    sporegram::ui::media::shutdown();
    // The album keeps textures of its own, and they belong to the renderer the
    // next line destroys.
    sporegram::ui::album::shutdown();
    sporegram::ui::sound::shutdown();
    // Holds a texture of its own, so it goes before the renderer.
    sporegram::ui::video::close();
    sporegram::draw::shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    if (have_battery) psmExit();
    romfsExit();
    return EXIT_SUCCESS;
}
