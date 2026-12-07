#include "tg3ds/ui/call_view.hpp"

#include <cstdio>

#include "tg3ds/ui/fonts.hpp"
#include "tg3ds/ui/render.hpp"
namespace tg3ds::ui {
namespace r = render;
void draw_call(const calls::CallView& call) {
    r::begin_top();
    // Who you are talking to is what matters: it holds the screen surface,
    // the labels around it step back.
    stereo::set_layer(stereo::depth::kNear);
    r::centered(r::surface_width() / 2, 12, r::type::title, r::color::ink, "Telegram audio call", 376);
    stereo::set_layer(stereo::depth::kGlass);
    r::avatar(200, 73, 29, static_cast<std::size_t>(call.peer_id), r::initials(call.title));
    r::centered(r::surface_width() / 2, 113, r::type::large, r::color::ink, call.title, 376);
    if (call.phase == calls::CallPhase::Active) {
        // The timer already says the call is live; use the slot for mute state.
        const char* state = call.muted && call.remote_muted ? "Both microphones muted"
                            : call.muted                    ? "Your microphone is muted"
                            : call.remote_muted             ? "Their microphone is muted"
                                                            : "";
        if (state[0]) r::centered(r::surface_width() / 2, 143, r::type::body, r::color::warning, state, 376);
    } else {
        r::centered(r::surface_width() / 2, 143, r::type::body,
                    call.phase == calls::CallPhase::Failed ? r::color::danger : r::color::dim,
                    calls::call_phase_label(call.phase), 376);
    }
    if (call.duration_seconds || call.phase == calls::CallPhase::Active) {
        char text[32];
        std::snprintf(text, sizeof(text), "%u:%02u",
                      static_cast<unsigned>(call.duration_seconds / 60),
                      static_cast<unsigned>(call.duration_seconds % 60));
        r::centered(r::surface_width() / 2, 165, r::type::title, r::color::ink, text, 376);
    }
    if (!call.verification[0].empty()) {
        for (unsigned i = 0; i < 4; ++i) {
            const float x = 121 + i * 42;
            if (!draw_large_emoji(call.verification[i], x, 186, 32))
                r::centered(x + 16, 192, r::type::hero, r::color::ink, call.verification[i], 38);
        }
        r::centered(r::surface_width() / 2, 222, r::type::tiny, r::color::dim,
                    "Compare these emoji with the other caller", 376);
    } else
        r::centered(r::surface_width() / 2, 200, r::type::meta, r::color::dim, "End-to-end encrypted", 376);
    r::begin_bottom();
    const bool incoming = call.phase == calls::CallPhase::Incoming;
    const bool ended = !call.active();
    // The top screen already says "Telegram audio call": name the state here.
    r::line(12, 10, r::type::title, r::color::ink,
            incoming                                    ? "Incoming call"
            : call.phase == calls::CallPhase::Active    ? "In call"
            : call.phase == calls::CallPhase::Ended     ? "Call ended"
            : call.phase == calls::CallPhase::Failed    ? "Call failed"
                                                        : "Calling",
            296);
    r::centered(r::surface_width() / 2, 46, r::type::body, r::color::ink,
                incoming               ? "Answer on this Nintendo 3DS?"
                : !call.detail.empty() ? call.detail
                : call.muted           ? "Your microphone is muted"
                : call.remote_muted    ? "Their microphone is muted"
                                       : "",
                296);
    const auto button = [](float y, const char* text, u32 color) {
        r::rounded(12, y, 296, 38, 10, r::color::panel_high);
        r::centered(r::surface_width() / 2, y + 10, r::type::body, color, text, 278);
    };
    if (incoming) {
        button(92, "Answer", r::color::blue);
        button(144, "Decline", r::color::danger);
    } else if (ended)
        button(144, "Back to Telegram", r::color::blue);
    else {
        button(92, call.muted ? "Unmute microphone" : "Mute microphone", r::color::ink);
        button(144, "End call", r::color::danger);
    }
    if (!ended) r::centered(r::surface_width() / 2, 196, r::type::meta, r::color::dim, "Headphones recommended", 296);
    r::footer();
    float x = 8;
    if (incoming)
        x = r::key_hint(x, "A", "Answer");
    else if (!ended)
        x = r::key_hint(x, "X", call.muted ? "Unmute" : "Mute");
    r::key_hint(x, "B", incoming ? "Decline" : ended ? "Back" : "End call");
}
}  // namespace tg3ds::ui
