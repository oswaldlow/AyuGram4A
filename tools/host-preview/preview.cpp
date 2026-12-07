// Sporegram host preview — renders the real Switch interface to images.
//
//   sporegram-preview <out-dir> [scene ...]
//
// Each scene builds a fresh fixture model and a fresh Shell, plays a short
// script of button presses through Shell::handle_input exactly as the entry
// point's frame loop does (input → pump → dispatch → draw), lets a few frames
// settle so one-per-frame decoders catch up, and writes <scene>.bmp.
//
// The controller is replaced by `FakeController::dispatch`, which honours the
// handful of actions that change what is on screen (opening a chat, going
// back, the section strip) and ignores the rest. Nothing touches a network.

#include <SDL2/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "fixture.hpp"
#include "tg3ds/model.hpp"
#include "tg3ds/platform/proxy.hpp"
#include "tg3ds/ui/event.hpp"
#include "tg3ds/ui/preferences.hpp"
#include "ui/album.hpp"
#include "ui/draw.hpp"
#include "ui/media.hpp"
#include "ui/shell.hpp"
#include "ui/strings.hpp"
#include "ui/theme.hpp"
#include "ui/video.hpp"

#include <switch.h>

namespace {

using tg3ds::ui::UiAction;
using tg3ds::ui::UiActionType;

constexpr int kWidth = 1280;
constexpr int kHeight = 720;
const char* const kPreferencesPath = "sdmc:/switch/sporegram/preferences.bin";

// ── The stand-in controller ────────────────────────────────────────────────
struct FakeController {
    tg3ds::AppModel& model;
    std::vector<tg3ds::Dialog> inbox_ = model.dialogs;
    std::vector<tg3ds::Dialog> archive_ = preview::archived_dialogs();

    void show_list(const std::vector<tg3ds::Dialog>& source) {
        model.dialogs.clear();
        for (const tg3ds::Dialog& d : source) {
            if (tg3ds::dialog_in_section(d.kind, model.dialog_section)) {
                model.dialogs.push_back(d);
            }
        }
        model.selected_dialog = 0;
        model.chat_open = false;
        model.messages.clear();
    }

    void open_dialog(std::size_t index) {
        if (index >= model.dialogs.size()) return;
        const tg3ds::Dialog& d = model.dialogs[index];
        model.selected_dialog = index;
        model.chat_open = true;
        model.forum_open = false;
        model.messages = preview::history_for(d);
        model.history_complete = true;
        model.history_loading = false;
        model.can_compose = d.writable;
        model.can_react = true;
        model.can_forward = true;
        model.active_presence =
            d.kind == tg3ds::DialogKind::Direct ? "в сети" : "";
        ++model.message_layout_revision;
    }

    void dispatch(const UiAction& action) {
        switch (action.type) {
            case UiActionType::OpenDialogAt: {
                std::size_t index = action.dialog_index;
                // Resolve by id first, as the controller does.
                for (std::size_t i = 0; i < model.dialogs.size(); ++i) {
                    if (action.dialog_id != 0 &&
                        model.dialogs[i].id == action.dialog_id) {
                        index = i;
                    }
                }
                open_dialog(index);
                break;
            }
            case UiActionType::BackToDialogs:
                model.chat_open = false;
                model.forum_open = false;
                model.messages.clear();
                break;
            case UiActionType::SetDialogSection:
                // The real controller narrows the list itself, with
                // `dialog_in_section`; the shell draws whatever it is given.
                model.dialog_section =
                    static_cast<tg3ds::DialogSection>(action.value);
                model.archive_open = false;
                show_list(inbox_);
                break;
            case UiActionType::OpenArchive:
                model.archive_open = true;
                model.dialog_section = tg3ds::DialogSection::All;
                show_list(archive_);
                break;
            case UiActionType::BackToInbox:
                model.archive_open = false;
                show_list(inbox_);
                break;
            case UiActionType::MarkVisibleRead:
                if (model.selected_dialog < model.dialogs.size()) {
                    model.dialogs[model.selected_dialog].unread = 0;
                }
                break;
            default:
                break;   // everything else goes nowhere
        }
    }
};

// ── One scene ──────────────────────────────────────────────────────────────
struct Step {
    std::uint64_t buttons;   // pressed this frame (down and held)
    int settle;              // empty frames after it
};

struct Scene {
    const char* name;
    const char* caption;
    std::function<tg3ds::AppModel()> model;
    std::vector<Step> steps;
    std::function<void(sporegram::ui::Shell&)> setup = nullptr;
    bool english = false;
};

std::uint64_t B(std::uint64_t mask) { return mask; }

class Renderer {
   public:
    bool init() {
        surface_ = SDL_CreateRGBSurfaceWithFormat(0, kWidth, kHeight, 32,
                                                  SDL_PIXELFORMAT_ARGB8888);
        if (surface_ == nullptr) return false;
        renderer_ = SDL_CreateSoftwareRenderer(surface_);
        if (renderer_ == nullptr) return false;
        return sporegram::draw::init(renderer_, kWidth, kHeight);
    }
    SDL_Renderer* renderer() const { return renderer_; }
    SDL_Surface* surface() const { return surface_; }
    void shutdown() {
        sporegram::ui::media::shutdown();
        sporegram::ui::album::shutdown();
        sporegram::ui::video::close();
        sporegram::draw::shutdown();
        if (renderer_) SDL_DestroyRenderer(renderer_);
        if (surface_) SDL_FreeSurface(surface_);
    }

