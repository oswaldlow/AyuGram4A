#include "tg3ds/ui/voice_recording_view.hpp"

#include <algorithm>
#include <citro2d.h>
#include <cstdint>
#include <string>

#include "tg3ds/app/voice_note.hpp"
#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/render.hpp"

namespace tg3ds::ui {
namespace r = render;
namespace {

std::string duration_label(std::uint64_t milliseconds) {
    const std::uint64_t seconds = milliseconds / 1000U;
    const std::uint64_t minutes = seconds / 60U;
    const std::uint64_t remainder = seconds % 60U;
    std::string result = std::to_string(minutes) + ":";
    if (remainder < 10U) result += '0';
    result += std::to_string(remainder);
    return result;
}

std::string recipient(const AppModel& model) {
    return model.selected_dialog < model.dialogs.size()
               ? model.dialogs[model.selected_dialog].title
               : "Conversation";
}

void draw_level(float x, float y, float width, float height,
                std::uint8_t level, std::uint64_t tick) {
    constexpr std::size_t kBars = 32;
    constexpr float kGap = 2.0f;
    const float bar_width =
        (width - kGap * static_cast<float>(kBars - 1U)) /
        static_cast<float>(kBars);
    for (std::size_t index = 0; index < kBars; ++index) {
        const std::uint32_t phase = static_cast<std::uint32_t>(
            (index * 37U + tick / 35U) % 97U);
        const float shape = 0.25f +
            static_cast<float>(phase < 49U ? phase : 96U - phase) / 64.0f;
        const float amplitude = std::max(
            0.12f, static_cast<float>(level) / 255.0f * shape);
        const float bar_height = std::min(height, height * amplitude);
        r::rounded(x + index * (bar_width + kGap),
                   y + (height - bar_height) / 2.0f, bar_width, bar_height,
                   bar_width / 2.0f, r::color::blue);
    }
}

void draw_waveform(float x, float y, float width, float height,
                   const VoiceRecordingResult& recording) {
    constexpr std::size_t kBars = 36;
    constexpr float kGap = 2.0f;
    const std::vector<std::uint8_t> values =
        app::voice_note::unpack_waveform_5bit(recording.waveform);
    const float progress = audio_player_progress(recording.path);
    const float bar_width =
        (width - kGap * static_cast<float>(kBars - 1U)) /
        static_cast<float>(kBars);
    for (std::size_t index = 0; index < kBars; ++index) {
        std::uint8_t value = 4;
        if (!values.empty()) {
            value = values[std::min(values.size() - 1U,
                                    index * values.size() / kBars)];
        }
        const float amplitude = std::max(
            0.15f, static_cast<float>(value) / 31.0f);
        const float bar_height = height * amplitude;
        const bool played = audio_player_is_playing(recording.path) &&
                            static_cast<float>(index) < progress * kBars;
        r::rounded(x + index * (bar_width + kGap),
                   y + (height - bar_height) / 2.0f, bar_width, bar_height,
                   bar_width / 2.0f,
                   played ? r::color::blue : r::color::muted);
    }
}

}  // namespace

void draw_voice_recording_top(const AppModel& model,
                              std::uint64_t elapsed_ms,
                              std::uint8_t level) {
    r::begin_top();
    r::line(15, 12, r::type::meta, r::color::dim, "VOICE MESSAGE", 160);
    r::line(385, 12, r::type::meta, r::color::muted, recipient(model), 210,
            C2D_AlignRight);
    r::circle(200, 85, 38, r::color::blue);
    r::icon(r::Icon::Microphone, 200, 85, 27, r::color::white,
            r::color::blue);
    r::centered(100, 137, r::type::hero, r::color::ink,
                duration_label(elapsed_ms), 200);
    r::centered(90, 169, r::type::body, r::color::muted,
                "Recording...", 220);
    draw_level(52, 202, 296, 22, level, elapsed_ms);
}

void draw_voice_recording_bottom(std::uint64_t elapsed_ms,
                                 std::uint8_t level) {
    r::begin_bottom();
    r::line(16, 14, r::type::meta, r::color::dim,
            "Recording voice message", 220);
    r::line(304, 12, r::type::title, r::color::danger,
            duration_label(elapsed_ms), 70, C2D_AlignRight);
    r::rounded(12, 48, 296, 104, 12, r::color::panel);
    r::circle(160, 88, 25, r::color::danger);
    r::icon(r::Icon::Microphone, 160, 88, 18, r::color::white,
            r::color::danger);
    draw_level(34, 126, 252, 14, level, elapsed_ms);
    r::line(160, 166, r::type::meta, r::color::dim,
            "Speak normally. You can listen before sending.", 292,
            C2D_AlignCenter);
    // Keys used to be typed into the labels; the same badge every other
    // button in the app carries now says it.
    r::action_button(8, 190, 148, 38, 19, r::color::panel_high, r::color::ink,
                     "B", "Cancel");
    r::action_button(164, 190, 148, 38, 19, r::color::blue, r::color::white,
                     "Y", "Stop");
}

void draw_voice_preview_top(const AppModel& model,
                            const VoiceRecordingResult& recording,
                            const std::string& status) {
    r::begin_top();
    r::line(15, 12, r::type::meta, r::color::dim, "VOICE PREVIEW", 160);
    r::line(385, 12, r::type::meta, r::color::muted, recipient(model), 210,
            C2D_AlignRight);
    r::rounded(34, 55, 332, 116, 18, r::color::panel);
    r::circle(78, 113, 24, r::color::blue);
    r::icon(audio_player_is_playing(recording.path) ? r::Icon::Pause
                                                     : r::Icon::Play,
            78, 113, 16, r::color::white, r::color::blue);
    draw_waveform(116, 91, 220, 34, recording);
    r::line(336, 135, r::type::meta, r::color::dim,
            duration_label(static_cast<std::uint64_t>(recording.duration) *
                           1000U),
            52, C2D_AlignRight);
    r::centered(90, 193, r::type::body,
                status.empty() ? r::color::muted : r::color::danger,
                status.empty() ? "Listen, then send when it sounds right"
                               : status,
                220);
}

void draw_voice_preview_bottom(const VoiceRecordingResult& recording,
                               const std::string& status) {
    r::begin_bottom();
    r::line(16, 13, r::type::title, r::color::ink, "Voice message", 180);
    r::line(304, 14, r::type::meta, r::color::dim,
            duration_label(static_cast<std::uint64_t>(recording.duration) *
                           1000U),
            70, C2D_AlignRight);
    const bool playing = audio_player_is_playing(recording.path);
    r::rounded(12, 44, 296, 86, 14, r::color::panel);
    r::circle(45, 87, 22, r::color::blue);
    r::icon(playing ? r::Icon::Pause : r::Icon::Play, 45, 87, 15,
            r::color::white, r::color::blue);
    draw_waveform(80, 68, 204, 38, recording);
    // "A Play / pause     X Record again" was the only place these two keys
    // appeared, in prose, under two buttons that spelled their own keys a
    // third way. Four buttons, one style, and X finally has something to hit.
    r::action_button(8, 138, 148, 34, 17, r::color::panel_high, r::color::ink,
                     "A", playing ? "Pause" : "Play");
    r::action_button(164, 138, 148, 34, 17, r::color::panel_high, r::color::ink,
                     "X", "Record again");
    if (!status.empty())
        r::line(160, 178, r::type::meta, r::color::danger, status, 292,
                C2D_AlignCenter);
    r::action_button(8, 190, 148, 38, 19, r::color::panel_high, r::color::ink,
                     "B", "Delete");
    r::action_button(164, 190, 148, 38, 19, r::color::blue, r::color::white,
                     "Y", "Send");
}

}  // namespace tg3ds::ui
