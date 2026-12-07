#pragma once

#include <cstdint>
#include <string>

namespace tg3ds::ui {

// The player is intentionally a small UI-side service. Telegram media stays
// in the controller/cache; this only opens a completed local voice file and
// feeds decoded PCM to the 3DS DSP without blocking the render loop.
bool init_audio_player();
void pump_audio_player();
bool audio_file_available(const std::string& path);
bool toggle_audio_player(const std::string& path);
const std::string& audio_player_last_error();
const std::string& audio_player_error_for(const std::string& path);
std::uint32_t audio_player_init_result();
bool audio_player_is_playing(const std::string& path);
float audio_player_progress(const std::string& path);
void stop_audio_player();
void shutdown_audio_player();

}  // namespace tg3ds::ui
