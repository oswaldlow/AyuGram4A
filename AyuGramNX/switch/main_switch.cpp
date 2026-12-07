// Sporegram — the Switch front end.
//
// Upstream's source/main.cpp is 938 lines, most of it 3DS lifecycle: the apt
// hooks, sleep and shell-close handling, stereoscopy, and several smoke-test
// harnesses. None of that transfers. What does transfer is the shape of the
// loop, because TelegramUi and AppController expose a small, platform-neutral
// contract:
//
//     ui.pump()                    advance interface state
//     ui.handle_input(down, held, touch)
//     while (ui.take_action(a))    drain intents into the controller
//     controller.pump()            advance network and storage
//     ui.draw()                    paint
//
// This file supplies the console around that: SDL2, the controller and
// touchscreen, and the two panes the compat layer maps the 3DS's screens onto.

#include <switch.h>

#include <SDL2/SDL.h>

#include <cstdio>
#include <string>

#include "tg3ds/app/controller.hpp"
#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/render.hpp"
#include "tg3ds/ui/stereo.hpp"
#include "tg3ds/ui/telegram_ui.hpp"
#include "gui.hpp"

extern "C" bool sporegram_gfx_init(SDL_Renderer* renderer);
extern "C" void sporegram_gfx_exit();
extern "C" void sporegram_gfx_layout(int width, int height);
extern "C" void sporegram_pane_rect(int pane, int* x, int* y, int* w, int* h);
extern "C" float sporegram_scale();

namespace {

// Held down at any time to outline the panes; see draw_frame. Off by default so
// a normal run is not decorated, on demand so a wrong layout can be diagnosed
// from one photograph instead of a round trip.
bool g_show_pane_outlines = true;

constexpr const char* kDataDir = "sdmc:/switch/ayugram-nx";
const std::string kSessionPath = std::string(kDataDir) + "/session.tgs";
const std::string kRuntimePath = std::string(kDataDir) + "/runtime-state.tgs";
const std::string kDraftPath = std::string(kDataDir) + "/drafts.tgs";
const std::string kPreferencesPath = std::string(kDataDir) + "/preferences.tgs";

// A touch is not a button on this console, so KEY_TOUCH is raised here from the
// touchscreen rather than read from the pad. Docked, hidGetTouchScreenStates
// reports nothing and the bit stays low — which is the behaviour the UI wants,
// since there is no touchscreen to aim at.
u32 read_touch(touchPosition& touch) {
    touch = touchPosition{};
    HidTouchScreenState state{};
    if (!hidGetTouchScreenStates(&state, 1) || state.count == 0) {
        return 0;
    }
    touch.px = static_cast<u16>(state.touches[0].x);
    touch.py = static_cast<u16>(state.touches[0].y);
    return KEY_TOUCH;
}

void draw_frame(const tg3ds::ui::TelegramUi& ui, SDL_Renderer* renderer) {
    namespace stereo = tg3ds::ui::stereo;

    // Nothing here is stereoscopic, so the eye stays Mono for the whole frame.
    // That makes stereo::shift() zero and stereo::suppressed() false, which is
    // why stereo.hpp needed no porting at all: it is already correct flat.
    stereo::begin_eye(stereo::Eye::Mono, 0.0f,
                      static_cast<std::int64_t>(SDL_GetTicks64()) * 1000);

    Gui::clearTextBufs();

    // Start every frame on the whole surface. The list/conversation dispatch
    // moves to its panes; every other scene draws full-screen, which is what a
    // boot or login screen should do.
    sporegram_pane(SPOREGRAM_PANE_FULL);

    // The surface behind both panes. The panes clear themselves, but they do
    // not cover the whole screen — the 3DS's two panels are 400 and 320 wide
    // against a 16:9 surface — so the margins need painting too.
    SDL_RenderSetViewport(renderer, nullptr);
    SDL_RenderSetScale(renderer, 1.0f, 1.0f);
    SDL_SetRenderDrawColor(renderer, 0x11, 0x11, 0x1B, 0xFF);  // Crust
    SDL_RenderClear(renderer);

    ui.draw();

    // ── Diagnostic overlay ───────────────────────────────────────────────────
    // Outlines each pane where it actually landed, in physical pixels and
    // outside every viewport. A layout that looks wrong is far quicker to read
    // from this than from reasoning about which of scale, viewport and view is
    // misplaced — and it distinguishes "the pane is in the wrong place" from
    // "the pane is right and the view inside it is wrong", which look identical
    // from a photograph of the screen.
    SDL_RenderSetViewport(renderer, nullptr);
    SDL_RenderSetScale(renderer, 1.0f, 1.0f);
    if (g_show_pane_outlines) {
        const struct { int pane; Uint8 r, g, b; } marks[] = {
            {SPOREGRAM_PANE_LEFT, 0xA6, 0xE3, 0xA1},   // Catppuccin green
            {SPOREGRAM_PANE_RIGHT, 0x89, 0xB4, 0xFA},  // blue
        };
        for (const auto& mark : marks) {
            int x = 0, y = 0, w = 0, h = 0;
            sporegram_pane_rect(mark.pane, &x, &y, &w, &h);
            SDL_SetRenderDrawColor(renderer, mark.r, mark.g, mark.b, 0xFF);
            const SDL_Rect box{x, y, w, h};
            SDL_RenderDrawRect(renderer, &box);
            const SDL_Rect inner{x + 1, y + 1, w - 2, h - 2};
            SDL_RenderDrawRect(renderer, &inner);
        }
    }

    SDL_RenderPresent(renderer);
}

}  // namespace