   private:
    SDL_Surface* surface_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
};

void write_preferences(bool english) {
    tg3ds::ui::UiPreferences prefs;
    prefs.language = english ? 0 : 1;
    (void)tg3ds::ui::save_preferences(kPreferencesPath, prefs);
}

// A fictional MTProto proxy, for the scenes that show one configured.
void use_sample_proxy() {
    tg3ds::platform::ProxyConfig proxy;
    proxy.type = tg3ds::platform::ProxyType::MtProto;
    proxy.host = "proxy.example.net";
    proxy.port = 443;
    proxy.secret = "ee0123456789abcdef0123456789abcdef6578616d706c652e636f6d";
    tg3ds::platform::set_proxy(proxy);
}

bool run_scene(Renderer& r, const Scene& scene, const std::string& out_dir) {
    write_preferences(scene.english);
    // The route is process-wide; every scene starts without one.
    tg3ds::platform::set_proxy(tg3ds::platform::ProxyConfig{});
    tg3ds::AppModel model = scene.model();
    FakeController controller{model};
    auto shell = std::make_unique<sporegram::ui::Shell>(model);
    shell->set_account(0, 4);
    std::vector<sporegram::ui::Shell::AccountSlot> slots(4);
    slots[0] = {"Иван Петров", true};
    slots[1] = {"Work · Ivan P.", true};
    shell->set_account_slots(slots);
    shell->set_session_protection(true, "");
    shell->set_api_configured(true);
    if (scene.setup) scene.setup(*shell);

    const auto frame = [&](std::uint64_t buttons) {
        shell->handle_input(buttons, buttons);
        shell->pump();
        UiAction action;
        while (shell->take_action(action)) {
            const auto before = model.durable_submission_serial;
            controller.dispatch(action);
            shell->complete_action(action,
                                   model.durable_submission_serial != before);
        }
        SDL_SetRenderDrawColor(r.renderer(), sporegram::theme::kCrust.r,
                               sporegram::theme::kCrust.g,
                               sporegram::theme::kCrust.b, 0xFF);
        SDL_RenderClear(r.renderer());
        shell->draw();
        SDL_RenderPresent(r.renderer());
        // A little wall-clock time per frame: animations, notice timers and
        // the "pressed recently" state are all driven off the monotonic clock.
        SDL_Delay(4);
    };

    // A couple of idle frames before the first press, as on a console.
    for (int i = 0; i < 3; ++i) frame(0);
    for (const Step& step : scene.steps) {
        frame(step.buttons);
        for (int i = 0; i < step.settle; ++i) frame(0);
    }
    // Let one-per-frame decoders (avatars, thumbnails, emoji) finish.
    for (int i = 0; i < 24; ++i) frame(0);

    const std::string path = out_dir + "/" + scene.name + ".bmp";
    const bool ok = SDL_SaveBMP(r.surface(), path.c_str()) == 0;
    std::printf("  %-28s %s%s\n", scene.name, scene.caption,
                ok ? "" : "  [SAVE FAILED]");
    shell.reset();
    return ok;
}

std::vector<std::uint8_t> read_file(const char* path) {
    if (path == nullptr || *path == '\0') return {};
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

std::vector<Scene> scenes() {
    using namespace std;
    const auto ready = [] { return preview::make_ready_model(); };
    const auto login = [] { return preview::make_login_model(); };
    const std::uint64_t A = HidNpadButton_A, Bb = HidNpadButton_B,
                        Y = HidNpadButton_Y, X = HidNpadButton_X,
                        L = HidNpadButton_L, R = HidNpadButton_R,
                        Up = HidNpadButton_Up, Down = HidNpadButton_Down,
                        Left = HidNpadButton_Left, Plus = HidNpadButton_Plus;
    (void)X;

    std::vector<Scene> list;
    list.push_back({"01_login_qr", "QR login screen (AuthQr)", login, {}});
    list.push_back({"01b_login_qr_en", "QR login screen, English", login, {},
                    nullptr, true});
    list.push_back({"01c_login_api_setup",
                    "first run without api.txt (setup instructions)", login, {},
                    [](sporegram::ui::Shell& s) { s.set_api_configured(false); }});
    list.push_back({"02_chat_list", "chat list, nothing open", ready, {}});
    list.push_back({"02b_chat_list_cursor",
                    "chat list, cursor moved to the group (row 3)", ready,
                    {{Down, 1}, {Down, 1}}});
    list.push_back({"02c_chat_list_section",
                    "chat list, R → next section chip (Личные)", ready,
                    {{R, 2}}});
    list.push_back({"03_chat_open_list_focus",
                    "conversation open, focus back on the list (A, Left)", ready,
                    {{A, 3}, {Left, 2}}});
    list.push_back({"04_conversation_focus",
                    "conversation focused, newest message selected (A, Down)",
                    ready, {{A, 3}, {Down, 3}}});
    list.push_back({"04b_conversation_reply_focus",
                    "conversation, focus walked up to a reply (Up ×4)", ready,
                    {{A, 3}, {Down, 2}, {Up, 2}, {Up, 2}, {Up, 2}, {Up, 3}}});
    {
        std::vector<Step> steps{{A, 3}, {Down, 2}};
        for (int i = 0; i < 7; ++i) steps.push_back({Up, 2});
        list.push_back({"04g_voice_and_photo",
                        "conversation scrolled up to the photo and voice note",
                        ready, steps});
        for (int i = 0; i < 6; ++i) steps.push_back({Up, 2});
        list.push_back({"04h_history_top",
                        "conversation scrolled further up (СЕГОДНЯ day separator)",
                        ready, steps});
    }
    list.push_back({"02d_archive", "archive via the section strip (R ×4)", ready,
                    {{R, 1}, {R, 1}, {R, 1}, {R, 2}}});
    list.push_back({"04c_composer", "composer open over the conversation (A, A)",
                    ready, {{A, 3}, {A, 4}}});
    list.push_back({"04d_group_chat", "group chat open (Down ×2, A)", ready,
                    {{Down, 1}, {Down, 1}, {A, 4}, {Down, 2}}});
    list.push_back({"04e_channel", "read-only channel open (Down ×3, A)", ready,
                    {{Down, 1}, {Down, 1}, {Down, 1}, {A, 4}}});
    list.push_back({"04f_conversation_en", "conversation, English UI", ready,
                    {{A, 3}, {Down, 3}}, nullptr, true});

    static const char* const kSections[] = {
        "accounts", "proxy", "sound", "gamepad", "data", "look", "language",
        "account", "about"};
    for (int s = 0; s < 9; ++s) {
        std::vector<Step> steps{{Plus, 2}};
        for (int i = 0; i < s; ++i) steps.push_back({R, 1});
        steps.push_back({0, 2});
        static std::vector<std::string> names, captions;
        names.push_back("05_settings_" + std::to_string(s) + "_" + kSections[s]);
        captions.push_back(std::string("settings, section ") +
                           std::to_string(s) + " (" + kSections[s] + ")");
        Scene scene{nullptr, nullptr, ready, steps};
        scene.name = strdup(names.back().c_str());
        scene.caption = strdup(captions.back().c_str());
        list.push_back(scene);
    }
    list.push_back({"05i_settings_row_cursor",
                    "settings › data & storage, cursor on the second row", ready,
                    {{Plus, 2}, {R, 1}, {R, 1}, {R, 1}, {R, 1}, {Down, 2}}});
    list.push_back({"05j_settings_proxy_on",
                    "settings › proxy with an MTProto proxy, cursor on Type",
                    ready, {{Plus, 2}, {R, 1}, {Down, 1}, {0, 2}},
                    [](sporegram::ui::Shell&) { use_sample_proxy(); }});
    list.push_back({"05k_settings_proxy_edit",
                    "settings › proxy, switched on in the draft, type → SOCKS5",
                    ready,
                    {{Plus, 2}, {R, 1}, {A, 1}, {Down, 1}, {HidNpadButton_Right, 1},
                     {Down, 1}, {Down, 1}, {Down, 1}, {Down, 2}}});
    list.push_back({"05l_settings_proxy_en", "settings › proxy, English", ready,
                    {{Plus, 2}, {R, 1}, {0, 2}},
                    [](sporegram::ui::Shell&) { use_sample_proxy(); }, true});

    list.push_back({"09_buttons_overlay_list",
                    "minus on the chat list: the «Кнопки» overlay", ready,
                    {{HidNpadButton_Minus, 3}}});
    list.push_back({"09b_buttons_overlay_conversation",
                    "minus in a conversation: the «Кнопки» overlay", ready,
                    {{A, 3}, {Down, 2}, {HidNpadButton_Minus, 3}}});
    list.push_back({"09c_buttons_overlay_settings",
                    "minus in settings: the «Кнопки» overlay", ready,
                    {{Plus, 2}, {HidNpadButton_Minus, 3}}});

    list.push_back({"10_login_proxy_editor",
                    "login → Y: the standalone proxy editor (none set)", login,
                    {{Y, 3}}});
    list.push_back({"10b_login_proxy_configured",
                    "login with an MTProto proxy set (status on the button)",
                    login, {},
                    [](sporegram::ui::Shell&) { use_sample_proxy(); }});
    list.push_back({"10c_login_proxy_editor_on",
                    "login → Y with a proxy: every row, cursor on Secret", login,
                    {{Y, 3}, {Down, 1}, {Down, 1}, {Down, 1}, {Down, 2}},
                    [](sporegram::ui::Shell&) { use_sample_proxy(); }});
    list.push_back({"10d_api_setup_proxy",
                    "first run without api.txt, with the proxy button", login, {},
                    [](sporegram::ui::Shell& s) { s.set_api_configured(false); }});

    list.push_back({"06_chat_context_menu", "chat list context menu (Y)", ready,
                    {{Y, 3}}});
    list.push_back({"06b_chat_context_menu_group",
                    "context menu on the group (Down ×2, Y, Down)", ready,
                    {{Down, 1}, {Down, 1}, {Y, 2}, {Down, 2}}});
    list.push_back({"07_message_actions",
                    "message actions menu on an incoming message (A, Down, Y)",
                    ready, {{A, 3}, {Down, 2}, {Y, 3}}});
    list.push_back({"07b_message_actions_outgoing",
                    "message actions menu on an outgoing message", ready,
                    {{A, 3}, {Down, 2}, {Up, 2}, {Y, 3}}});
    list.push_back({"08_exit_confirm", "exit confirmation (B on the list)", ready,
                    {{Bb, 3}}});
    (void)L;
    return list;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string out_dir = argc > 1 ? argv[1] : ".";
    std::vector<std::string> wanted;
    for (int i = 2; i < argc; ++i) wanted.emplace_back(argv[i]);

    // Pinned to Moscow so day separators and clocks read the same on every
    // host; overridable from the environment.
    if (std::getenv("TZ") == nullptr) setenv("TZ", "Europe/Moscow", 1);
    tzset();

    preview::set_photo_bytes(read_file(std::getenv("SPOREGRAM_PREVIEW_PHOTO")));

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    Renderer r;
    if (!r.init()) {
        std::fprintf(stderr, "renderer/fonts failed: %s (run from the directory "
                             "holding romfs:/)\n", SDL_GetError());
        return 1;
    }

    int failures = 0;
    int rendered = 0;
    for (const Scene& scene : scenes()) {
        if (!wanted.empty()) {
            bool match = false;
            for (const std::string& w : wanted) {
                if (std::strstr(scene.name, w.c_str()) != nullptr) match = true;
            }
            if (!match) continue;
        }
        ++rendered;
        if (!run_scene(r, scene, out_dir)) ++failures;
    }
    r.shutdown();
    SDL_Quit();
    std::printf("%d scene(s) rendered, %d failed\n", rendered - failures,
                failures);
    return failures == 0 ? 0 : 2;
}
