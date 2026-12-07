#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tg3ds::ui {

struct VoiceRecordingResult {
    std::string path;
    std::string md5_checksum;
    std::vector<std::uint8_t> waveform;
    std::int32_t duration = 0;
    std::int64_t size = 0;
};

// Microphone capture, Opus encoding, and Ogg writes run on a dedicated worker
// with enough stack for the codec. The render loop only polls worker status.
bool start_voice_recorder(const std::string& path, std::string& error);
bool pump_voice_recorder(std::string& error);
bool finish_voice_recorder(VoiceRecordingResult& result, std::string& error);
void cancel_voice_recorder();
void discard_voice_recording(const std::string& path);
bool voice_recorder_is_active();
std::uint64_t voice_recorder_elapsed_ms();
std::uint8_t voice_recorder_level();

// How much has arrived from the input device. Zero after a second or two means
// the console is not hearing a microphone at all, which is a different thing
// from a quiet room and has to be said differently.
std::uint64_t voice_recorder_samples();

}  // namespace tg3ds::ui