int main(int, char**) {
    // romfs carries the fonts and emoji atlases. Without it the interface draws
    // shapes and no text, which reads as a broken renderer rather than a
    // missing file, so the failure is worth reporting loudly.
    if (R_FAILED(romfsInit())) {
        return EXIT_FAILURE;
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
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
    if (renderer == nullptr || !sporegram_gfx_init(renderer)) {
        if (window != nullptr) SDL_DestroyWindow(window);
        SDL_Quit();
        romfsExit();
        return EXIT_FAILURE;
    }

    int width = 0, height = 0;
    SDL_GetRendererOutputSize(renderer, &width, &height);
    sporegram_gfx_layout(width, height);

    tg3ds::ui::init_content_font();

    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();

    {
        tg3ds::app::AppController controller(kSessionPath, kRuntimePath);
        tg3ds::ui::TelegramUi ui(controller.model(), kDraftPath,
                                 kPreferencesPath);

        while (appletMainLoop() && !ui.should_exit() && !controller.should_exit()) {
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT) goto finished;
            }

            // Docking changes the surface size, and the panes are laid out from
            // it. Recomputing every frame costs nothing and removes the need to
            // notice the transition at all.
            int now_width = 0, now_height = 0;
            SDL_GetRendererOutputSize(renderer, &now_width, &now_height);
            if (now_width != width || now_height != height) {
                width = now_width;
                height = now_height;
                sporegram_gfx_layout(width, height);
            }

            ui.pump();

            padUpdate(&pad);
            touchPosition touch{};
            const u32 touch_bit = read_touch(touch);
            const u32 down = static_cast<u32>(padGetButtonsDown(&pad)) | touch_bit;
            const u32 held = static_cast<u32>(padGetButtons(&pad)) | touch_bit;

            ui.handle_input(down, held, touch);

            tg3ds::ui::UiAction action;
            while (ui.take_action(action)) {
                const auto before = controller.model().durable_submission_serial;
                controller.dispatch(action);
                ui.complete_action(
                    action,
                    controller.model().durable_submission_serial != before);
            }

            tg3ds::ui::pump_content_font();
            controller.pump();

            draw_frame(ui, renderer);
            ui.after_draw();
        }

    finished:
        ui.checkpoint_draft();
        ui.shutdown();
    }

    tg3ds::ui::exit_content_font();
    sporegram_gfx_exit();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    romfsExit();
    return EXIT_SUCCESS;
}
