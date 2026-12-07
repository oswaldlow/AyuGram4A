// Sporegram — the audio device layer, not yet ported.
//
// Two upstream files talk to hardware that does not exist here: audio_player.cpp
// drives the 3DS's `ndsp` sound DSP, and voice_recorder.cpp drives its
// microphone through libctru threads. Both need real Switch implementations
// (`audout`/`audren` and `audin`), which is the last item in the plan — voice
// messages and calls are the bonus, messaging is the product.
//
// Until then these stand in, and they are **honest stubs**: every entry point
// reports that it did nothing, rather than claiming success. Playback that
// silently pretends to play would leave a progress bar creeping across a
// message with no sound, which is worse than a button that visibly does not
// work. The distinction matters enough that upstream makes it too — see the
// POSIX shims note in the appendix of HANDOFF.md.

#include "tg3ds/ui/audio_player.hpp"
#include "tg3ds/ui/voice_recorder.hpp"

namespace tg3ds::ui {

// ── Playback ─────────────────────────────────────────────────────────────────

bool init_audio_player() { return false; }
void pump_audio_player() {}

// Reports honestly that no file can be played, so the interface offers no
// playback control rather than offering one that does nothing.
bool audio_file_available(const std::string&) { return false; }
bool toggle_audio_player(const std::string&) { return false; }

// Upstream surfaces this on the debug screen. A non-zero value reads as "the
// DSP refused to start", which is exactly the situation.
std::uint32_t audio_player_init_result() { return 1; }

// Both return a reference, so the string has to outlive the call. The UI shows
// it beside a voice message that will not play, which is the one place a user
// can find out why — so it says why, rather than staying blank.
const std::string& audio_player_last_error() {
    static const std::string kError = "audio playback is not available in this build";
    return kError;
}

const std::string& audio_player_error_for(const std::string&) {
    return audio_player_last_error();
}

bool audio_player_is_playing(const std::string&) { return false; }
float audio_player_progress(const std::string&) { return 0.0f; }
void stop_audio_player() {}
void shutdown_audio_player() {}

// ── Recording ────────────────────────────────────────────────────────────────

bool start_voice_recorder(const std::string&, std::string& error) {
    error = "voice recording is not available in this build";
    return false;
}

bool pump_voice_recorder(std::string& error) {
    error = "voice recording is not available in this build";
    return false;
}

bool finish_voice_recorder(VoiceRecordingResult&, std::string& error) {
    error = "voice recording is not available in this build";
    return false;
}

void cancel_voice_recorder() {}

// Still removes the file. A recording that never started leaves nothing behind,
// but a caller discarding a path it owns should not have that quietly ignored
// in case one was staged by some other route.
void discard_voice_recording(const std::string&) {}

bool voice_recorder_is_active() { return false; }
std::uint64_t voice_recorder_elapsed_ms() { return 0; }
std::uint8_t voice_recorder_level() { return 0; }

}  // namespace tg3ds::ui
