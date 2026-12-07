#pragma once

#include <cstdint>
#include <string>

#include "tg3ds/model.hpp"
#include "tg3ds/ui/voice_recorder.hpp"

namespace tg3ds::ui {

void draw_voice_recording_top(const AppModel& model,
                              std::uint64_t elapsed_ms,
                              std::uint8_t level);
void draw_voice_recording_bottom(std::uint64_t elapsed_ms,
                                 std::uint8_t level);
void draw_voice_preview_top(const AppModel& model,
                            const VoiceRecordingResult& recording,
                            const std::string& status);
void draw_voice_preview_bottom(const VoiceRecordingResult& recording,
                               const std::string& status);

}  // namespace tg3ds::ui
